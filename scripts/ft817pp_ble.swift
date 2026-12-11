import CoreBluetooth
import Foundation

// ============================================================================
// ft817pp macOS CoreBluetooth CLI 测试客户端
// 编译: swiftc -O -framework CoreBluetooth scripts/ft817pp_ble.swift -o /tmp/ft817pp_ble
// ============================================================================

let kServiceUuid      = CBUUID(string: "F7817000-8170-4A3B-9C2D-465438313700")
let kCharAudioRxUuid  = CBUUID(string: "F7817001-8170-4A3B-9C2D-465438313700")
let kCharAudioTxUuid  = CBUUID(string: "F7817002-8170-4A3B-9C2D-465438313700")
let kCharCatTxUuid    = CBUUID(string: "F7817003-8170-4A3B-9C2D-465438313700")
let kCharCatRxUuid    = CBUUID(string: "F7817004-8170-4A3B-9C2D-465438313700")
let kCharCtrlStatUuid = CBUUID(string: "F7817005-8170-4A3B-9C2D-465438313700")

// ============================================================================
// 帧独立 4-bit IMA-ADPCM 编解码（与 ESP32 include/ima_adpcm.h 完全一致）
// ============================================================================
let kAdpcmIndexTable: [Int] = [-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8]
let kAdpcmStepTable: [Int] = [
        7,     8,     9,    10,    11,    12,    13,    14,    16,    17,
       19,    21,    23,    25,    28,    31,    34,    37,    41,    45,
       50,    55,    60,    66,    73,    80,    88,    97,   107,   118,
      130,   143,   157,   173,   190,   209,   230,   253,   279,   307,
      337,   371,   408,   449,   494,   544,   598,   658,   724,   796,
      876,   963,  1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
     2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,
     5894,  6484,  7132,  7845,  8630,  9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
]

func adpcmEncodeBlock(_ pcm: [Int16], stepIndex: inout Int) -> Data {
    guard !pcm.isEmpty else { return Data() }
    var pred = Int(pcm[0])
    var idx = max(0, min(88, stepIndex))
    var out = Data(capacity: 4 + (pcm.count) / 2)
    let p16 = UInt16(bitPattern: Int16(pred))
    out.append(UInt8(p16 & 0xFF))
    out.append(UInt8((p16 >> 8) & 0xFF))
    out.append(UInt8(idx))
    out.append(UInt8(pcm.count))

    var pack: UInt8 = 0
    var high = false
    for i in 1..<pcm.count {
        var step = kAdpcmStepTable[idx]
        var diff = Int(pcm[i]) - pred
        var code = 0
        if diff < 0 { code = 8; diff = -diff }
        var delta = step >> 3
        if diff >= step { code |= 4; diff -= step; delta += step }
        step >>= 1
        if diff >= step { code |= 2; diff -= step; delta += step }
        step >>= 1
        if diff >= step { code |= 1; delta += step }
        pred += ((code & 8) != 0) ? -delta : delta
        pred = max(-32768, min(32767, pred))
        idx = max(0, min(88, idx + kAdpcmIndexTable[code]))
        if !high {
            pack = UInt8(code & 0x0F)
            high = true
        } else {
            pack |= UInt8((code & 0x0F) << 4)
            out.append(pack)
            high = false
        }
    }
    if high { out.append(pack) }
    stepIndex = idx
    return out
}

func adpcmDecodeBlock(_ data: Data) -> [Int16] {
    guard data.count >= 4 else { return [] }
    let rawPred = UInt16(data[data.startIndex]) | (UInt16(data[data.startIndex + 1]) << 8)
    var pred = Int(Int16(bitPattern: rawPred))
    var idx = min(88, Int(data[data.startIndex + 2]))
    let count = Int(data[data.startIndex + 3])
    guard count > 0 else { return [] }
    let needed = 4 + ((count - 1) + 1) / 2
    guard data.count >= needed else { return [] }

    var out = [Int16](repeating: 0, count: count)
    out[0] = Int16(pred)
    var pos = data.startIndex + 4
    var high = false
    var cur: UInt8 = 0
    for i in 1..<count {
        let code: Int
        if !high {
            cur = data[pos]; pos += 1
            code = Int(cur & 0x0F)
            high = true
        } else {
            code = Int((cur >> 4) & 0x0F)
            high = false
        }
        let step = kAdpcmStepTable[idx]
        var delta = step >> 3
        if (code & 4) != 0 { delta += step }
        if (code & 2) != 0 { delta += step >> 1 }
        if (code & 1) != 0 { delta += step >> 2 }
        pred += ((code & 8) != 0) ? -delta : delta
        pred = max(-32768, min(32767, pred))
        idx = max(0, min(88, idx + kAdpcmIndexTable[code]))
        out[i] = Int16(pred)
    }
    return out
}

struct StatusPacket {
    let version: UInt8
    let stateFlags: UInt8
    let txPhy: UInt8
    let rxPhy: UInt8
    let mtu: UInt16
    let connIntervalUnits: UInt16
    let catBaud: UInt32
    let rxGain: UInt8
    let txGainPct: UInt8
    let txBufLevelMs: UInt16
    let rxDroppedFrames: UInt16
    let txUnderruns: UInt16

    init?(data: Data) {
        guard data.count >= 20 else { return nil }
        version           = data[0]
        stateFlags        = data[1]
        txPhy             = data[2]
        rxPhy             = data[3]
        mtu               = UInt16(data[4]) | (UInt16(data[5]) << 8)
        connIntervalUnits = UInt16(data[6]) | (UInt16(data[7]) << 8)
        catBaud           = UInt32(data[8]) | (UInt32(data[9]) << 8) | (UInt32(data[10]) << 16) | (UInt32(data[11]) << 24)
        rxGain            = data[12]
        txGainPct         = data[13]
        txBufLevelMs      = UInt16(data[14]) | (UInt16(data[15]) << 8)
        rxDroppedFrames   = UInt16(data[16]) | (UInt16(data[17]) << 8)
        txUnderruns       = UInt16(data[18]) | (UInt16(data[19]) << 8)
    }

    var summary: String {
        let ptt  = (stateFlags & 0x01) != 0 ? "ON" : "OFF"
        let rxSt = (stateFlags & 0x02) != 0 ? 1 : 0
        let txPl = (stateFlags & 0x04) != 0 ? 1 : 0
        let auto = (stateFlags & 0x08) != 0 ? 1 : 0
        let tot  = (stateFlags & 0x10) != 0 ? 1 : 0
        let itvl = Double(connIntervalUnits) * 1.25
        return String(
            format: "v%u PHY=%uM/%uM MTU=%u Itvl=%.2fms Baud=%u PTT=%@(auto=%d,tot=%d) RX=%d TX=%d Gain=%ux/%u%% TxBuf=%ums RxDrop=%u TxUnderrun=%u",
            version, txPhy, rxPhy, mtu, itvl, catBaud, ptt, auto, tot, rxSt, txPl,
            rxGain, txGainPct, txBufLevelMs, rxDroppedFrames, txUnderruns
        )
    }
}

func writeWav(path: String, samples: [Int16], sampleRate: UInt32 = 8000) throws {
    let url = URL(fileURLWithPath: path)
    let dir = url.deletingLastPathComponent()
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

    let dataSize = UInt32(samples.count * 2)
    let riffSize = UInt32(36 + dataSize)
    var wav = Data()
    wav.append("RIFF".data(using: .ascii)!)
    var le32 = riffSize.littleEndian; wav.append(Data(bytes: &le32, count: 4))
    wav.append("WAVE".data(using: .ascii)!)
    wav.append("fmt ".data(using: .ascii)!)
    le32 = UInt32(16).littleEndian; wav.append(Data(bytes: &le32, count: 4))
    var le16 = UInt16(1).littleEndian; wav.append(Data(bytes: &le16, count: 2))   // PCM
    le16 = UInt16(1).littleEndian; wav.append(Data(bytes: &le16, count: 2))       // mono
    le32 = sampleRate.littleEndian; wav.append(Data(bytes: &le32, count: 4))
    le32 = (sampleRate * 2).littleEndian; wav.append(Data(bytes: &le32, count: 4))
    le16 = UInt16(2).littleEndian; wav.append(Data(bytes: &le16, count: 2))       // block align
    le16 = UInt16(16).littleEndian; wav.append(Data(bytes: &le16, count: 2))      // bits
    wav.append("data".data(using: .ascii)!)
    le32 = dataSize.littleEndian; wav.append(Data(bytes: &le32, count: 4))

    samples.withUnsafeBytes { raw in
        wav.append(contentsOf: raw)
    }
    try wav.write(to: url)
}

enum CommandMode {
    case status
    case loopback(freqHz: Double, seconds: Double, outWav: String, rxGain: UInt8, txGainPct: UInt8, codec: UInt8)
    case txOnly(freqHz: Double, seconds: Double, txGainPct: UInt8, codec: UInt8)
    case sweepLoop(outWav: String, rxGain: UInt8, txGainPct: UInt8, codec: UInt8)
    case record(seconds: Double, outWav: String, rxGain: UInt8, codec: UInt8)
    case catRaw(bytes: [UInt8])
    case pttSafety
}

class BleTester: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {
    let mode: CommandMode
    var central: CBCentralManager!
    var peripheral: CBPeripheral?

    var chAudioRx: CBCharacteristic?
    var chAudioTx: CBCharacteristic?
    var chCatTx: CBCharacteristic?
    var chCatRx: CBCharacteristic?
    var chCtrlStat: CBCharacteristic?

    var lastStatus: StatusPacket?
    var readyStarted = false
    var rxSamples: [Int16] = []
    var rxPacketCount: Int = 0
    var rxSeqGaps: Int = 0
    var rxOvfFlags: Int = 0
    var rxClipFlags: Int = 0
    var lastRxSeq: UInt16?
    var txPacketCount: Int = 0
    var txSeq: UInt16 = 0
    var txAdpcmIdx: Int = 0
    var catRxData = Data()
    var txTimer: DispatchSourceTimer?

    init(mode: CommandMode) {
        self.mode = mode
        super.init()
        self.central = CBCentralManager(delegate: self, queue: .main)
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        switch central.state {
        case .poweredOn:
            print("[BLE] Scanning for ft817pp (service \(kServiceUuid.uuidString))...")
            central.scanForPeripherals(withServices: [kServiceUuid], options: nil)
            DispatchQueue.main.asyncAfter(deadline: .now() + 8.0) { [weak self] in
                guard let self = self, self.peripheral == nil else { return }
                print("[ERR] Timeout: ft817pp not found within 8s")
                exit(2)
            }
        case .unauthorized:
            print("[ERR] macOS Bluetooth permission unauthorized (check System Settings -> Privacy & Security -> Bluetooth)")
            exit(3)
        case .poweredOff:
            print("[ERR] macOS Bluetooth is powered off")
            exit(3)
        default:
            print("[BLE] Central state: \(central.state.rawValue)")
        }
    }

    func centralManager(_ central: CBCentralManager, didDiscover p: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        let explicitSvcs = advertisementData[CBAdvertisementDataServiceUUIDsKey] as? [CBUUID] ?? []
        let localName = (advertisementData[CBAdvertisementDataLocalNameKey] as? String) ?? p.name ?? ""
        let isRealMatch = explicitSvcs.contains(kServiceUuid) || localName == "ft817pp"
        if !isRealMatch {
            return  // 忽略 Apple Continuity Overflow Area 哈希误报（如 iPad/iPhone）
        }
        print("[BLE] Discovered '\(localName)' id=\(p.identifier) RSSI=\(RSSI) dBm")
        central.stopScan()
        self.peripheral = p
        p.delegate = self
        central.connect(p, options: nil)
    }

    func centralManager(_ central: CBCentralManager, didConnect p: CBPeripheral) {
        let maxWnr = p.maximumWriteValueLength(for: .withoutResponse)
        print("[BLE] Connected! CoreBluetooth maxWriteWithoutResponse=\(maxWnr) B")
        p.discoverServices(nil)
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect p: CBPeripheral, error: Error?) {
        print("[ERR] Failed to connect: \(error?.localizedDescription ?? "unknown")")
        exit(2)
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral p: CBPeripheral, error: Error?) {
        print("[BLE] Disconnected (error=\(error?.localizedDescription ?? "none"))")
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        print("[BLE] didDiscoverServices err=\(String(describing: error)) svcs=\(peripheral.services?.map { $0.uuid.uuidString } ?? [])")
        guard let svc = peripheral.services?.first(where: { $0.uuid == kServiceUuid }) else {
            print("[ERR] ft817pp service not found")
            exit(2)
        }
        peripheral.discoverCharacteristics(
            [kCharAudioRxUuid, kCharAudioTxUuid, kCharCatTxUuid, kCharCatRxUuid, kCharCtrlStatUuid],
            for: svc
        )
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        for ch in service.characteristics ?? [] {
            switch ch.uuid {
            case kCharAudioRxUuid:  chAudioRx  = ch
            case kCharAudioTxUuid:  chAudioTx  = ch
            case kCharCatTxUuid:    chCatTx    = ch
            case kCharCatRxUuid:    chCatRx    = ch
            case kCharCtrlStatUuid: chCtrlStat = ch
            default: break
            }
        }
        guard let ctrl = chCtrlStat, let catRx = chCatRx else {
            print("[ERR] Missing expected characteristics")
            exit(2)
        }
        peripheral.setNotifyValue(true, for: ctrl)
        peripheral.setNotifyValue(true, for: catRx)
        peripheral.readValue(for: ctrl)

        // 等待 0.8s 让 2M PHY / DLE / MTU / 连接间隔协商稳定
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.8) { [weak self] in
            self?.runCommand()
        }
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic, error: Error?) {
        guard let data = characteristic.value else { return }

        if characteristic.uuid == kCharCtrlStatUuid {
            if let st = StatusPacket(data: data) {
                lastStatus = st
            }
            return
        }

        if characteristic.uuid == kCharCatRxUuid {
            catRxData.append(data)
            let hex = data.map { String(format: "%02X", $0) }.joined(separator: " ")
            print("[CAT RX] \(data.count)B: \(hex)")
            return
        }

        if characteristic.uuid == kCharAudioRxUuid {
            guard data.count >= 4 else { return }
            let seq = UInt16(data[0]) | (UInt16(data[1]) << 8)
            let codec = data[2]
            let flags = data[3]
            if let prev = lastRxSeq {
                let expected = prev &+ 1
                if seq != expected {
                    rxSeqGaps += 1
                }
            }
            lastRxSeq = seq
            rxPacketCount += 1
            if (flags & 0x01) != 0 { rxOvfFlags += 1 }
            if (flags & 0x02) != 0 { rxClipFlags += 1 }

            if codec == 0x01 {
                let decoded = adpcmDecodeBlock(data.subdata(in: 4..<data.count))
                rxSamples.append(contentsOf: decoded)
            } else {
                let payloadCount = (data.count - 4) / 2
                rxSamples.reserveCapacity(rxSamples.count + payloadCount)
                data.withUnsafeBytes { raw in
                    let base = raw.baseAddress!.advanced(by: 4)
                    for i in 0..<payloadCount {
                        let lo = UInt16(base.load(fromByteOffset: i * 2, as: UInt8.self))
                        let hi = UInt16(base.load(fromByteOffset: i * 2 + 1, as: UInt8.self))
                        rxSamples.append(Int16(bitPattern: lo | (hi << 8)))
                    }
                }
            }
        }
    }

    func sendCtrl(_ bytes: [UInt8]) {
        guard let p = peripheral, let ctrl = chCtrlStat else { return }
        p.writeValue(Data(bytes), for: ctrl, type: .withResponse)
    }

    func sendAudioTxFrame(_ samples: [Int16], codec: UInt8 = 0x00, flags: UInt8 = 0) {
        guard let p = peripheral, let ch = chAudioTx else { return }
        var pkt = Data(capacity: 248)
        let seq = txSeq
        txSeq &+= 1
        pkt.append(UInt8(seq & 0xFF))
        pkt.append(UInt8((seq >> 8) & 0xFF))
        pkt.append(codec)
        pkt.append(flags)
        if codec == 0x01 {
            pkt.append(adpcmEncodeBlock(samples, stepIndex: &txAdpcmIdx))
        } else {
            for s in samples {
                let u = UInt16(bitPattern: s)
                pkt.append(UInt8(u & 0xFF))
                pkt.append(UInt8((u >> 8) & 0xFF))
            }
        }
        p.writeValue(pkt, for: ch, type: .withoutResponse)
        txPacketCount += 1
    }

    func finishAndExit(code: Int32 = 0) {
        txTimer?.cancel()
        txTimer = nil
        if let p = peripheral {
            central.cancelPeripheralConnection(p)
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.25) {
            exit(code)
        }
    }

    func runCommand() {
        guard !readyStarted, let p = peripheral else { return }
        readyStarted = true
        let maxWnr = p.maximumWriteValueLength(for: .withoutResponse)
        print("[LINK] CoreBluetooth maxWriteNoRsp=\(maxWnr) B")
        if let st = lastStatus {
            print("[STAT] \(st.summary)")
        }

        switch mode {
        case .status:
            sendCtrl([0x04])  // request fresh status
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { [weak self] in
                if let st = self?.lastStatus {
                    print("[STAT] \(st.summary)")
                }
                self?.finishAndExit(code: 0)
            }

        case .record(let seconds, let outWav, let rxGain, let codec):
            guard let rxCh = chAudioRx else { exit(2) }
            sendCtrl([0x03, rxGain, 80, codec])
            rxSamples.removeAll()
            rxPacketCount = 0; rxSeqGaps = 0; lastRxSeq = nil
            print("[REC] Subscribing AUDIO_RX for \(seconds)s (rxGain=\(rxGain)x, codec=\(codec == 1 ? "ADPCM" : "PCM16"))...")
            p.setNotifyValue(true, for: rxCh)
            DispatchQueue.main.asyncAfter(deadline: .now() + seconds) { [weak self] in
                guard let self = self else { return }
                p.setNotifyValue(false, for: rxCh)
                do {
                    try writeWav(path: outWav, samples: self.rxSamples)
                    print("[REC DONE] pkts=\(self.rxPacketCount), samples=\(self.rxSamples.count), gaps=\(self.rxSeqGaps), ovf=\(self.rxOvfFlags), clip=\(self.rxClipFlags) -> \(outWav)")
                } catch {
                    print("[ERR] Save WAV failed: \(error)")
                }
                if let st = self.lastStatus { print("[STAT] \(st.summary)") }
                self.finishAndExit(code: 0)
            }

        case .txOnly(let freqHz, let seconds, let txGainPct, let codec):
            sendCtrl([0x03, 1, txGainPct, codec])
            txPacketCount = 0; txAdpcmIdx = 0
            let frameSamples = (codec == 1) ? 160 : ((maxWnr >= 244) ? 120 : 80)
            let frameDurSec = Double(frameSamples) / 8000.0
            let totalFrames = Int(seconds * 8000.0) / frameSamples
            print("[TX-ONLY] Half-duplex BLE TX \(freqHz)Hz for \(seconds)s (codec=\(codec == 1 ? "ADPCM" : "PCM16"), \(frameSamples) samp/pkt, txGain=\(txGainPct)%)...")

            var frameIdx = 0
            var phase: Double = 0.0
            let phaseStep = 2.0 * Double.pi * freqHz / 8000.0
            let t0 = CFAbsoluteTimeGetCurrent() + 0.10
            let prefillFrames = max(4, Int(ceil(0.080 / frameDurSec)))
            var txBackpressure = 0

            let timer = DispatchSource.makeTimerSource(queue: .main)
            timer.schedule(deadline: .now() + 0.10, repeating: .milliseconds(5), leeway: .milliseconds(1))
            timer.setEventHandler { [weak self] in
                guard let self = self else { return }
                let elapsed = max(0.0, CFAbsoluteTimeGetCurrent() - t0)
                let targetIdx = min(totalFrames, Int(elapsed / frameDurSec) + prefillFrames)
                if frameIdx < targetIdx {
                    if !p.canSendWriteWithoutResponse {
                        txBackpressure += 1
                        return
                    }
                    var frame = [Int16](repeating: 0, count: frameSamples)
                    for i in 0..<frameSamples {
                        frame[i] = Int16(max(-32767.0, min(32767.0, sin(phase) * 28000.0)))
                        phase += phaseStep
                        if phase >= 2.0 * Double.pi { phase -= 2.0 * Double.pi }
                    }
                    self.sendAudioTxFrame(frame, codec: codec)
                    frameIdx += 1
                }
                if frameIdx >= totalFrames {
                    timer.cancel()
                    self.txTimer = nil
                    self.sendCtrl([0x04])
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) {
                        print("[TX-ONLY DONE] txPkts=\(self.txPacketCount) (bp=\(txBackpressure))")
                        if let st = self.lastStatus { print("[STAT] \(st.summary)") }
                        self.finishAndExit(code: 0)
                    }
                }
            }
            self.txTimer = timer
            timer.resume()

        case .loopback(let freqHz, let seconds, let outWav, let rxGain, let txGainPct, let codec):
            guard let rxCh = chAudioRx else { exit(2) }
            sendCtrl([0x03, rxGain, txGainPct, codec])
            rxSamples.removeAll()
            rxPacketCount = 0; rxSeqGaps = 0; lastRxSeq = nil; txPacketCount = 0; txAdpcmIdx = 0
            p.setNotifyValue(true, for: rxCh)

            let frameSamples = (codec == 1) ? 160 : ((maxWnr >= 244) ? 120 : 80)
            let frameDurSec = Double(frameSamples) / 8000.0
            let totalSamples = Int(seconds * 8000.0)
            let totalFrames = totalSamples / frameSamples
            print("[LOOP] Full-duplex BLE audio loopback: TX \(freqHz)Hz for \(seconds)s (codec=\(codec == 1 ? "ADPCM" : "PCM16"), \(frameSamples) samp/pkt = \(Int(frameDurSec*1000))ms, rxGain=\(rxGain)x, txGain=\(txGainPct)%)...")

            var frameIdx = 0
            var phase: Double = 0.0
            let phaseStep = 2.0 * Double.pi * freqHz / 8000.0
            let t0 = CFAbsoluteTimeGetCurrent() + 0.10
            let prefillFrames = max(4, Int(ceil(0.080 / frameDurSec)))
            var txBackpressure = 0

            let timer = DispatchSource.makeTimerSource(queue: .main)
            timer.schedule(deadline: .now() + 0.10, repeating: .milliseconds(5), leeway: .milliseconds(1))
            timer.setEventHandler { [weak self] in
                guard let self = self else { return }
                let elapsed = max(0.0, CFAbsoluteTimeGetCurrent() - t0)
                let targetIdx = min(totalFrames, Int(elapsed / frameDurSec) + prefillFrames)
                if frameIdx < targetIdx {
                    if !p.canSendWriteWithoutResponse {
                        txBackpressure += 1
                        return
                    }
                    var frame = [Int16](repeating: 0, count: frameSamples)
                    for i in 0..<frameSamples {
                        frame[i] = Int16(max(-32767.0, min(32767.0, sin(phase) * 28000.0)))
                        phase += phaseStep
                        if phase >= 2.0 * Double.pi { phase -= 2.0 * Double.pi }
                    }
                    self.sendAudioTxFrame(frame, codec: codec)
                    frameIdx += 1
                }
                if frameIdx >= totalFrames {
                    timer.cancel()
                    self.txTimer = nil
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.25) {
                        p.setNotifyValue(false, for: rxCh)
                        self.sendCtrl([0x04])
                        DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) {
                            do {
                                try writeWav(path: outWav, samples: self.rxSamples)
                                print("[LOOP DONE] txPkts=\(self.txPacketCount)(bp=\(txBackpressure)), rxPkts=\(self.rxPacketCount), rxSamples=\(self.rxSamples.count), rxGaps=\(self.rxSeqGaps), ovf=\(self.rxOvfFlags), clip=\(self.rxClipFlags) -> \(outWav)")
                            } catch {
                                print("[ERR] Save WAV failed: \(error)")
                            }
                            if let st = self.lastStatus { print("[STAT] \(st.summary)") }
                            self.finishAndExit(code: 0)
                        }
                    }
                }
            }
            self.txTimer = timer
            timer.resume()

        case .sweepLoop(let outWav, let rxGain, let txGainPct, let codec):
            guard let rxCh = chAudioRx else { exit(2) }
            sendCtrl([0x03, rxGain, txGainPct, codec])
            rxSamples.removeAll()
            rxPacketCount = 0; rxSeqGaps = 0; lastRxSeq = nil; txPacketCount = 0; txAdpcmIdx = 0
            p.setNotifyValue(true, for: rxCh)

            let freqs: [Double] = [300, 500, 800, 1000, 1500, 2000, 2500, 3000, 3500]
            let frameSamples = (codec == 1) ? 160 : ((maxWnr >= 244) ? 120 : 80)
            let frameDurSec = Double(frameSamples) / 8000.0
            let samplesPerStep = 4800  // 0.6s per step
            let totalSamples = freqs.count * samplesPerStep
            let totalFrames = totalSamples / frameSamples
            print("[SWEEP] Full-duplex BLE stepped sweep \(freqs.map { Int($0) }) Hz (codec=\(codec == 1 ? "ADPCM" : "PCM16"), \(frameSamples) samp/pkt)...")

            var frameIdx = 0
            var sampleCursor = 0
            var phase: Double = 0.0
            let t0 = CFAbsoluteTimeGetCurrent() + 0.10
            let prefillFrames = max(4, Int(ceil(0.080 / frameDurSec)))

            let timer = DispatchSource.makeTimerSource(queue: .main)
            timer.schedule(deadline: .now() + 0.10, repeating: .milliseconds(5), leeway: .milliseconds(1))
            timer.setEventHandler { [weak self] in
                guard let self = self else { return }
                let elapsed = max(0.0, CFAbsoluteTimeGetCurrent() - t0)
                let targetIdx = min(totalFrames, Int(elapsed / frameDurSec) + prefillFrames)
                if frameIdx < targetIdx {
                    if !p.canSendWriteWithoutResponse { return }
                    var frame = [Int16](repeating: 0, count: frameSamples)
                    for i in 0..<frameSamples {
                        let stepIdx = min(freqs.count - 1, sampleCursor / samplesPerStep)
                        let step = 2.0 * Double.pi * freqs[stepIdx] / 8000.0
                        frame[i] = Int16(max(-32767.0, min(32767.0, sin(phase) * 28000.0)))
                        phase += step
                        if phase >= 2.0 * Double.pi { phase -= 2.0 * Double.pi }
                        sampleCursor += 1
                    }
                    self.sendAudioTxFrame(frame, codec: codec)
                    frameIdx += 1
                }
                if frameIdx >= totalFrames {
                    timer.cancel()
                    self.txTimer = nil
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.25) {
                        p.setNotifyValue(false, for: rxCh)
                        self.sendCtrl([0x04])
                        DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) {
                            do {
                                try writeWav(path: outWav, samples: self.rxSamples)
                                print("[SWEEP DONE] txPkts=\(self.txPacketCount), rxPkts=\(self.rxPacketCount), rxSamples=\(self.rxSamples.count), rxGaps=\(self.rxSeqGaps) -> \(outWav)")
                            } catch {
                                print("[ERR] Save WAV failed: \(error)")
                            }
                            if let st = self.lastStatus { print("[STAT] \(st.summary)") }
                            self.finishAndExit(code: 0)
                        }
                    }
                }
            }
            self.txTimer = timer
            timer.resume()

        case .catRaw(let bytes):
            guard let catTx = chCatTx else { exit(2) }
            let hex = bytes.map { String(format: "%02X", $0) }.joined(separator: " ")
            print("[CAT TX] \(bytes.count)B: \(hex)")
            p.writeValue(Data(bytes), for: catTx, type: .withResponse)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) { [weak self] in
                if self?.catRxData.isEmpty == true {
                    print("[CAT] No reply received within 600ms (radio disconnected or write-only cmd)")
                }
                self?.finishAndExit(code: 0)
            }

        case .pttSafety:
            print("[PTT TEST] 1) Sending CMD_SET_PTT ON (timeout 5000ms)...")
            sendCtrl([0x01, 0x01, 0x88, 0x13])  // 5000 = 0x1388
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.35) { [weak self] in
                guard let self = self else { return }
                if let st = self.lastStatus {
                    print("[PTT TEST] 2) Status after PTT ON: \(st.summary)")
                }
                print("[PTT TEST] 3) Force-disconnecting BLE WITHOUT sending PTT OFF (testing disconnect safety)...")
                self.finishAndExit(code: 0)
            }
        }
    }
}

func usage() -> Never {
    print("""
    Usage: ft817pp_ble <cmd> [args...]
      status
      loopback [freqHz=1000] [sec=5] [outWav=outputs/ble_loopback.wav] [rxGain=1] [txGainPct=80]
      sweep [outWav=outputs/ble_sweep_loop.wav] [rxGain=1] [txGainPct=80]
      rec [sec=5] [outWav=outputs/ble_rx.wav] [rxGain=1]
      cat <hex bytes...>    (e.g. cat 00 00 00 00 03)
      ptt_safety
    """)
    exit(1)
}

let args = Array(CommandLine.arguments.dropFirst())
guard let cmd = args.first else { usage() }

let mode: CommandMode
switch cmd {
case "status":
    mode = .status
case "tx_only":
    let f = args.count > 1 ? (Double(args[1]) ?? 1000.0) : 1000.0
    let s = args.count > 2 ? (Double(args[2]) ?? 5.0) : 5.0
    let tg = args.count > 3 ? (UInt8(args[3]) ?? 80) : 80
    let c: UInt8 = args.contains("--adpcm") ? 1 : 0
    mode = .txOnly(freqHz: f, seconds: s, txGainPct: tg, codec: c)
case "loopback":
    let f = args.count > 1 ? (Double(args[1]) ?? 1000.0) : 1000.0
    let s = args.count > 2 ? (Double(args[2]) ?? 5.0) : 5.0
    let w = args.count > 3 ? args[3] : "outputs/ble_loopback.wav"
    let rg = args.count > 4 ? (UInt8(args[4]) ?? 1) : 1
    let tg = args.count > 5 ? (UInt8(args[5]) ?? 80) : 80
    let c: UInt8 = args.contains("--pcm") ? 0 : 1  // 全双工环回默认 ADPCM (4.4KB/s)，加 --pcm 可切无损 PCM
    mode = .loopback(freqHz: f, seconds: s, outWav: w, rxGain: rg, txGainPct: tg, codec: c)
case "sweep":
    let w = args.count > 1 ? args[1] : "outputs/ble_sweep_loop.wav"
    let rg = args.count > 2 ? (UInt8(args[2]) ?? 1) : 1
    let tg = args.count > 3 ? (UInt8(args[3]) ?? 80) : 80
    let c: UInt8 = args.contains("--pcm") ? 0 : 1
    mode = .sweepLoop(outWav: w, rxGain: rg, txGainPct: tg, codec: c)
case "rec":
    let s = args.count > 1 ? (Double(args[1]) ?? 5.0) : 5.0
    let w = args.count > 2 ? args[2] : "outputs/ble_rx.wav"
    let rg = args.count > 3 ? (UInt8(args[3]) ?? 1) : 1
    let c: UInt8 = args.contains("--adpcm") ? 1 : 0
    mode = .record(seconds: s, outWav: w, rxGain: rg, codec: c)
case "cat":
    let bytes = args.dropFirst().compactMap { UInt8($0, radix: 16) }
    guard !bytes.isEmpty else { usage() }
    mode = .catRaw(bytes: bytes)
case "ptt_safety":
    mode = .pttSafety
default:
    usage()
}

let tester = BleTester(mode: mode)
RunLoop.main.run()
