import CoreBluetooth
import CryptoKit
import Foundation

// ============================================================================
// ft817pp_ota — macOS 原生 BLE 5.0 无线固件更新与救砖工具
// 支持：
//   - 应用内无感双区更新（ota_0 <-> ota_1），2M PHY + 4KB 扇区窗口流控
//   - 整包 SHA-256 校验 + 重启后自动重连发送 OTA_CMD_CONFIRM（否则 60s 自动回滚）
//   - 独立不可变 factory 救砖 Bootloader (ft817pp-boot) 发现、刷机与退出
// ============================================================================

let kServiceUuid      = CBUUID(string: "F7817000-8170-4A3B-9C2D-465438313700")
let kCharOtaCtrlUuid  = CBUUID(string: "F7817006-8170-4A3B-9C2D-465438313700")
let kCharOtaDataUuid  = CBUUID(string: "F7817007-8170-4A3B-9C2D-465438313700")

enum OtaCmd: UInt8 {
    case begin           = 0x01
    case finish          = 0x02
    case abort           = 0x03
    case confirm         = 0x04
    case enterBootloader = 0x05
    case exitBootloader  = 0x06
    case rollback        = 0x07
    case query           = 0x08
}

struct OtaStatus {
    let protoVer: UInt8
    let runningSlot: UInt8
    let otaState: UInt8
    let flags: UInt8
    let lastError: UInt8
    let confirmRemainSec: UInt8
    let chunkWindowBytes: UInt16
    let bytesReceived: UInt32
    let totalBytes: UInt32
    let maxSlotBytes: UInt32
    let fwVersionCode: UInt32

    init?(data: Data) {
        guard data.count >= 24 else { return nil }
        func u16(_ i: Int) -> UInt16 {
            UInt16(data[i]) | (UInt16(data[i + 1]) << 8)
        }
        func u32(_ i: Int) -> UInt32 {
            UInt32(data[i]) | (UInt32(data[i + 1]) << 8) |
            (UInt32(data[i + 2]) << 16) | (UInt32(data[i + 3]) << 24)
        }
        protoVer         = data[0]
        runningSlot      = data[1]
        otaState         = data[2]
        flags            = data[3]
        lastError        = data[4]
        confirmRemainSec = data[5]
        chunkWindowBytes = u16(6)
        bytesReceived    = u32(8)
        totalBytes       = u32(12)
        maxSlotBytes     = u32(16)
        fwVersionCode    = u32(20)
    }

    var pendingVerify: Bool  { (flags & (1 << 0)) != 0 }
    var needBleConfirm: Bool { (flags & (1 << 1)) != 0 }
    var isBootloader: Bool   { (flags & (1 << 2)) != 0 }
    var hasValidApp: Bool    { (flags & (1 << 3)) != 0 }

    var slotName: String {
        switch runningSlot {
        case 0: return "factory"
        case 1: return "ota_0"
        case 2: return "ota_1"
        default: return "unknown(\(runningSlot))"
        }
    }

    var stateName: String {
        switch otaState {
        case 0: return "IDLE"
        case 1: return "RECEIVING"
        case 2: return "VERIFYING"
        case 3: return "READY_REBOOT"
        case 4: return "ERROR"
        default: return "UNKNOWN(\(otaState))"
        }
    }

    var errorName: String {
        switch lastError {
        case 0:  return "OK"
        case 1:  return "INVALID_PARAM"
        case 2:  return "INVALID_STATE"
        case 3:  return "NO_PARTITION"
        case 4:  return "IMAGE_TOO_LARGE"
        case 5:  return "BAD_MAGIC"
        case 6:  return "OFFSET_MISMATCH"
        case 7:  return "FLASH_WRITE"
        case 8:  return "SIZE_MISMATCH"
        case 9:  return "SHA256_MISMATCH"
        case 10: return "IMAGE_VERIFY"
        case 11: return "SET_BOOT"
        case 12: return "NO_ROLLBACK"
        case 13: return "BUSY"
        default: return "ERR(\(lastError))"
        }
    }

    var versionStr: String {
        let maj = (fwVersionCode >> 16) & 0xFF
        let min = (fwVersionCode >> 8) & 0xFF
        let pat = fwVersionCode & 0xFF
        return "v\(maj).\(min).\(pat)"
    }

    var summary: String {
        "slot=\(slotName) state=\(stateName) err=\(errorName) " +
        "pending=\(pendingVerify ? 1 : 0) needConfirm=\(needBleConfirm ? 1 : 0)(\(confirmRemainSec)s) " +
        "boot=\(isBootloader ? 1 : 0) hasApp=\(hasValidApp ? 1 : 0) " +
        "rx=\(bytesReceived)/\(totalBytes) maxSlot=\(maxSlotBytes / 1024)KB fw=\(versionStr)"
    }
}

enum ToolAction {
    case status
    case flash(binPath: String, autoConfirm: Bool, viaBoot: Bool)
    case enterBoot
    case exitBoot
    case confirm
    case rollback
}

final class BleOtaClient: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {
    private let action: ToolAction
    private var central: CBCentralManager!
    private var peripheral: CBPeripheral?
    private var cOtaCtrl: CBCharacteristic?
    private var cOtaData: CBCharacteristic?

    private var firmwareData = Data()
    private var firmwareSha256 = Data()

    // 阶段状态机
    private enum Phase {
        case initial
        case enteringBootloader
        case waitingBeginAck
        case sendingWindow
        case waitingWindowAck
        case waitingFinishAck
        case waitingReconnectForConfirm
        case waitingConfirmAck
        case waitingSimpleCmdAck
        case done
    }

    private var phase: Phase = .initial
    private var initialSlot: UInt8 = 0xFF
    private var windowSize: Int = 4096
    private var windowStart: Int = 0
    private var windowEnd: Int = 0
    private var sendOffset: Int = 0
    private var retryCount: Int = 0
    private var txStartTime: Double = 0
    private var ackTimer: DispatchWorkItem?
    private var globalTimeout: DispatchWorkItem?
    private var targetNameFilter: String? = nil  // nil = 接受 ft817pp 或 ft817pp-boot

    init(action: ToolAction) {
        self.action = action
        super.init()
        if case let .flash(path, _, _) = action {
            guard let data = try? Data(contentsOf: URL(fileURLWithPath: path)), !data.isEmpty else {
                fputs("[ERR] 无法读取固件文件: \(path)\n", stderr)
                exit(1)
            }
            guard data[0] == 0xE9 else {
                fputs(String(format: "[ERR] 无效的 ESP32 固件魔数: 0x%02X (应为 0xE9)\n", data[0]), stderr)
                exit(1)
            }
            firmwareData = data
            let digest = SHA256.hash(data: data)
            firmwareSha256 = Data(digest)
            let hex = firmwareSha256.map { String(format: "%02x", $0) }.joined()
            print("[OTA] Firmware: \(path) (\(data.count) B, \(String(format: "%.1f", Double(data.count)/1024.0)) KB)")
            print("[OTA] SHA-256 : \(hex)")
        }
        central = CBCentralManager(delegate: self, queue: nil)
    }

    private func startScan(expectName: String? = nil, timeoutSec: Double = 20.0) {
        targetNameFilter = expectName
        let desc = expectName ?? "ft817pp / ft817pp-boot"
        print("[BLE] Scanning for \(desc)...")
        central.scanForPeripherals(withServices: [kServiceUuid], options: nil)
        armGlobalTimeout(timeoutSec, reason: "扫描超时，未发现 \(desc)")
    }

    private func armGlobalTimeout(_ sec: Double, reason: String) {
        globalTimeout?.cancel()
        let item = DispatchWorkItem { [weak self] in
            fputs("\n[ERR] \(reason)\n", stderr)
            self?.finish(code: 1)
        }
        globalTimeout = item
        DispatchQueue.main.asyncAfter(deadline: .now() + sec, execute: item)
    }

    private func cancelGlobalTimeout() {
        globalTimeout?.cancel()
        globalTimeout = nil
    }

    private func armAckTimeout(_ sec: Double, onTimeout: @escaping () -> Void) {
        ackTimer?.cancel()
        let item = DispatchWorkItem { onTimeout() }
        ackTimer = item
        DispatchQueue.main.asyncAfter(deadline: .now() + sec, execute: item)
    }

    private func cancelAckTimeout() {
        ackTimer?.cancel()
        ackTimer = nil
    }

    private func finish(code: Int32) {
        cancelAckTimeout()
        cancelGlobalTimeout()
        if let p = peripheral, p.state == .connected || p.state == .connecting {
            central.cancelPeripheralConnection(p)
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) {
            exit(code)
        }
    }

    // MARK: - CBCentralManagerDelegate

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        guard central.state == .poweredOn else {
            if central.state == .unsupported || central.state == .unauthorized || central.state == .poweredOff {
                fputs("[BLE ERR] Bluetooth unavailable (state=\(central.state.rawValue))\n", stderr)
                exit(1)
            }
            return
        }
        startScan()
    }

    func centralManager(_ central: CBCentralManager, didDiscover p: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        let advName = (advertisementData[CBAdvertisementDataLocalNameKey] as? String) ?? ""
        let name = !advName.isEmpty ? advName : (p.name ?? "")
        let svcs = advertisementData[CBAdvertisementDataServiceUUIDsKey] as? [CBUUID] ?? []
        let isOurDevice = (name == "ft817pp" || name == "ft817pp-boot" || svcs.contains(kServiceUuid))
        guard isOurDevice else { return }
        // 注意：macOS CoreBluetooth 会按 MAC 缓存 p.name，切入/退出 factory 后可能仍返回旧名，
        // 若广播已包含完整主服务 UUID 则允许连接，由 OTA_CTRL 状态包中的 isBootloader/runningSlot 权威判定。
        if let want = targetNameFilter, name != want && !svcs.contains(kServiceUuid) {
            return
        }
        central.stopScan()
        cancelGlobalTimeout()
        peripheral = p
        p.delegate = self
        print("[BLE] Discovered '\(name)' (RSSI=\(RSSI) dBm), connecting...")
        armGlobalTimeout(15.0, reason: "BLE 连接超时")
        central.connect(p, options: nil)
    }

    func centralManager(_ central: CBCentralManager, didConnect p: CBPeripheral) {
        print("[BLE] Connected, discovering OTA service...")
        cOtaCtrl = nil
        cOtaData = nil
        p.discoverServices([kServiceUuid])
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect p: CBPeripheral, error: Error?) {
        fputs("[BLE ERR] Failed to connect: \(error?.localizedDescription ?? "unknown")\n", stderr)
        finish(code: 1)
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral p: CBPeripheral, error: Error?) {
        if phase == .enteringBootloader {
            print("[OTA] Device rebooting into immutable factory bootloader (ft817pp-boot)...")
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) {
                self.startScan(expectName: "ft817pp-boot", timeoutSec: 20.0)
            }
            return
        }
        if phase == .waitingReconnectForConfirm {
            print("[OTA] Device rebooting into newly flashed slot...")
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.8) {
                self.startScan(expectName: "ft817pp", timeoutSec: 25.0)
            }
            return
        }
        if phase == .done {
            exit(0)
        }
        fputs("\n[BLE ERR] Unexpected disconnect during phase \(phase): \(error?.localizedDescription ?? "none")\n", stderr)
        exit(1)
    }

    // MARK: - CBPeripheralDelegate

    func peripheral(_ p: CBPeripheral, didDiscoverServices error: Error?) {
        guard error == nil, let svc = p.services?.first(where: { $0.uuid == kServiceUuid }) else {
            fputs("[BLE ERR] ft817pp service not found\n", stderr)
            finish(code: 1)
            return
        }
        p.discoverCharacteristics([kCharOtaCtrlUuid, kCharOtaDataUuid], for: svc)
    }

    func peripheral(_ p: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        for c in service.characteristics ?? [] {
            if c.uuid == kCharOtaCtrlUuid { cOtaCtrl = c }
            if c.uuid == kCharOtaDataUuid { cOtaData = c }
        }
        guard let ctrl = cOtaCtrl, cOtaData != nil else {
            fputs("[BLE ERR] OTA characteristics (F7817006/F7817007) not found — please flash OTA-enabled firmware first!\n", stderr)
            finish(code: 1)
            return
        }
        p.setNotifyValue(true, for: ctrl)
    }

    func peripheral(_ p: CBPeripheral, didUpdateNotificationStateFor c: CBCharacteristic, error: Error?) {
        guard error == nil, c.uuid == kCharOtaCtrlUuid, c.isNotifying else {
            fputs("[BLE ERR] Failed to subscribe OTA_CTRL notify\n", stderr)
            finish(code: 1)
            return
        }
        cancelGlobalTimeout()
        let maxW = p.maximumWriteValueLength(for: .withoutResponse)
        print("[BLE] OTA_CTRL subscribed (maxWriteNoRsp=\(maxW) B), querying status...")
        // 短暂等待让 PHY/MTU 协商完成，再读初始状态
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.35) {
            p.readValue(for: ctrlOrCrash(self.cOtaCtrl))
        }
    }

    func peripheral(_ p: CBPeripheral, didUpdateValueFor c: CBCharacteristic, error: Error?) {
        guard error == nil, c.uuid == kCharOtaCtrlUuid, let data = c.value, let st = OtaStatus(data: data) else {
            return
        }
        handleStatus(st)
    }

    func peripheralIsReady(toSendWriteWithoutResponse p: CBPeripheral) {
        if phase == .sendingWindow {
            pumpCurrentWindow()
        }
    }

    // MARK: - OTA State Machine

    private func sendCtrl(_ bytes: [UInt8]) {
        guard let p = peripheral, let ctrl = cOtaCtrl else { return }
        p.writeValue(Data(bytes), for: ctrl, type: .withResponse)
    }

    private func handleStatus(_ st: OtaStatus) {
        switch phase {
        case .initial:
            print("[OTA STATUS] \(st.summary)")
            initialSlot = st.runningSlot
            windowSize = max(512, Int(st.chunkWindowBytes))

            switch action {
            case .status:
                phase = .done
                finish(code: 0)

            case .confirm:
                print("[OTA] Sending OTA_CMD_CONFIRM...")
                phase = .waitingConfirmAck
                sendCtrl([OtaCmd.confirm.rawValue])
                armAckTimeout(5.0) { fputs("[ERR] Confirm timeout\n", stderr); self.finish(code: 1) }

            case .enterBoot:
                if st.isBootloader {
                    print("[OTA] Already in immutable factory bootloader (ft817pp-boot).")
                    phase = .done
                    finish(code: 0)
                } else {
                    print("[OTA] Sending OTA_CMD_ENTER_BOOTLOADER...")
                    phase = .waitingSimpleCmdAck
                    sendCtrl([OtaCmd.enterBootloader.rawValue])
                    armAckTimeout(5.0) { fputs("[ERR] Enter bootloader timeout\n", stderr); self.finish(code: 1) }
                }

            case .exitBoot:
                if !st.isBootloader {
                    print("[OTA] Already running main app (\(st.slotName)).")
                    phase = .done
                    finish(code: 0)
                } else {
                    print("[OTA] Sending OTA_CMD_EXIT_BOOTLOADER...")
                    phase = .waitingSimpleCmdAck
                    sendCtrl([OtaCmd.exitBootloader.rawValue])
                    armAckTimeout(5.0) { fputs("[ERR] Exit bootloader timeout\n", stderr); self.finish(code: 1) }
                }

            case .rollback:
                print("[OTA] Sending OTA_CMD_ROLLBACK...")
                phase = .waitingSimpleCmdAck
                sendCtrl([OtaCmd.rollback.rawValue])
                armAckTimeout(5.0) { fputs("[ERR] Rollback timeout\n", stderr); self.finish(code: 1) }

            case let .flash(_, _, viaBoot):
                if viaBoot && !st.isBootloader {
                    print("[OTA] --via-boot requested: switching into immutable factory bootloader first...")
                    phase = .enteringBootloader
                    sendCtrl([OtaCmd.enterBootloader.rawValue])
                    return
                }
                startOtaBegin(maxSlotBytes: Int(st.maxSlotBytes))
            }

        case .enteringBootloader:
            // Connected to ft817pp-boot after reboot!
            if st.isBootloader {
                print("[OTA STATUS] \(st.summary)")
                initialSlot = st.runningSlot
                windowSize = max(512, Int(st.chunkWindowBytes))
                startOtaBegin(maxSlotBytes: Int(st.maxSlotBytes))
            }

        case .waitingBeginAck:
            cancelAckTimeout()
            if st.otaState == 1 && st.lastError == 0 {
                txStartTime = Date().timeIntervalSince1970
                print("[OTA] Device ready (window=\(windowSize) B), streaming firmware...")
                beginWindow(at: 0)
            } else {
                fputs("[OTA ERR] BEGIN rejected: \(st.summary)\n", stderr)
                finish(code: 1)
            }

        case .sendingWindow, .waitingWindowAck:
            if st.otaState == 4 {
                cancelAckTimeout()
                fputs("\n[OTA ERR] Device reported error: \(st.summary)\n", stderr)
                finish(code: 1)
                return
            }
            if st.lastError == 6 || st.lastError == 13 {  // OFFSET_MISMATCH or BUSY
                cancelAckTimeout()
                retryCount += 1
                if retryCount > 15 {
                    fputs("\n[OTA ERR] Too many window retries (\(st.summary))\n", stderr)
                    finish(code: 1)
                    return
                }
                let rewind = Int(st.bytesReceived)
                fputs("\n[OTA WARN] \(st.errorName) -> rewinding to offset \(rewind) (retry #\(retryCount))\n", stderr)
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.08) {
                    self.beginWindow(at: rewind)
                }
                return
            }
            if Int(st.bytesReceived) >= windowEnd {
                cancelAckTimeout()
                retryCount = 0
                printProgress(sent: Int(st.bytesReceived), total: firmwareData.count)
                if Int(st.bytesReceived) >= firmwareData.count {
                    print("\n[OTA] Transfer complete! Verifying SHA-256 & ESP32 image on device...")
                    phase = .waitingFinishAck
                    sendCtrl([OtaCmd.finish.rawValue])
                    armAckTimeout(10.0) {
                        fputs("\n[OTA ERR] Timeout waiting for FINISH verification\n", stderr)
                        self.finish(code: 1)
                    }
                } else {
                    beginWindow(at: Int(st.bytesReceived))
                }
            }

        case .waitingFinishAck:
            cancelAckTimeout()
            if st.otaState == 3 && st.lastError == 0 {
                let elapsed = Date().timeIntervalSince1970 - txStartTime
                let kbps = Double(firmwareData.count) / 1024.0 / max(elapsed, 0.01)
                print(String(format: "[OTA OK] SHA-256 verified! %.1f KB in %.1fs (%.1f KB/s). Device rebooting...",
                             Double(firmwareData.count) / 1024.0, elapsed, kbps))
                if case let .flash(_, autoConfirm, _) = action, autoConfirm {
                    phase = .waitingReconnectForConfirm
                    // 等待断连回调后自动扫描重连
                } else {
                    print("[OTA] --no-confirm specified: NOT confirming new image (device will auto-rollback in 60s unless confirmed).")
                    phase = .done
                    finish(code: 0)
                }
            } else {
                fputs("[OTA ERR] FINISH failed: \(st.summary)\n", stderr)
                finish(code: 1)
            }

        case .waitingReconnectForConfirm:
            print("[OTA REBOOTED] \(st.summary)")
            if st.isBootloader {
                fputs("[OTA ERR] Device fell back to factory bootloader!\n", stderr)
                finish(code: 1)
                return
            }
            if st.runningSlot == initialSlot && initialSlot != 0 {
                fputs("[OTA ERR] Running slot did NOT change (still \(st.slotName)) — image may have rolled back!\n", stderr)
                finish(code: 1)
                return
            }
            print("[OTA] New firmware running on \(st.slotName)! Sending OTA_CMD_CONFIRM to cancel rollback...")
            phase = .waitingConfirmAck
            sendCtrl([OtaCmd.confirm.rawValue])
            armAckTimeout(5.0) {
                fputs("[OTA ERR] Timeout waiting for CONFIRM ack\n", stderr)
                self.finish(code: 1)
            }

        case .waitingConfirmAck:
            cancelAckTimeout()
            print("[OTA CONFIRMED] \(st.summary)")
            if !st.pendingVerify && st.lastError == 0 {
                print("[SUCCESS] Firmware updated and permanently confirmed on \(st.slotName)!")
                phase = .done
                finish(code: 0)
            } else {
                fputs("[OTA ERR] Confirm failed: \(st.summary)\n", stderr)
                finish(code: 1)
            }

        case .waitingSimpleCmdAck:
            cancelAckTimeout()
            print("[OTA REPLY] \(st.summary)")
            phase = .done
            finish(code: st.lastError == 0 ? 0 : 1)

        case .done:
            break
        }
    }

    private func startOtaBegin(maxSlotBytes: Int) {
        if maxSlotBytes > 0 && firmwareData.count > maxSlotBytes {
            fputs("[OTA ERR] Firmware \(firmwareData.count)B exceeds slot size \(maxSlotBytes)B\n", stderr)
            finish(code: 1)
            return
        }
        var cmd = [UInt8]()
        cmd.reserveCapacity(37)
        cmd.append(OtaCmd.begin.rawValue)
        let sz = UInt32(firmwareData.count)
        cmd.append(UInt8(sz & 0xFF))
        cmd.append(UInt8((sz >> 8) & 0xFF))
        cmd.append(UInt8((sz >> 16) & 0xFF))
        cmd.append(UInt8((sz >> 24) & 0xFF))
        cmd.append(contentsOf: firmwareSha256)

        phase = .waitingBeginAck
        sendCtrl(cmd)
        armAckTimeout(8.0) {
            fputs("[OTA ERR] Timeout waiting for BEGIN ack\n", stderr)
            self.finish(code: 1)
        }
    }

    private func beginWindow(at offset: Int) {
        windowStart = offset
        windowEnd = min(offset + windowSize, firmwareData.count)
        sendOffset = offset
        phase = .sendingWindow
        pumpCurrentWindow()
    }

    private func pumpCurrentWindow() {
        guard let p = peripheral, let dataChr = cOtaData else { return }
        let maxWrite = max(20, min(244, p.maximumWriteValueLength(for: .withoutResponse)))
        let maxPayload = maxWrite - 4

        while sendOffset < windowEnd {
            if !p.canSendWriteWithoutResponse {
                // 等待 peripheralIsReady(toSendWriteWithoutResponse:) 回调继续推包
                return
            }
            let chunkLen = min(maxPayload, windowEnd - sendOffset)
            var pkt = Data(capacity: 4 + chunkLen)
            var offLE = UInt32(sendOffset).littleEndian
            withUnsafeBytes(of: &offLE) { pkt.append(contentsOf: $0) }
            pkt.append(firmwareData[sendOffset..<(sendOffset + chunkLen)])
            p.writeValue(pkt, for: dataChr, type: .withoutResponse)
            sendOffset += chunkLen
        }

        // 本窗口所有分片已入队，等待设备 Flash 落盘后的 ACK Notify
        phase = .waitingWindowAck
        armAckTimeout(4.0) { [weak self] in
            guard let self = self, self.phase == .waitingWindowAck else { return }
            self.retryCount += 1
            if self.retryCount > 15 {
                fputs("\n[OTA ERR] Window ACK timeout at offset \(self.windowStart)\n", stderr)
                self.finish(code: 1)
                return
            }
            fputs("\n[OTA WARN] Window ACK timeout -> querying device offset (retry #\(self.retryCount))\n", stderr)
            self.sendCtrl([OtaCmd.query.rawValue])
            self.armAckTimeout(3.0) {
                self.beginWindow(at: self.windowStart)
            }
        }
    }

    private func printProgress(sent: Int, total: Int) {
        let pct = Double(sent) * 100.0 / Double(max(total, 1))
        let elapsed = max(Date().timeIntervalSince1970 - txStartTime, 0.01)
        let kbps = Double(sent) / 1024.0 / elapsed
        let bars = Int(pct / 2.5)
        let bar = String(repeating: "#", count: min(40, bars)) + String(repeating: ".", count: max(0, 40 - bars))
        let line = String(format: "\r[%@] %5.1f%% (%d/%d B) %.1f KB/s  ", bar, pct, sent, total, kbps)
        fputs(line, stdout)
        fflush(stdout)
    }
}

func ctrlOrCrash(_ c: CBCharacteristic?) -> CBCharacteristic {
    guard let c = c else { exit(1) }
    return c
}

func usage() -> Never {
    print("""
    ft817pp_ota — macOS 原生 BLE 5.0 无线固件更新与救砖工具

    用法:
      ft817pp_ota status
      ft817pp_ota flash <firmware.bin> [--via-boot] [--no-confirm]
      ft817pp_ota confirm
      ft817pp_ota enter-boot
      ft817pp_ota exit-boot
      ft817pp_ota rollback

    说明:
      flash        经 BLE 写入非活动槽，校验 SHA-256、自动重启并重连确认
      --via-boot   先切入不可变 factory 救砖 Bootloader (ft817pp-boot) 再刷机
      --no-confirm 刷完后不发送 CONFIRM（用于验证 60s 无确认自动回滚机制）
    """)
    exit(1)
}

let args = Array(CommandLine.arguments.dropFirst())
guard let cmd = args.first else { usage() }

let action: ToolAction
switch cmd {
case "status":
    action = .status
case "flash":
    guard args.count >= 2 else { usage() }
    let binPath = args[1]
    let autoConfirm = !args.contains("--no-confirm")
    let viaBoot = args.contains("--via-boot")
    action = .flash(binPath: binPath, autoConfirm: autoConfirm, viaBoot: viaBoot)
case "confirm":
    action = .confirm
case "enter-boot":
    action = .enterBoot
case "exit-boot":
    action = .exitBoot
case "rollback":
    action = .rollback
default:
    usage()
}

let client = BleOtaClient(action: action)
RunLoop.main.run()
