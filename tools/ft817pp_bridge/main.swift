import AudioToolbox
import CoreAudio
import CoreBluetooth
import Darwin
import Foundation

// ============================================================================
// ft817pp_bridge — macOS 原生 BLE ↔ CoreAudio + 虚拟串口 CAT 桥接工具（适配 WSJT-X / FT8）
// 零第三方依赖，直接编译：
//   swiftc -O -framework CoreBluetooth -framework CoreAudio -framework AudioToolbox \
//     tools/ft817pp_bridge/main.swift -o tools/ft817pp_bridge/ft817pp_bridge
// ============================================================================

let kServiceUuid      = CBUUID(string: "F7817000-8170-4A3B-9C2D-465438313700")
let kCharAudioRxUuid  = CBUUID(string: "F7817001-8170-4A3B-9C2D-465438313700")
let kCharAudioTxUuid  = CBUUID(string: "F7817002-8170-4A3B-9C2D-465438313700")
let kCharCatTxUuid    = CBUUID(string: "F7817003-8170-4A3B-9C2D-465438313700")
let kCharCatRxUuid    = CBUUID(string: "F7817004-8170-4A3B-9C2D-465438313700")
let kCharCtrlStatUuid = CBUUID(string: "F7817005-8170-4A3B-9C2D-465438313700")

// ============================================================================
// 4-bit IMA-ADPCM 编解码（与 ESP32 include/ima_adpcm.h 一致，可选低带宽模式）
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
    var out = Data(capacity: 4 + pcm.count / 2)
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
            pack = UInt8(code & 0x0F); high = true
        } else {
            pack |= UInt8((code & 0x0F) << 4); out.append(pack); high = false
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
    guard count > 0, data.count >= 4 + ((count - 1) + 1) / 2 else { return [] }
    var out = [Int16](repeating: 0, count: count)
    out[0] = Int16(pred)
    var pos = data.startIndex + 4
    var high = false
    var cur: UInt8 = 0
    for i in 1..<count {
        let code: Int
        if !high {
            cur = data[pos]; pos += 1; code = Int(cur & 0x0F); high = true
        } else {
            code = Int((cur >> 4) & 0x0F); high = false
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

// ============================================================================
// 线程安全实时环形缓冲（使用 os_unfair_lock，零堆分配，适用于 CoreAudio IOProc）
// ============================================================================
final class FloatRingBuffer {
    private let capacity: Int
    private let mask: Int
    private var buf: UnsafeMutablePointer<Float>
    private var head: Int = 0
    private var tail: Int = 0
    private var lock = os_unfair_lock()

    init(capacityPowerOf2: Int) {
        precondition((capacityPowerOf2 & (capacityPowerOf2 - 1)) == 0)
        self.capacity = capacityPowerOf2
        self.mask = capacityPowerOf2 - 1
        self.buf = UnsafeMutablePointer<Float>.allocate(capacity: capacityPowerOf2)
        self.buf.initialize(repeating: 0.0, count: capacityPowerOf2)
    }

    deinit {
        buf.deallocate()
    }

    func clear() {
        os_unfair_lock_lock(&lock)
        head = 0
        tail = 0
        os_unfair_lock_unlock(&lock)
    }

    func available() -> Int {
        os_unfair_lock_lock(&lock)
        let n = head &- tail
        os_unfair_lock_unlock(&lock)
        return n
    }

    @discardableResult
    func push(_ sample: Float) -> Bool {
        os_unfair_lock_lock(&lock)
        let avail = head &- tail
        if avail >= capacity {
            // 溢出时丢弃最旧样本，保持低延迟
            tail &+= 1
        }
        buf[head & mask] = sample
        head &+= 1
        os_unfair_lock_unlock(&lock)
        return true
    }

    func pushArray(_ samples: [Float]) {
        os_unfair_lock_lock(&lock)
        for s in samples {
            if (head &- tail) >= capacity {
                tail &+= 1
            }
            buf[head & mask] = s
            head &+= 1
        }
        os_unfair_lock_unlock(&lock)
    }

    func pushPcm16(_ samples: [Int16]) {
        let scale: Float = 1.0 / 32768.0
        os_unfair_lock_lock(&lock)
        for s in samples {
            if (head &- tail) >= capacity {
                tail &+= 1
            }
            buf[head & mask] = Float(s) * scale
            head &+= 1
        }
        os_unfair_lock_unlock(&lock)
    }

    func popOne() -> Float? {
        os_unfair_lock_lock(&lock)
        if head == tail {
            os_unfair_lock_unlock(&lock)
            return nil
        }
        let v = buf[tail & mask]
        tail &+= 1
        os_unfair_lock_unlock(&lock)
        return v
    }

    func popPcm16(count: Int) -> [Int16]? {
        os_unfair_lock_lock(&lock)
        if (head &- tail) < count {
            os_unfair_lock_unlock(&lock)
            return nil
        }
        var out = [Int16](repeating: 0, count: count)
        for i in 0..<count {
            let f = max(-1.0, min(0.999969, buf[tail & mask]))
            out[i] = Int16(f * 32767.0)
            tail &+= 1
        }
        os_unfair_lock_unlock(&lock)
        return out
    }
}

// ============================================================================
// WSPR 级无振荡 4 点三次 Hermite 重采样器（8kHz BLE -> 48kHz CoreAudio）
// 采用「纯开环累计样本比 + 极轻 1 阶纯比例水位稳态微调」（无二次积分、无低通相移滞后，
// 相位裕度 90° 数学上绝不振荡；30ms BLE 抖动仅引入 ±0.009Hz，WSPR 2 分钟曲线笔直）
// ============================================================================
final class AdaptiveRxResampler {
    private let ring: FloatRingBuffer
    private let outRate: Double
    private let targetFillSamples: Double
    private let resumeFillSamples: Double
    private let fixedRateHz: Double?

    private var playing = false
    private var s0: Float = 0
    private var s1: Float = 0
    private var s2: Float = 0
    private var s3: Float = 0
    private var frac: Double = 0.0

    // 开环晶振比统计（跨 BLE 线程写入 totalInSamples，CoreAudio 线程读取，用 os_unfair_lock 保护）
    private var countLock = os_unfair_lock()
    private var totalInSamples: Double = 0.0
    private var totalOutSamples: Double = 0.0
    private var lockedInRateHz: Double = 8022.4  // ESP32-C3 APB 分频实测初值
    private var stepSize: Double
    private var controlCounter: Int = 0

    private(set) var currentInRateHz: Double = 8022.4
    private(set) var underruns: Int = 0
    private(set) var peakAbs: Float = 0.0
    var outputScale: Float = 1.0

    init(ring: FloatRingBuffer, outRate: Double, targetFillMs: Double = 200.0, fixedRateHz: Double? = nil) {
        self.ring = ring
        self.outRate = outRate
        self.targetFillSamples = 8000.0 * targetFillMs / 1000.0
        self.resumeFillSamples = 8000.0 * max(100.0, targetFillMs * 0.70) / 1000.0
        self.fixedRateHz = fixedRateHz
        if let f = fixedRateHz {
            self.lockedInRateHz = f
            self.currentInRateHz = f
        }
        self.stepSize = self.currentInRateHz / outRate
    }

    // BLE 收到每包 RX 音频时调用，用于纯开环精确测量 ESP32 相对 Mac 声卡的真实晶振采样率
    func noteIncomingSamples(_ count: Int) {
        guard count > 0 else { return }
        os_unfair_lock_lock(&countLock)
        if playing {
            totalInSamples += Double(count)
        }
        os_unfair_lock_unlock(&countLock)
    }

    func reset() {
        playing = false
        s0 = 0; s1 = 0; s2 = 0; s3 = 0
        frac = 0.0
        controlCounter = 0
        os_unfair_lock_lock(&countLock)
        totalInSamples = 0.0
        totalOutSamples = 0.0
        os_unfair_lock_unlock(&countLock)
        currentInRateHz = fixedRateHz ?? lockedInRateHz
        stepSize = currentInRateHz / outRate
    }

    func pullOutputFrame() -> Float {
        let avail = ring.available()
        if !playing {
            if Double(avail) >= resumeFillSamples {
                s0 = 0
                s1 = ring.popOne() ?? 0
                s2 = ring.popOne() ?? 0
                s3 = ring.popOne() ?? 0
                frac = 0.0
                os_unfair_lock_lock(&countLock)
                totalInSamples = 0.0
                totalOutSamples = 0.0
                os_unfair_lock_unlock(&countLock)
                playing = true
            } else {
                return 0.0
            }
        }

        // 每 4096 输出样本 (~85ms) 更新一次：纯开环累计比 + 极轻 1 阶比例稳态微调
        controlCounter += 1
        if controlCounter >= 4096 {
            controlCounter = 0
            os_unfair_lock_lock(&countLock)
            totalOutSamples += 4096.0
            let inS = totalInSamples
            let outS = totalOutSamples
            os_unfair_lock_unlock(&countLock)

            // 防极端堆积保护 (>600ms)
            let maxSamples = Int(targetFillSamples * 3.0)
            if avail > maxSamples {
                let drop = avail - Int(targetFillSamples)
                for _ in 0..<drop { _ = ring.popOne() }
            }

            if let fixed = fixedRateHz {
                currentInRateHz = fixed
                stepSize = fixed / outRate
            } else {
                // 开环测量超过 4 秒 (192000 样本) 后启用精确累计晶振比（时间越长越稳，无任何反馈环相移）
                if outS >= outRate * 4.0 && inS > 0 {
                    let measuredHz = (inS / outS) * outRate
                    if measuredHz >= 7930.0 && measuredHz <= 8070.0 {
                        // 随采样时间拉长自然收敛至真实晶振常数
                        lockedInRateHz = lockedInRateHz * 0.95 + measuredHz * 0.05
                    }
                }
                // 极轻 1 阶纯比例水位微调（无积分、无低通滞后 -> 90° 相位裕度绝不振荡）
                // 30ms BLE 突发抖动 -> 0.03 * 0.0002 = 6 ppm = 0.009 Hz @ 1500Hz
                let errSec = (Double(ring.available()) - targetFillSamples) / 8000.0
                let trim = max(-0.0004, min(0.0004, errSec * 0.0002))
                currentInRateHz = lockedInRateHz * (1.0 + trim)
                stepSize = currentInRateHz / outRate
            }
        }

        // 4 点三次 Hermite 插值 + [-0.99, +0.99] 防过冲限幅
        let t = Float(frac)
        let c0 = s1
        let c1 = 0.5 * (s2 - s0)
        let c2 = s0 - 2.5 * s1 + 2.0 * s2 - 0.5 * s3
        let c3 = 0.5 * (s3 - s0) + 1.5 * (s1 - s2)
        let rawOut = (((c3 * t + c2) * t + c1) * t + c0) * outputScale
        let out = max(-0.99, min(0.99, rawOut))

        let a = abs(out)
        if a > peakAbs { peakAbs = a }

        frac += stepSize
        while frac >= 1.0 {
            frac -= 1.0
            if let next = ring.popOne() {
                s0 = s1; s1 = s2; s2 = s3; s3 = next
            } else {
                underruns += 1
                playing = false
                s0 = 0; s1 = 0; s2 = 0; s3 = 0
                frac = 0.0
                break
            }
        }
        return out
    }

    func readAndResetPeak() -> Float {
        let p = peakAbs
        peakAbs = 0.0
        return p
    }
}

// ============================================================================
// 49 阶 3.0kHz 抗混叠低通 FIR + 分数倍抽取（CoreAudio 48kHz -> BLE 8kHz）
// ============================================================================
final class TxDecimator {
    private let inRate: Double
    private let taps: Int = 49
    private var coeffs: [Float]
    private var history: [Float]
    private var histPos: Int = 0
    private var phaseAcc: Double = 0.0
    private let ratio: Double
    private(set) var peakAbs: Float = 0.0

    init(inRate: Double, cutoffHz: Double = 3000.0) {
        self.inRate = inRate
        self.ratio = inRate / 8000.0
        self.history = [Float](repeating: 0.0, count: 49)
        var c = [Float](repeating: 0.0, count: 49)
        let fc = cutoffHz / inRate
        let mid = 24
        var sum: Double = 0.0
        for i in 0..<49 {
            let n = Double(i - mid)
            let sinc = (i == mid) ? (2.0 * fc) : (sin(2.0 * Double.pi * fc * n) / (Double.pi * n))
            // Blackman 窗（阻带抑制 >65 dB）
            let w = 0.42 - 0.5 * cos(2.0 * Double.pi * Double(i) / 48.0)
                  + 0.08 * cos(4.0 * Double.pi * Double(i) / 48.0)
            let v = sinc * w
            c[i] = Float(v)
            sum += v
        }
        for i in 0..<49 { c[i] = Float(Double(c[i]) / sum) }
        self.coeffs = c
    }

    func processInputSample(_ x: Float, onOut8k: (Float) -> Void) {
        let a = abs(x)
        if a > peakAbs { peakAbs = a }

        history[histPos] = x
        histPos += 1
        if histPos >= taps { histPos = 0 }

        phaseAcc += 1.0
        if phaseAcc >= ratio {
            phaseAcc -= ratio
            var acc: Float = 0.0
            var idx = histPos
            for k in 0..<taps {
                acc += history[idx] * coeffs[k]
                idx += 1
                if idx >= taps { idx = 0 }
            }
            onOut8k(acc)
        }
    }

    func readAndResetPeak() -> Float {
        let p = peakAbs
        peakAbs = 0.0
        return p
    }
}

// ============================================================================
// CoreAudio HAL 设备辅助工具
// ============================================================================
struct AudioDevInfo {
    let id: AudioDeviceID
    let name: String
    let inChannels: Int
    let outChannels: Int
    let sampleRate: Double
}

func getAudioStringProp(_ devId: AudioDeviceID, selector: AudioObjectPropertySelector) -> String {
    var addr = AudioObjectPropertyAddress(
        mSelector: selector,
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain
    )
    var cfStr: Unmanaged<CFString>?
    var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
    let st = AudioObjectGetPropertyData(devId, &addr, 0, nil, &size, &cfStr)
    if st == noErr, let s = cfStr?.takeRetainedValue() {
        return s as String
    }
    return "Unknown"
}

func getChannelCount(_ devId: AudioDeviceID, scope: AudioObjectPropertyScope) -> Int {
    var addr = AudioObjectPropertyAddress(
        mSelector: kAudioDevicePropertyStreamConfiguration,
        mScope: scope,
        mElement: kAudioObjectPropertyElementMain
    )
    var size: UInt32 = 0
    guard AudioObjectGetPropertyDataSize(devId, &addr, 0, nil, &size) == noErr, size > 0 else {
        return 0
    }
    let raw = UnsafeMutableRawPointer.allocate(byteCount: Int(size), alignment: MemoryLayout<AudioBufferList>.alignment)
    defer { raw.deallocate() }
    guard AudioObjectGetPropertyData(devId, &addr, 0, nil, &size, raw) == noErr else { return 0 }
    let listPtr = UnsafeMutableAudioBufferListPointer(raw.assumingMemoryBound(to: AudioBufferList.self))
    return listPtr.reduce(0) { $0 + Int($1.mNumberChannels) }
}

func getNominalSampleRate(_ devId: AudioDeviceID) -> Double {
    var addr = AudioObjectPropertyAddress(
        mSelector: kAudioDevicePropertyNominalSampleRate,
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain
    )
    var sr: Float64 = 48000.0
    var size = UInt32(MemoryLayout<Float64>.size)
    _ = AudioObjectGetPropertyData(devId, &addr, 0, nil, &size, &sr)
    return sr
}

func getDefaultOutputDevice() -> AudioDeviceID {
    var addr = AudioObjectPropertyAddress(
        mSelector: kAudioHardwarePropertyDefaultOutputDevice,
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain
    )
    var devId: AudioDeviceID = 0
    var size = UInt32(MemoryLayout<AudioDeviceID>.size)
    _ = AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &addr, 0, nil, &size, &devId)
    return devId
}

func listAudioDevices() -> [AudioDevInfo] {
    var addr = AudioObjectPropertyAddress(
        mSelector: kAudioHardwarePropertyDevices,
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain
    )
    var size: UInt32 = 0
    guard AudioObjectGetPropertyDataSize(AudioObjectID(kAudioObjectSystemObject), &addr, 0, nil, &size) == noErr else {
        return []
    }
    let count = Int(size) / MemoryLayout<AudioDeviceID>.size
    var ids = [AudioDeviceID](repeating: 0, count: count)
    guard AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &addr, 0, nil, &size, &ids) == noErr else {
        return []
    }
    return ids.map { id in
        AudioDevInfo(
            id: id,
            name: getAudioStringProp(id, selector: kAudioDevicePropertyDeviceNameCFString),
            inChannels: getChannelCount(id, scope: kAudioDevicePropertyScopeInput),
            outChannels: getChannelCount(id, scope: kAudioDevicePropertyScopeOutput),
            sampleRate: getNominalSampleRate(id)
        )
    }
}

// ============================================================================
// CoreAudio 双向实时引擎（支持单 BlackHole 2ch 左右分道 / 独立双设备 / 监听扬声器）
// ============================================================================
final class CoreAudioBridge {
    let rxRing = FloatRingBuffer(capacityPowerOf2: 16384)
    let txRing = FloatRingBuffer(capacityPowerOf2: 16384)
    let monRing = FloatRingBuffer(capacityPowerOf2: 16384)

    var rxResampler: AdaptiveRxResampler?
    var monResampler: AdaptiveRxResampler?
    var txDecimator: TxDecimator?

    private var mainDevId: AudioDeviceID = 0
    private var mainProcId: AudioDeviceIOProcID?
    private var txOnlyDevId: AudioDeviceID = 0
    private var txOnlyProcId: AudioDeviceIOProcID?
    private var monDevId: AudioDeviceID = 0
    private var monProcId: AudioDeviceIOProcID?

    private var splitSameDevice = false
    private var rxOutChannel: Int = 0   // 0=Left, -1=Both
    private var txInChannel: Int = 1    // 1=Right, 0=Left
    private var monitorGain: Float = 0.5
    var txCaptureEnabled = false
    var rxOutputMuted = false

    func start(rxDev: AudioDevInfo?, txDev: AudioDevInfo?, monitor: Bool, rxScale: Float = 1.0, fixedRxRateHz: Double? = nil) -> Bool {
        if let rx = rxDev, let tx = txDev, rx.id == tx.id {
            // 单个全双工虚拟声卡（如 BlackHole 2ch）：Left(ch0)=RX 进 WSJT-X，Right(ch1)=TX 出 WSJT-X
            splitSameDevice = true
            rxOutChannel = 0
            txInChannel = (tx.inChannels >= 2) ? 1 : 0
            mainDevId = rx.id
            rxResampler = AdaptiveRxResampler(ring: rxRing, outRate: rx.sampleRate, targetFillMs: 200.0, fixedRateHz: fixedRxRateHz)
            rxResampler?.outputScale = rxScale
            txDecimator = TxDecimator(inRate: tx.sampleRate, cutoffHz: 3000.0)

            let st = AudioDeviceCreateIOProcIDWithBlock(&mainProcId, mainDevId, nil) { [weak self] _, inInput, _, outOutput, _ in
                guard let self = self else { return }
                self.processOutputBufferList(outOutput, resampler: self.rxResampler, channel: self.rxOutChannel, muted: self.rxOutputMuted)
                self.processInputBufferList(inInput, channel: self.txInChannel)
            }
            if st != noErr || mainProcId == nil {
                print("[AUDIO ERR] Failed to create IOProc on '\(rx.name)' (OSStatus=\(st))")
                return false
            }
            let st2 = AudioDeviceStart(mainDevId, mainProcId)
            if st2 != noErr {
                print("[AUDIO ERR] Failed to start '\(rx.name)' (OSStatus=\(st2))")
                return false
            }
            print("[AUDIO] Opened '\(rx.name)' @ \(Int(rx.sampleRate))Hz (Split Mode: Left=RX->WSJT-X, Right=TX<-WSJT-X)")
        } else {
            // 独立设备模式（例如 BlackHole 2ch + BlackHole 16ch，或仅接扬声器试听）
            if let rx = rxDev {
                mainDevId = rx.id
                rxOutChannel = -1  // 输出到所有声道
                rxResampler = AdaptiveRxResampler(ring: rxRing, outRate: rx.sampleRate, targetFillMs: 200.0)
                rxResampler?.outputScale = rxScale
                let st = AudioDeviceCreateIOProcIDWithBlock(&mainProcId, mainDevId, nil) { [weak self] _, _, _, outOutput, _ in
                    guard let self = self else { return }
                    self.processOutputBufferList(outOutput, resampler: self.rxResampler, channel: -1, muted: self.rxOutputMuted)
                }
                if st == noErr, let pid = mainProcId, AudioDeviceStart(mainDevId, pid) == noErr {
                    print("[AUDIO] Opened RX output '\(rx.name)' @ \(Int(rx.sampleRate))Hz")
                } else {
                    print("[AUDIO ERR] Failed to start RX output '\(rx.name)'")
                    return false
                }
            }
            if let tx = txDev {
                txOnlyDevId = tx.id
                txInChannel = 0
                txDecimator = TxDecimator(inRate: tx.sampleRate, cutoffHz: 3000.0)
                let st = AudioDeviceCreateIOProcIDWithBlock(&txOnlyProcId, txOnlyDevId, nil) { [weak self] _, inInput, _, _, _ in
                    guard let self = self else { return }
                    self.processInputBufferList(inInput, channel: 0)
                }
                if st == noErr, let pid = txOnlyProcId, AudioDeviceStart(txOnlyDevId, pid) == noErr {
                    print("[AUDIO] Opened TX input '\(tx.name)' @ \(Int(tx.sampleRate))Hz")
                } else {
                    print("[AUDIO ERR] Failed to start TX input '\(tx.name)'")
                    return false
                }
            }
        }

        // 可选同步监听（输出到 Mac 系统默认扬声器）
        if monitor {
            let defOut = getDefaultOutputDevice()
            if defOut != 0 && defOut != mainDevId {
                let sr = getNominalSampleRate(defOut)
                let name = getAudioStringProp(defOut, selector: kAudioDevicePropertyDeviceNameCFString)
                monDevId = defOut
                monResampler = AdaptiveRxResampler(ring: monRing, outRate: sr, targetFillMs: 200.0)
                monResampler?.outputScale = rxScale
                let st = AudioDeviceCreateIOProcIDWithBlock(&monProcId, monDevId, nil) { [weak self] _, _, _, outOutput, _ in
                    guard let self = self else { return }
                    self.processOutputBufferList(outOutput, resampler: self.monResampler, channel: -1, muted: self.rxOutputMuted, gain: self.monitorGain)
                }
                if st == noErr, let pid = monProcId, AudioDeviceStart(monDevId, pid) == noErr {
                    print("[AUDIO] RX Monitor enabled on '\(name)' @ \(Int(sr))Hz")
                }
            }
        }
        return true
    }

    func stop() {
        if let pid = mainProcId {
            AudioDeviceStop(mainDevId, pid)
            AudioDeviceDestroyIOProcID(mainDevId, pid)
            mainProcId = nil
        }
        if let pid = txOnlyProcId {
            AudioDeviceStop(txOnlyDevId, pid)
            AudioDeviceDestroyIOProcID(txOnlyDevId, pid)
            txOnlyProcId = nil
        }
        if let pid = monProcId {
            AudioDeviceStop(monDevId, pid)
            AudioDeviceDestroyIOProcID(monDevId, pid)
            monProcId = nil
        }
    }

    private func processOutputBufferList(_ outPtr: UnsafeMutablePointer<AudioBufferList>?,
                                         resampler: AdaptiveRxResampler?,
                                         channel: Int,
                                         muted: Bool,
                                         gain: Float = 1.0) {
        guard let outPtr = outPtr, let resampler = resampler else { return }
        let list = UnsafeMutableAudioBufferListPointer(outPtr)
        guard !list.isEmpty else { return }

        if list.count == 1 {
            // Interleaved Float32 缓冲（BlackHole / MacBook Speakers 常见格式）
            let ab = list[0]
            let nCh = Int(ab.mNumberChannels)
            guard nCh > 0, let raw = ab.mData else { return }
            let totalFloats = Int(ab.mDataByteSize) / MemoryLayout<Float>.size
            let frames = totalFloats / nCh
            let ptr = raw.assumingMemoryBound(to: Float.self)
            for f in 0..<frames {
                let sample: Float = muted ? 0.0 : (resampler.pullOutputFrame() * gain)
                for c in 0..<nCh {
                    if channel < 0 || c == channel {
                        ptr[f * nCh + c] = sample
                    } else {
                        ptr[f * nCh + c] = 0.0  // 保持另一声道静音，防止串入 TX 通道
                    }
                }
            }
        } else {
            // Non-interleaved（每声道独立 AudioBuffer）
            let frames = Int(list[0].mDataByteSize) / MemoryLayout<Float>.size
            for f in 0..<frames {
                let sample: Float = muted ? 0.0 : (resampler.pullOutputFrame() * gain)
                for (c, ab) in list.enumerated() {
                    guard let raw = ab.mData else { continue }
                    let ptr = raw.assumingMemoryBound(to: Float.self)
                    ptr[f] = (channel < 0 || c == channel) ? sample : 0.0
                }
            }
        }
    }

    private func processInputBufferList(_ inPtr: UnsafePointer<AudioBufferList>?, channel: Int) {
        guard let inPtr = inPtr, let dec = txDecimator else { return }
        let mutPtr = UnsafeMutablePointer(mutating: inPtr)
        let list = UnsafeMutableAudioBufferListPointer(mutPtr)
        guard !list.isEmpty else { return }

        if list.count == 1 {
            let ab = list[0]
            let nCh = Int(ab.mNumberChannels)
            guard nCh > 0, let raw = ab.mData else { return }
            let ch = min(channel, nCh - 1)
            let frames = (Int(ab.mDataByteSize) / MemoryLayout<Float>.size) / nCh
            let ptr = raw.assumingMemoryBound(to: Float.self)
            for f in 0..<frames {
                let x = ptr[f * nCh + ch]
                dec.processInputSample(x) { [weak self] out8k in
                    if self?.txCaptureEnabled == true {
                        self?.txRing.push(out8k)
                    }
                }
            }
        } else {
            let ch = min(channel, list.count - 1)
            let ab = list[ch]
            guard let raw = ab.mData else { return }
            let frames = Int(ab.mDataByteSize) / MemoryLayout<Float>.size
            let ptr = raw.assumingMemoryBound(to: Float.self)
            for f in 0..<frames {
                dec.processInputSample(ptr[f]) { [weak self] out8k in
                    if self?.txCaptureEnabled == true {
                        self?.txRing.push(out8k)
                    }
                }
            }
        }
    }
}

// ============================================================================
// POSIX 虚拟串口 PTY（供 WSJT-X 直接作为 Yaesu FT-817 CAT 串口连接）
// ============================================================================
final class VirtualCatPort {
    private var masterFd: Int32 = -1
    private var slaveFd: Int32 = -1  // 保持打开避免 WSJT-X 反复开关串口触发 master EOF
    private var readSrc: DispatchSourceRead?
    private let symlinkPath: String
    private(set) var slavePath: String = ""

    private var frameBuf = [UInt8]()
    private var lastByteTime: Double = 0
    var onCatFrame: (([UInt8]) -> Void)?

    init(symlinkPath: String) {
        self.symlinkPath = symlinkPath
    }

    func start() -> Bool {
        var mfd: Int32 = -1
        var sfd: Int32 = -1
        var nameBuf = [CChar](repeating: 0, count: 256)
        guard openpty(&mfd, &sfd, &nameBuf, nil, nil) == 0 else {
            print("[PTY ERR] openpty failed: errno=\(errno)")
            return false
        }
        masterFd = mfd
        slaveFd = sfd
        slavePath = String(cString: nameBuf)

        // 设为原始二进制模式（关闭回显、换行转换与流控）
        var tio = termios()
        if tcgetattr(slaveFd, &tio) == 0 {
            cfmakeraw(&tio)
            tcsetattr(slaveFd, TCSANOW, &tio)
        }
        let flags = fcntl(masterFd, F_GETFL, 0)
        _ = fcntl(masterFd, F_SETFL, flags | O_NONBLOCK)

        // 创建固定路径软链接 /tmp/ft817pp_cat -> /dev/ttysXXX
        unlink(symlinkPath)
        if symlink(slavePath, symlinkPath) != 0 {
            print("[PTY WARN] Could not create symlink \(symlinkPath) -> \(slavePath) (errno=\(errno))")
        }

        let src = DispatchSource.makeReadSource(fileDescriptor: masterFd, queue: .main)
        src.setEventHandler { [weak self] in
            self?.handleMasterReadable()
        }
        src.resume()
        readSrc = src

        print("[CAT PTY] Virtual FT-817 serial port ready: \(symlinkPath) -> \(slavePath)")
        return true
    }

    func writeToHost(_ data: Data) {
        guard masterFd >= 0, !data.isEmpty else { return }
        data.withUnsafeBytes { raw in
            guard let base = raw.baseAddress else { return }
            _ = write(masterFd, base, data.count)
        }
    }

    func stop() {
        readSrc?.cancel()
        readSrc = nil
        if masterFd >= 0 { close(masterFd); masterFd = -1 }
        if slaveFd >= 0 { close(slaveFd); slaveFd = -1 }
        unlink(symlinkPath)
    }

    private func handleMasterReadable() {
        var tmp = [UInt8](repeating: 0, count: 64)
        let now = CFAbsoluteTimeGetCurrent()
        if !frameBuf.isEmpty && (now - lastByteTime) > 0.15 {
            // 超过 150ms 丢弃残缺半帧，保持 5 字节 CAT 同步
            frameBuf.removeAll()
        }
        while true {
            let n = read(masterFd, &tmp, tmp.count)
            if n <= 0 { break }
            lastByteTime = now
            for i in 0..<n {
                frameBuf.append(tmp[i])
                if frameBuf.count == 5 {
                    let frame = frameBuf
                    frameBuf.removeAll()
                    onCatFrame?(frame)
                }
            }
        }
    }
}

// ============================================================================
// FT-817 CAT 编解码辅助（10 Hz BCD 频率 + 模式名映射）
// ============================================================================
enum Ft817CatCodec {
    static func encodeFreqBcd(_ freqHz: Double) -> [UInt8]? {
        guard freqHz.isFinite, freqHz >= 100_000.0, freqHz <= 470_000_000.0 else {
            return nil
        }
        var val10 = UInt64((freqHz + 5.0) / 10.0)
        var digits = [UInt8](repeating: 0, count: 8)
        for i in stride(from: 7, through: 0, by: -1) {
            digits[i] = UInt8(val10 % 10)
            val10 /= 10
        }
        return [
            (digits[0] << 4) | digits[1],
            (digits[2] << 4) | digits[3],
            (digits[4] << 4) | digits[5],
            (digits[6] << 4) | digits[7],
            0x01,
        ]
    }

    static func decodeFreqBcd(_ bcd: [UInt8]) -> UInt64? {
        guard bcd.count >= 4 else { return nil }
        var val10: UInt64 = 0
        for i in 0..<4 {
            let hi = (bcd[i] >> 4) & 0x0F
            let lo = bcd[i] & 0x0F
            guard hi <= 9, lo <= 9 else { return nil }
            val10 = val10 * 100 + UInt64(hi) * 10 + UInt64(lo)
        }
        return val10 * 10
    }

    static func modeToHamlib(_ raw: UInt8) -> (String, Int) {
        let narrow = (raw & 0x80) != 0
        switch raw & 0x7F {
        case 0x00: return ("LSB", 2400)
        case 0x01: return ("USB", 2400)
        case 0x02: return ("CW", narrow ? 500 : 2400)
        case 0x03: return ("CWR", narrow ? 500 : 2400)
        case 0x04: return ("AM", 6000)
        case 0x06: return ("WFM", 150000)
        case 0x08: return ("FM", narrow ? 9000 : 15000)
        case 0x0A: return ("PKTUSB", 2400)
        case 0x0C: return ("PKTFM", 15000)
        default:   return ("USB", 2400)
        }
    }

    static func hamlibToMode(_ name: String) -> UInt8? {
        switch name.uppercased() {
        case "LSB":                       return 0x00
        case "USB":                       return 0x01
        case "CW":                        return 0x02
        case "CWR":                       return 0x03
        case "AM":                        return 0x04
        case "WFM":                       return 0x06
        case "FM", "FMN":                 return 0x08
        case "DIG", "DATA", "PKTUSB", "PKTLSB", "RTTY", "RTTYR":
            return 0x0A
        case "PKTFM", "PKT":              return 0x0C
        default:                          return nil
        }
    }
}

// ============================================================================
// 内置轻量 Hamlib rigctld TCP 服务（直连 Gpredict / rigctl -m 2，零第三方依赖）
// ============================================================================
final class RigctldServer {
    private final class Client {
        let id: Int
        let fd: Int32
        var readSrc: DispatchSourceRead?
        var rxBuf = Data()
        init(id: Int, fd: Int32) {
            self.id = id
            self.fd = fd
        }
    }

    let port: UInt16
    private let queue: DispatchQueue
    private var listenFd: Int32 = -1
    private var acceptSrc: DispatchSourceRead?
    private var clients = [Int: Client]()
    private var nextClientId: Int = 1

    var verbose: Bool = false
    var onCommand: ((String, @escaping (String, Bool) -> Void) -> Void)?

    var clientCount: Int { clients.count }

    init(port: UInt16, queue: DispatchQueue) {
        self.port = port
        self.queue = queue
    }

    func start() -> Bool {
        let fd = socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else {
            print("[RIGCTLD ERR] socket() failed: errno=\(errno)")
            return false
        }

        var yes: Int32 = 1
        _ = setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, socklen_t(MemoryLayout<Int32>.size))
        _ = setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, socklen_t(MemoryLayout<Int32>.size))

        let flags = fcntl(fd, F_GETFL, 0)
        _ = fcntl(fd, F_SETFL, flags | O_NONBLOCK)

        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = port.bigEndian
        addr.sin_addr = in_addr(s_addr: INADDR_LOOPBACK.bigEndian)

        let bindRes = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard bindRes == 0 else {
            print("[RIGCTLD ERR] bind(127.0.0.1:\(port)) failed: errno=\(errno)")
            close(fd)
            return false
        }

        guard listen(fd, 8) == 0 else {
            print("[RIGCTLD ERR] listen() failed: errno=\(errno)")
            close(fd)
            return false
        }

        listenFd = fd
        let src = DispatchSource.makeReadSource(fileDescriptor: fd, queue: queue)
        src.setEventHandler { [weak self] in
            self?.acceptClients()
        }
        src.resume()
        acceptSrc = src

        print("[RIGCTLD] Listening on 127.0.0.1:\(port) (Gpredict / Hamlib NET compatible)")
        return true
    }

    func stop() {
        acceptSrc?.cancel()
        acceptSrc = nil
        if listenFd >= 0 {
            close(listenFd)
            listenFd = -1
        }
        for (_, c) in clients {
            c.readSrc?.cancel()
            c.readSrc = nil
            close(c.fd)
        }
        clients.removeAll()
    }

    private func acceptClients() {
        while true {
            var addr = sockaddr_in()
            var addrLen = socklen_t(MemoryLayout<sockaddr_in>.size)
            let cfd = withUnsafeMutablePointer(to: &addr) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    Darwin.accept(listenFd, $0, &addrLen)
                }
            }
            if cfd < 0 { break }

            var yes: Int32 = 1
            _ = setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE, &yes, socklen_t(MemoryLayout<Int32>.size))
            _ = setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &yes, socklen_t(MemoryLayout<Int32>.size))
            let flags = fcntl(cfd, F_GETFL, 0)
            _ = fcntl(cfd, F_SETFL, flags | O_NONBLOCK)

            let cid = nextClientId
            nextClientId += 1
            let client = Client(id: cid, fd: cfd)
            let src = DispatchSource.makeReadSource(fileDescriptor: cfd, queue: queue)
            src.setEventHandler { [weak self] in
                self?.readFromClient(cid)
            }
            client.readSrc = src
            clients[cid] = client
            src.resume()
            print("[RIGCTLD] Client #\(cid) connected (active=\(clients.count))")
        }
    }

    private func readFromClient(_ cid: Int) {
        guard let client = clients[cid] else { return }
        var tmp = [UInt8](repeating: 0, count: 512)
        while true {
            let n = read(client.fd, &tmp, tmp.count)
            if n > 0 {
                client.rxBuf.append(tmp, count: n)
                processBufferedLines(client)
            } else if n == 0 {
                closeClient(cid)
                return
            } else {
                if errno == EAGAIN || errno == EWOULDBLOCK { break }
                closeClient(cid)
                return
            }
        }
    }

    private func processBufferedLines(_ client: Client) {
        let nl = UInt8(ascii: "\n")
        while let idx = client.rxBuf.firstIndex(of: nl) {
            let lineData = client.rxBuf.subdata(in: client.rxBuf.startIndex..<idx)
            client.rxBuf.removeSubrange(client.rxBuf.startIndex...idx)
            guard let rawLine = String(data: lineData, encoding: .utf8) else { continue }
            let line = rawLine.trimmingCharacters(in: .whitespacesAndNewlines)
            if line.isEmpty { continue }
            if verbose {
                print("[RIGCTLD <- #\(client.id)] \(line)")
            }
            let cid = client.id
            onCommand?(line) { [weak self] reply, shouldClose in
                guard let self = self else { return }
                if !reply.isEmpty {
                    self.sendToClient(cid, text: reply)
                }
                if shouldClose {
                    self.closeClient(cid)
                }
            }
        }
        // 防御异常客户端发送超长无换行垃圾数据
        if client.rxBuf.count > 4096 {
            client.rxBuf.removeAll()
        }
    }

    private func sendToClient(_ cid: Int, text: String) {
        guard let client = clients[cid] else { return }
        if verbose {
            let oneLine = text.replacingOccurrences(of: "\n", with: "\\n")
            print("[RIGCTLD -> #\(cid)] \(oneLine)")
        }
        guard let data = text.data(using: .utf8), !data.isEmpty else { return }
        data.withUnsafeBytes { raw in
            guard let base = raw.baseAddress else { return }
            var offset = 0
            while offset < data.count {
                let n = Darwin.write(client.fd, base.advanced(by: offset), data.count - offset)
                if n > 0 {
                    offset += n
                } else {
                    if errno == EAGAIN || errno == EWOULDBLOCK { break }
                    closeClient(cid)
                    return
                }
            }
        }
    }

    private func closeClient(_ cid: Int) {
        guard let client = clients.removeValue(forKey: cid) else { return }
        client.readSrc?.cancel()
        client.readSrc = nil
        close(client.fd)
        print("[RIGCTLD] Client #\(cid) disconnected (active=\(clients.count))")
    }
}

// ============================================================================
// 主桥接控制器：CoreBluetooth + CoreAudio + Virtual PTY CAT + 内置 rigctld + PTT 安全看门狗
// ============================================================================
struct BridgeConfig {
    var rxDeviceName: String? = nil
    var txDeviceName: String? = nil
    var ptyPath: String = "/tmp/ft817pp_cat"
    var rigctldPort: UInt16? = nil   // 可选：启用内置 Hamlib rigctld TCP 服务（如 4532，直连 Gpredict）
    var codec: UInt8 = 0x00          // 默认 0x00 = PCM16LE 无损（推荐 FT8 弱信号）
    var rxGain: UInt8 = 1
    var rxScale: Float = 1.0         // 软件 RX 输出缩放 (0.05..2.0，不改变模拟前端)
    var fixedRxRateHz: Double? = nil // 可选强制锁定 RX 采样率（如 8017.0，彻底关闭自适应）
    var txGainPct: UInt8 = 80
    var pttTotSec: UInt16? = nil     // 可选：连接时配置 ESP32 硬件 PTT TOT (5..180s，如 WSPR 设 130)
    var hwPttOnCat: Bool = true      // 拦截 CAT 0x08/0x88 转硬件 D4 PTT（带断连急停保护）
    var monitor: Bool = false        // 同步输出到 Mac 扬声器监听
    var noAudio: Bool = false
    var voxTest: Bool = false        // 可选 VOX 模式（不依赖 CAT 自动触发发射）
    var alwaysTx: Bool = false       // 调试模式：不拉 PTT，持续将 BlackHole TX 音频发往 ESP32 D1
    var verboseCat: Bool = false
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
}

final class Ft817ppBridge: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {
    private struct CatStep {
        let frame: [UInt8]
        let expectedLen: Int
        let timeoutMs: Int
        init(_ frame: [UInt8], expectedLen: Int, timeoutMs: Int = 400) {
            self.frame = frame
            self.expectedLen = expectedLen
            self.timeoutMs = timeoutMs
        }
    }

    private final class CatTransaction {
        let steps: [CatStep]
        var stepIndex: Int = 0
        var responses = [[UInt8]]()
        let completion: ([[UInt8]]?) -> Void
        init(steps: [CatStep], completion: @escaping ([[UInt8]]?) -> Void) {
            self.steps = steps
            self.completion = completion
        }
    }

    let cfg: BridgeConfig
    let audio = CoreAudioBridge()
    let catPort: VirtualCatPort
    let bleQueue = DispatchQueue(label: "ft817pp.ble", qos: .userInteractive)
    var rigctld: RigctldServer?

    var central: CBCentralManager!
    var peripheral: CBPeripheral?
    var chAudioRx: CBCharacteristic?
    var chAudioTx: CBCharacteristic?
    var chCatTx: CBCharacteristic?
    var chCatRx: CBCharacteristic?
    var chCtrlStat: CBCharacteristic?

    var bleReady = false
    var shuttingDown = false
    var lastStatus: StatusPacket?
    var pttActive = false
    var txSeq: UInt16 = 0
    var txAdpcmIdx: Int = 0
    var lastRxSeq: UInt16?

    // 内置 rigctld 状态与 CAT 串行事务队列（仅在 bleQueue 访问）
    private var activeCatTxn: CatTransaction?
    private var activeCatBuf = [UInt8]()
    private var activeCatTimer: DispatchSourceTimer?
    private var catTxnQueue = [CatTransaction]()
    private var currentVfo: String = "VFOA"
    private var lastSplitFreqHz: UInt64?
    private var lastSplitMode: (String, Int) = ("USB", 2400)

    // 统计计数
    var rxPkts: Int = 0
    var rxGaps: Int = 0
    var prevRxGaps: Int = 0
    var txPkts: Int = 0
    var txBackpressure: Int = 0
    var catTxCount: Int = 0
    var catRxCount: Int = 0

    var txTimer: DispatchSourceTimer?
    var pttKeepaliveTimer: DispatchSourceTimer?
    var statsTimer: DispatchSourceTimer?

    init(cfg: BridgeConfig) {
        self.cfg = cfg
        self.catPort = VirtualCatPort(symlinkPath: cfg.ptyPath)
        super.init()
    }

    func start() {
        // 1. 启动虚拟串口 CAT
        guard catPort.start() else { exit(1) }
        catPort.onCatFrame = { [weak self] frame in
            self?.bleQueue.async {
                self?.handleCatFrameFromHost(frame)
            }
        }

        // 1b. 可选：启动内置 Hamlib rigctld TCP 服务
        if let port = cfg.rigctldPort {
            let srv = RigctldServer(port: port, queue: bleQueue)
            srv.verbose = cfg.verboseCat
            srv.onCommand = { [weak self] line, reply in
                self?.handleRigctldCommand(line, reply: reply)
            }
            guard srv.start() else { exit(2) }
            rigctld = srv
        }

        // 2. 启动 CoreAudio 音频引擎
        if !cfg.noAudio {
            let devs = listAudioDevices()
            let rxDev = resolveDevice(devs: devs, wantedName: cfg.rxDeviceName, needOut: true)
            let txDev = resolveDevice(devs: devs, wantedName: cfg.txDeviceName, needOut: false)
            if rxDev == nil && txDev == nil {
                print("\n[AUDIO WARN] 未检测到虚拟声卡 'BlackHole 2ch'！")
                print("  接入 WSJT-X 请先在终端安装 BlackHole 2ch（仅需一次）：")
                print("    brew install blackhole-2ch && sudo killall -9 coreaudiod")
                print("  若暂时只想用 Mac 扬声器监听收听电台，可加参数：")
                print("    --rx-device \"MacBook Air Speakers\"")
                print("  当前将以仅 CAT 模式继续运行...\n")
            } else {
                _ = audio.start(rxDev: rxDev, txDev: txDev, monitor: cfg.monitor, rxScale: cfg.rxScale, fixedRxRateHz: cfg.fixedRxRateHz)
            }
        }

        // 3. 启动 CoreBluetooth 扫描连接（独立高优先级队列，避免终端打印阻塞音频收包）
        central = CBCentralManager(delegate: self, queue: bleQueue)

        // 4. TX 实时发包节拍器（每 5ms 检查 txRing，仅在 PTT 激活时发包）
        let t = DispatchSource.makeTimerSource(queue: bleQueue)
        t.schedule(deadline: .now() + 0.05, repeating: .milliseconds(5), leeway: .milliseconds(1))
        t.setEventHandler { [weak self] in
            self?.pumpTxAudio()
        }
        txTimer = t
        t.resume()

        // 5. 每 2s 打印紧凑实时状态仪表盘
        let st = DispatchSource.makeTimerSource(queue: bleQueue)
        st.schedule(deadline: .now() + 2.0, repeating: .seconds(2))
        st.setEventHandler { [weak self] in
            self?.printDashboard()
        }
        statsTimer = st
        st.resume()
    }

    func shutdown() {
        bleQueue.sync {
            shuttingDown = true
            print("\n[BRIDGE] Shutting down safely (forcing PTT OFF)...")
            setHardwarePtt(false)
            txTimer?.cancel()
            pttKeepaliveTimer?.cancel()
            statsTimer?.cancel()
            failAllCatTransactions()
            rigctld?.stop()
            rigctld = nil
            audio.stop()
            catPort.stop()
            if let p = peripheral {
                central.cancelPeripheralConnection(p)
            }
        }
    }

    private func resolveDevice(devs: [AudioDevInfo], wantedName: String?, needOut: Bool) -> AudioDevInfo? {
        if let wanted = wantedName {
            return devs.first {
                $0.name.localizedCaseInsensitiveContains(wanted) &&
                (needOut ? $0.outChannels > 0 : $0.inChannels > 0)
            }
        }
        // 默认优先自动匹配 BlackHole 2ch
        return devs.first {
            $0.name.localizedCaseInsensitiveContains("BlackHole") &&
            (needOut ? $0.outChannels > 0 : $0.inChannels > 0)
        }
    }

    // ========================================================================
    // CoreBluetooth 扫描、连接与自动重连
    // ========================================================================
    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        switch central.state {
        case .poweredOn:
            startScan()
        case .unauthorized:
            print("[BLE ERR] macOS 蓝牙权限未授权（系统设置 -> 隐私与安全性 -> 蓝牙）")
            exit(3)
        case .poweredOff:
            print("[BLE ERR] macOS 蓝牙未开启")
        default:
            break
        }
    }

    private func startScan() {
        bleReady = false
        print("[BLE] Scanning for ft817pp (\(kServiceUuid.uuidString))...")
        central.scanForPeripherals(withServices: [kServiceUuid], options: nil)
    }

    func centralManager(_ central: CBCentralManager, didDiscover p: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        let explicitSvcs = advertisementData[CBAdvertisementDataServiceUUIDsKey] as? [CBUUID] ?? []
        let localName = (advertisementData[CBAdvertisementDataLocalNameKey] as? String) ?? p.name ?? ""
        guard explicitSvcs.contains(kServiceUuid) || localName == "ft817pp" else { return }

        print("[BLE] Discovered '\(localName.isEmpty ? "ft817pp" : localName)' RSSI=\(RSSI) dBm, connecting...")
        central.stopScan()
        peripheral = p
        p.delegate = self
        central.connect(p, options: nil)
    }

    func centralManager(_ central: CBCentralManager, didConnect p: CBPeripheral) {
        print("[BLE] Connected, discovering ft817pp GATT service...")
        p.discoverServices([kServiceUuid])
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect p: CBPeripheral, error: Error?) {
        print("[BLE WARN] Connect failed: \(error?.localizedDescription ?? "unknown"), retrying in 1s...")
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) { [weak self] in self?.startScan() }
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral p: CBPeripheral, error: Error?) {
        bleReady = false
        pttActive = false
        audio.txCaptureEnabled = false
        audio.rxOutputMuted = true
        audio.txRing.clear()
        audio.rxRing.clear()
        audio.rxResampler?.reset()
        pttKeepaliveTimer?.cancel()
        pttKeepaliveTimer = nil
        failAllCatTransactions()
        chAudioRx = nil; chAudioTx = nil; chCatTx = nil; chCatRx = nil; chCtrlStat = nil
        if shuttingDown { return }
        print("[BLE WARN] Disconnected (\(error?.localizedDescription ?? "none")) — stopping TX & reconnecting...")
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.8) { [weak self] in self?.startScan() }
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        guard let svc = peripheral.services?.first(where: { $0.uuid == kServiceUuid }) else {
            print("[BLE ERR] Service not found, reconnecting...")
            central.cancelPeripheralConnection(peripheral)
            return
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
        guard let ctrl = chCtrlStat, let catRx = chCatRx, let audioRx = chAudioRx else { return }
        peripheral.setNotifyValue(true, for: ctrl)
        peripheral.setNotifyValue(true, for: catRx)
        peripheral.setNotifyValue(true, for: audioRx)
        peripheral.readValue(for: ctrl)

        // 配置编码与增益（FT8/WSPR 默认 PCM16 无损）
        sendCtrl([0x03, cfg.rxGain, cfg.txGainPct, cfg.codec])
        if let tot = cfg.pttTotSec {
            let clamped = max(5, min(180, tot))
            sendCtrl([0x06, UInt8(clamped & 0xFF), UInt8((clamped >> 8) & 0xFF)])
        }
        bleReady = true
        audio.rxOutputMuted = false
        if cfg.alwaysTx || cfg.voxTest {
            audio.txCaptureEnabled = true
        }
        lastRxSeq = nil
        rxPkts = 0; rxGaps = 0; txPkts = 0; txBackpressure = 0

        DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) { [weak self] in
            guard let self = self, let p = self.peripheral else { return }
            let wnr = p.maximumWriteValueLength(for: .withoutResponse)
            let totStr = self.cfg.pttTotSec.map { "\($0)s" } ?? "NVS"
            print("[BLE READY] maxWriteNoRsp=\(wnr)B, codec=\(self.cfg.codec == 0 ? "PCM16(lossless)" : "ADPCM"), hwPttOnCat=\(self.cfg.hwPttOnCat), pttTot=\(totStr)")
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
            catRxCount += data.count
            if cfg.verboseCat {
                let hex = data.map { String(format: "%02X", $0) }.joined(separator: " ")
                print("[CAT <- FT817] \(hex)")
            }
            if activeCatTxn != nil {
                feedActiveCatTransaction(data)
            } else {
                catPort.writeToHost(data)
            }
            return
        }

        if characteristic.uuid == kCharAudioRxUuid {
            guard data.count >= 4 else { return }
            let seq = UInt16(data[0]) | (UInt16(data[1]) << 8)
            let codec = data[2]
            if let prev = lastRxSeq, !pttActive {
                if seq != (prev &+ 1) { rxGaps += 1 }
            }
            lastRxSeq = seq
            rxPkts += 1

            let pcm: [Int16]
            if codec == 0x01 {
                pcm = adpcmDecodeBlock(data.subdata(in: 4..<data.count))
            } else {
                let n = (data.count - 4) / 2
                var arr = [Int16](repeating: 0, count: n)
                data.withUnsafeBytes { raw in
                    let base = raw.baseAddress!.advanced(by: 4)
                    for i in 0..<n {
                        let lo = UInt16(base.load(fromByteOffset: i * 2, as: UInt8.self))
                        let hi = UInt16(base.load(fromByteOffset: i * 2 + 1, as: UInt8.self))
                        arr[i] = Int16(bitPattern: lo | (hi << 8))
                    }
                }
                pcm = arr
            }
            audio.rxRing.pushPcm16(pcm)
            audio.rxResampler?.noteIncomingSamples(pcm.count)
            if cfg.monitor {
                audio.monRing.pushPcm16(pcm)
                audio.monResampler?.noteIncomingSamples(pcm.count)
            }
        }
    }

    // ========================================================================
    // CAT 虚拟串口命令处理与硬件 PTT 安全控制
    // ========================================================================
    private func handleCatFrameFromHost(_ frame: [UInt8]) {
        guard frame.count == 5 else { return }
        if cfg.verboseCat {
            let hex = frame.map { String(format: "%02X", $0) }.joined(separator: " ")
            print("[CAT -> FT817] \(hex)")
        }

        let opcode = frame[4]
        if cfg.hwPttOnCat && (opcode == 0x08 || opcode == 0x88) {
            let enable = (opcode == 0x08)
            setHardwarePtt(enable)
            // 立即返回 FT-817 标准 1 字节 ACK (0x00) 给 WSJT-X
            catPort.writeToHost(Data([0x00]))
            return
        }

        guard bleReady, let p = peripheral, let catTx = chCatTx else { return }
        catTxCount += frame.count
        let writeType: CBCharacteristicWriteType = catTx.properties.contains(.writeWithoutResponse) ? .withoutResponse : .withResponse
        p.writeValue(Data(frame), for: catTx, type: writeType)
    }

    // ========================================================================
    // 内置 rigctld CAT 事务调度与协议命令处理（仅在 bleQueue 上运行）
    // 支持原子多步序列（如切 VFO -> 读写 -> 切回 VFO），避免多客户端命令交错
    // ========================================================================
    private func enqueueCatTransaction(frame: [UInt8], expectedLen: Int, timeoutMs: Int = 400,
                                       completion: @escaping ([UInt8]?) -> Void) {
        enqueueCatSequence(steps: [CatStep(frame, expectedLen: expectedLen, timeoutMs: timeoutMs)]) { results in
            completion(results?.first)
        }
    }

    private func enqueueCatSequence(steps: [CatStep], completion: @escaping ([[UInt8]]?) -> Void) {
        guard !steps.isEmpty, bleReady, peripheral != nil, chCatTx != nil else {
            completion(nil)
            return
        }
        catTxnQueue.append(CatTransaction(steps: steps, completion: completion))
        pumpCatTransactions()
    }

    private func pumpCatTransactions() {
        guard activeCatTxn == nil, !catTxnQueue.isEmpty else { return }
        let txn = catTxnQueue.removeFirst()
        guard bleReady, peripheral != nil, chCatTx != nil else {
            txn.completion(nil)
            pumpCatTransactions()
            return
        }
        activeCatTxn = txn
        startCurrentCatStep()
    }

    private func startCurrentCatStep() {
        guard let txn = activeCatTxn else { return }
        guard txn.stepIndex < txn.steps.count else {
            finishActiveCatTransaction(results: txn.responses)
            return
        }
        guard bleReady, let p = peripheral, let catTx = chCatTx else {
            finishActiveCatTransaction(results: nil)
            return
        }

        let step = txn.steps[txn.stepIndex]
        activeCatBuf.removeAll(keepingCapacity: true)

        if cfg.verboseCat {
            let hex = step.frame.map { String(format: "%02X", $0) }.joined(separator: " ")
            print("[CAT -> FT817] \(hex) (rigctld step \(txn.stepIndex + 1)/\(txn.steps.count) exp=\(step.expectedLen))")
        }
        catTxCount += step.frame.count
        let writeType: CBCharacteristicWriteType = catTx.properties.contains(.writeWithoutResponse) ? .withoutResponse : .withResponse
        p.writeValue(Data(step.frame), for: catTx, type: writeType)

        let timer = DispatchSource.makeTimerSource(queue: bleQueue)
        let waitMs = (step.expectedLen == 0) ? 45 : step.timeoutMs
        timer.schedule(deadline: .now() + .milliseconds(waitMs))
        timer.setEventHandler { [weak self] in
            guard let self = self, let cur = self.activeCatTxn else { return }
            self.activeCatTimer?.cancel()
            self.activeCatTimer = nil
            let curStep = cur.steps[cur.stepIndex]
            if curStep.expectedLen == 0 {
                cur.responses.append([])
                cur.stepIndex += 1
                self.startCurrentCatStep()
            } else {
                // 读步骤超时：如果是 3 步 VFO 切换序列的第 2 步失败，仍尝试发最后一步切回 VFO
                if cur.stepIndex == 1 && cur.steps.count == 3 && cur.steps[2].frame[4] == 0x81,
                   self.bleReady, let p = self.peripheral, let catTx = self.chCatTx {
                    let wt: CBCharacteristicWriteType = catTx.properties.contains(.writeWithoutResponse) ? .withoutResponse : .withResponse
                    p.writeValue(Data(cur.steps[2].frame), for: catTx, type: wt)
                }
                self.finishActiveCatTransaction(results: nil)
            }
        }
        activeCatTimer = timer
        timer.resume()
    }

    private func finishActiveCatTransaction(results: [[UInt8]]?) {
        activeCatTimer?.cancel()
        activeCatTimer = nil
        guard let cur = activeCatTxn else { return }
        activeCatTxn = nil
        activeCatBuf.removeAll(keepingCapacity: true)
        cur.completion(results)
        pumpCatTransactions()
    }

    private func feedActiveCatTransaction(_ data: Data) {
        guard let cur = activeCatTxn, cur.stepIndex < cur.steps.count else { return }
        let step = cur.steps[cur.stepIndex]
        if step.expectedLen == 0 {
            // 写指令静默期内忽略电台可能返回的 0x00 ACK，避免干扰 PTY
            return
        }
        activeCatBuf.append(contentsOf: data)
        if activeCatBuf.count >= step.expectedLen {
            let out = Array(activeCatBuf.prefix(step.expectedLen))
            activeCatTimer?.cancel()
            activeCatTimer = nil
            activeCatBuf.removeAll(keepingCapacity: true)
            cur.responses.append(out)
            cur.stepIndex += 1
            startCurrentCatStep()
        }
    }

    private func failAllCatTransactions() {
        activeCatTimer?.cancel()
        activeCatTimer = nil
        if let cur = activeCatTxn {
            activeCatTxn = nil
            activeCatBuf.removeAll(keepingCapacity: true)
            cur.completion(nil)
        }
        let pending = catTxnQueue
        catTxnQueue.removeAll()
        for txn in pending {
            txn.completion(nil)
        }
    }

    private func formatRigReply(cmdName: String, extended: Bool, lines: [(String, String)], rprt: Int = 0) -> String {
        if extended {
            var out = "\(cmdName):\n"
            for (k, v) in lines {
                out += "\(k): \(v)\n"
            }
            out += "RPRT \(rprt)\n"
            return out
        }
        if rprt != 0 {
            return "RPRT \(rprt)\n"
        }
        if lines.isEmpty {
            return "RPRT 0\n"
        }
        return lines.map { $0.1 }.joined(separator: "\n") + "\n"
    }

    private func rigDumpStateText() -> String {
        return """
        0
        1020
        2
        100000.000000 56000000.000000 0x1ff -1 -1 0x3 0x0
        76000000.000000 108000000.000000 0x40 -1 -1 0x3 0x0
        108000000.000000 154000000.000000 0x1ff -1 -1 0x3 0x0
        420000000.000000 470000000.000000 0x1ff -1 -1 0x3 0x0
        0 0 0 0 0 0 0
        1800000.000000 54000000.000000 0x1ff 500 5000 0x3 0x0
        144000000.000000 148000000.000000 0x1ff 500 5000 0x3 0x0
        430000000.000000 450000000.000000 0x1ff 500 5000 0x3 0x0
        0 0 0 0 0 0 0
        0x1ff 10
        0 0
        0x1ff 2400
        0 0
        0
        0
        0
        0
        0
        0
        0x0
        0x0
        0x0
        0x0
        0x0
        0x0
        """
    }

    private func handleRigctldCommand(_ rawLine: String, reply: @escaping (String, Bool) -> Void) {
        var line = rawLine
        var extended = false
        if line.hasPrefix("+") {
            extended = true
            line.removeFirst()
        }
        let parts = line.split(whereSeparator: { $0 == " " || $0 == "\t" }).map(String.init)
        guard let cmd = parts.first else {
            reply("RPRT -1\n", false)
            return
        }

        switch cmd {
        case "q", "Q", "\\quit":
            reply("", true)

        case "\\chk_vfo":
            if extended {
                reply("chk_vfo:\nCHKVFO 0\nRPRT 0\n", false)
            } else {
                reply("0\n", false)
            }

        case "\\dump_state", "1":
            let body = rigDumpStateText()
            if extended {
                reply("dump_state:\n\(body)\nRPRT 0\n", false)
            } else {
                reply("\(body)\n", false)
            }

        case "\\get_powerstat":
            reply(formatRigReply(cmdName: "get_powerstat", extended: extended,
                                 lines: [("Power Status", "1")]), false)

        case "\\get_info":
            reply(formatRigReply(cmdName: "get_info", extended: extended,
                                 lines: [("Info", "ft817pp BLE rigctld")]), false)

        case "f", "\\get_freq":
            guard bleReady else {
                reply(formatRigReply(cmdName: "get_freq", extended: extended, lines: [], rprt: -6), false)
                return
            }
            enqueueCatTransaction(frame: [0x00, 0x00, 0x00, 0x00, 0x03], expectedLen: 5) { [weak self] resp in
                guard let self = self else { return }
                guard let resp = resp, let hz = Ft817CatCodec.decodeFreqBcd(resp) else {
                    reply(self.formatRigReply(cmdName: "get_freq", extended: extended, lines: [], rprt: -5), false)
                    return
                }
                reply(self.formatRigReply(cmdName: "get_freq", extended: extended,
                                          lines: [("Frequency", "\(hz)")]), false)
            }

        case "F", "\\set_freq":
            guard parts.count >= 2, let hz = Double(parts[1]),
                  let frame = Ft817CatCodec.encodeFreqBcd(hz) else {
                reply(formatRigReply(cmdName: "set_freq", extended: extended, lines: [], rprt: -1), false)
                return
            }
            guard bleReady else {
                reply(formatRigReply(cmdName: "set_freq", extended: extended, lines: [], rprt: -6), false)
                return
            }
            enqueueCatTransaction(frame: frame, expectedLen: 0) { [weak self] resp in
                guard let self = self else { return }
                let code = (resp != nil) ? 0 : -6
                reply(self.formatRigReply(cmdName: "set_freq", extended: extended, lines: [], rprt: code), false)
            }

        case "m", "\\get_mode":
            guard bleReady else {
                reply(formatRigReply(cmdName: "get_mode", extended: extended, lines: [], rprt: -6), false)
                return
            }
            enqueueCatTransaction(frame: [0x00, 0x00, 0x00, 0x00, 0x03], expectedLen: 5) { [weak self] resp in
                guard let self = self else { return }
                guard let resp = resp, resp.count == 5 else {
                    reply(self.formatRigReply(cmdName: "get_mode", extended: extended, lines: [], rprt: -5), false)
                    return
                }
                let (modeStr, pb) = Ft817CatCodec.modeToHamlib(resp[4])
                reply(self.formatRigReply(cmdName: "get_mode", extended: extended,
                                          lines: [("Mode", modeStr), ("Passband", "\(pb)")]), false)
            }

        case "M", "\\set_mode":
            guard parts.count >= 2, let modeByte = Ft817CatCodec.hamlibToMode(parts[1]) else {
                reply(formatRigReply(cmdName: "set_mode", extended: extended, lines: [], rprt: -1), false)
                return
            }
            guard bleReady else {
                reply(formatRigReply(cmdName: "set_mode", extended: extended, lines: [], rprt: -6), false)
                return
            }
            enqueueCatTransaction(frame: [modeByte, 0x00, 0x00, 0x00, 0x07], expectedLen: 0) { [weak self] resp in
                guard let self = self else { return }
                let code = (resp != nil) ? 0 : -6
                reply(self.formatRigReply(cmdName: "set_mode", extended: extended, lines: [], rprt: code), false)
            }

        case "t", "\\get_ptt":
            if pttActive {
                reply(formatRigReply(cmdName: "get_ptt", extended: extended, lines: [("PTT", "1")]), false)
                return
            }
            guard bleReady else {
                reply(formatRigReply(cmdName: "get_ptt", extended: extended, lines: [], rprt: -6), false)
                return
            }
            enqueueCatTransaction(frame: [0x00, 0x00, 0x00, 0x00, 0xF7], expectedLen: 1) { [weak self] resp in
                guard let self = self else { return }
                guard let b = resp?.first else {
                    reply(self.formatRigReply(cmdName: "get_ptt", extended: extended, lines: [], rprt: -5), false)
                    return
                }
                // FT-817 0xF7 bit7=0 表示发射中（含面板手咪发射）
                let txOn = ((b & 0x80) == 0) ? "1" : "0"
                reply(self.formatRigReply(cmdName: "get_ptt", extended: extended, lines: [("PTT", txOn)]), false)
            }

        case "T", "\\set_ptt":
            guard parts.count >= 2, let val = Int(parts[1]) else {
                reply(formatRigReply(cmdName: "set_ptt", extended: extended, lines: [], rprt: -1), false)
                return
            }
            guard bleReady else {
                reply(formatRigReply(cmdName: "set_ptt", extended: extended, lines: [], rprt: -6), false)
                return
            }
            let enable = (val != 0)
            if cfg.hwPttOnCat {
                setHardwarePtt(enable)
                reply(formatRigReply(cmdName: "set_ptt", extended: extended, lines: [], rprt: 0), false)
            } else {
                let cmdByte: UInt8 = enable ? 0x08 : 0x88
                enqueueCatTransaction(frame: [0x00, 0x00, 0x00, 0x00, cmdByte], expectedLen: 0) { [weak self] resp in
                    guard let self = self else { return }
                    let code = (resp != nil) ? 0 : -6
                    reply(self.formatRigReply(cmdName: "set_ptt", extended: extended, lines: [], rprt: code), false)
                }
            }

        case "v", "\\get_vfo":
            reply(formatRigReply(cmdName: "get_vfo", extended: extended, lines: [("VFO", currentVfo)]), false)

        case "V", "\\set_vfo":
            guard parts.count >= 2 else {
                reply(formatRigReply(cmdName: "set_vfo", extended: extended, lines: [], rprt: -1), false)
                return
            }
            let req = parts[1].uppercased()
            let target: String
            switch req {
            case "VFOA", "MAIN":    target = "VFOA"
            case "VFOB", "SUB":     target = "VFOB"
            case "CURRVFO", "VFO":  target = currentVfo
            default:
                reply(formatRigReply(cmdName: "set_vfo", extended: extended, lines: [], rprt: -1), false)
                return
            }
            if target == currentVfo {
                reply(formatRigReply(cmdName: "set_vfo", extended: extended, lines: [], rprt: 0), false)
                return
            }
            guard bleReady else {
                reply(formatRigReply(cmdName: "set_vfo", extended: extended, lines: [], rprt: -6), false)
                return
            }
            enqueueCatTransaction(frame: [0x00, 0x00, 0x00, 0x00, 0x81], expectedLen: 0) { [weak self] resp in
                guard let self = self else { return }
                if resp != nil {
                    self.currentVfo = target
                    reply(self.formatRigReply(cmdName: "set_vfo", extended: extended, lines: [], rprt: 0), false)
                } else {
                    reply(self.formatRigReply(cmdName: "set_vfo", extended: extended, lines: [], rprt: -6), false)
                }
            }

        case "G", "\\vfo_op":
            guard parts.count >= 2 else {
                reply(formatRigReply(cmdName: "vfo_op", extended: extended, lines: [], rprt: -1), false)
                return
            }
            let op = parts[1].uppercased()
            guard op == "TOGGLE" else {
                reply(formatRigReply(cmdName: "vfo_op", extended: extended, lines: [], rprt: -4), false)
                return
            }
            guard bleReady else {
                reply(formatRigReply(cmdName: "vfo_op", extended: extended, lines: [], rprt: -6), false)
                return
            }
            enqueueCatTransaction(frame: [0x00, 0x00, 0x00, 0x00, 0x81], expectedLen: 0) { [weak self] resp in
                guard let self = self else { return }
                if resp != nil {
                    self.currentVfo = (self.currentVfo == "VFOA") ? "VFOB" : "VFOA"
                    reply(self.formatRigReply(cmdName: "vfo_op", extended: extended, lines: [], rprt: 0), false)
                } else {
                    reply(self.formatRigReply(cmdName: "vfo_op", extended: extended, lines: [], rprt: -6), false)
                }
            }

        case "s", "\\get_split_vfo":
            guard bleReady else {
                reply(formatRigReply(cmdName: "get_split_vfo", extended: extended, lines: [], rprt: -6), false)
                return
            }
            enqueueCatTransaction(frame: [0x00, 0x00, 0x00, 0x00, 0xF7], expectedLen: 1) { [weak self] resp in
                guard let self = self else { return }
                guard let b = resp?.first else {
                    reply(self.formatRigReply(cmdName: "get_split_vfo", extended: extended, lines: [], rprt: -5), false)
                    return
                }
                let splitOn = ((b & 0x20) == 0) ? "1" : "0"
                let txVfo = (self.currentVfo == "VFOA") ? "VFOB" : "VFOA"
                reply(self.formatRigReply(cmdName: "get_split_vfo", extended: extended,
                                          lines: [("Split", splitOn), ("TX VFO", txVfo)]), false)
            }

        case "S", "\\set_split_vfo":
            guard parts.count >= 2, let en = Int(parts[1]) else {
                reply(formatRigReply(cmdName: "set_split_vfo", extended: extended, lines: [], rprt: -1), false)
                return
            }
            guard bleReady else {
                reply(formatRigReply(cmdName: "set_split_vfo", extended: extended, lines: [], rprt: -6), false)
                return
            }
            let cmdByte: UInt8 = (en != 0) ? 0x02 : 0x82
            enqueueCatTransaction(frame: [0x00, 0x00, 0x00, 0x00, cmdByte], expectedLen: 0) { [weak self] resp in
                guard let self = self else { return }
                let code = (resp != nil) ? 0 : -6
                reply(self.formatRigReply(cmdName: "set_split_vfo", extended: extended, lines: [], rprt: code), false)
            }

        case "i", "\\get_split_freq":
            if let cached = lastSplitFreqHz {
                reply(formatRigReply(cmdName: "get_split_freq", extended: extended,
                                     lines: [("TX Frequency", "\(cached)")]), false)
                return
            }
            guard bleReady else {
                reply(formatRigReply(cmdName: "get_split_freq", extended: extended, lines: [], rprt: -6), false)
                return
            }
            // 原子序列：切到另一 VFO -> 读频 -> 切回主 VFO
            enqueueCatSequence(steps: [
                CatStep([0x00, 0x00, 0x00, 0x00, 0x81], expectedLen: 0),
                CatStep([0x00, 0x00, 0x00, 0x00, 0x03], expectedLen: 5),
                CatStep([0x00, 0x00, 0x00, 0x00, 0x81], expectedLen: 0),
            ]) { [weak self] results in
                guard let self = self else { return }
                guard let res = results, res.count == 3,
                      let hz = Ft817CatCodec.decodeFreqBcd(res[1]) else {
                    reply(self.formatRigReply(cmdName: "get_split_freq", extended: extended, lines: [], rprt: -5), false)
                    return
                }
                self.lastSplitFreqHz = hz
                self.lastSplitMode = Ft817CatCodec.modeToHamlib(res[1][4])
                reply(self.formatRigReply(cmdName: "get_split_freq", extended: extended,
                                          lines: [("TX Frequency", "\(hz)")]), false)
            }

        case "I", "\\set_split_freq":
            guard parts.count >= 2, let hz = Double(parts[1]),
                  let frame = Ft817CatCodec.encodeFreqBcd(hz) else {
                reply(formatRigReply(cmdName: "set_split_freq", extended: extended, lines: [], rprt: -1), false)
                return
            }
            guard bleReady else {
                reply(formatRigReply(cmdName: "set_split_freq", extended: extended, lines: [], rprt: -6), false)
                return
            }
            // 原子序列：切到另一 VFO -> 写上行频率 -> 切回主 VFO
            enqueueCatSequence(steps: [
                CatStep([0x00, 0x00, 0x00, 0x00, 0x81], expectedLen: 0),
                CatStep(frame, expectedLen: 0),
                CatStep([0x00, 0x00, 0x00, 0x00, 0x81], expectedLen: 0),
            ]) { [weak self] results in
                guard let self = self else { return }
                if results != nil {
                    self.lastSplitFreqHz = UInt64((hz + 5.0) / 10.0) * 10
                    reply(self.formatRigReply(cmdName: "set_split_freq", extended: extended, lines: [], rprt: 0), false)
                } else {
                    reply(self.formatRigReply(cmdName: "set_split_freq", extended: extended, lines: [], rprt: -6), false)
                }
            }

        case "x", "\\get_split_mode":
            reply(formatRigReply(cmdName: "get_split_mode", extended: extended,
                                 lines: [("TX Mode", lastSplitMode.0), ("TX Passband", "\(lastSplitMode.1)")]), false)

        case "X", "\\set_split_mode":
            guard parts.count >= 2, let modeByte = Ft817CatCodec.hamlibToMode(parts[1]) else {
                reply(formatRigReply(cmdName: "set_split_mode", extended: extended, lines: [], rprt: -1), false)
                return
            }
            guard bleReady else {
                reply(formatRigReply(cmdName: "set_split_mode", extended: extended, lines: [], rprt: -6), false)
                return
            }
            enqueueCatSequence(steps: [
                CatStep([0x00, 0x00, 0x00, 0x00, 0x81], expectedLen: 0),
                CatStep([modeByte, 0x00, 0x00, 0x00, 0x07], expectedLen: 0),
                CatStep([0x00, 0x00, 0x00, 0x00, 0x81], expectedLen: 0),
            ]) { [weak self] results in
                guard let self = self else { return }
                if results != nil {
                    self.lastSplitMode = Ft817CatCodec.modeToHamlib(modeByte)
                    reply(self.formatRigReply(cmdName: "set_split_mode", extended: extended, lines: [], rprt: 0), false)
                } else {
                    reply(self.formatRigReply(cmdName: "set_split_mode", extended: extended, lines: [], rprt: -6), false)
                }
            }

        default:
            if cfg.verboseCat {
                print("[RIGCTLD WARN] Unsupported command: '\(rawLine)'")
            }
            reply(formatRigReply(cmdName: cmd, extended: extended, lines: [], rprt: -4), false)
        }
    }

    private func setHardwarePtt(_ enable: Bool) {
        if enable {
            if !pttActive {
                pttActive = true
                audio.rxOutputMuted = true
                audio.rxRing.clear()
                audio.txRing.clear()
                audio.txCaptureEnabled = true
                txAdpcmIdx = 0
                // 发送硬件 PTT ON（5000ms 软超时，每 2s 续期，受 ESP32 30s 硬 TOT 与断连急停双保护）
                sendCtrl([0x01, 0x01, 0x88, 0x13])
                startPttKeepalive()
                print("[PTT] ON (Hardware D4 PTT + Half-Duplex TX PCM16)")
            }
        } else {
            let wasOn = pttActive
            pttActive = false
            audio.txCaptureEnabled = false
            audio.txRing.clear()
            pttKeepaliveTimer?.cancel()
            pttKeepaliveTimer = nil
            sendCtrl([0x01, 0x00, 0x00, 0x00])
            audio.rxRing.clear()
            audio.rxResampler?.reset()
            audio.rxOutputMuted = false
            lastRxSeq = nil
            if wasOn {
                print("[PTT] OFF (TX silenced, RX resumed)")
            }
        }
    }

    private func startPttKeepalive() {
        pttKeepaliveTimer?.cancel()
        let t = DispatchSource.makeTimerSource(queue: bleQueue)
        t.schedule(deadline: .now() + 2.0, repeating: .seconds(2))
        t.setEventHandler { [weak self] in
            guard let self = self, self.pttActive, self.bleReady else { return }
            self.sendCtrl([0x05, 0x88, 0x13])  // CMD_PTT_KEEPALIVE 5000ms
        }
        pttKeepaliveTimer = t
        t.resume()
    }

    private func sendCtrl(_ bytes: [UInt8]) {
        guard let p = peripheral, let ctrl = chCtrlStat else { return }
        p.writeValue(Data(bytes), for: ctrl, type: .withResponse)
    }

    // ========================================================================
    // 实时 TX 音频发送（仅在 PTT ON 或 VOX 模式下发包）
    // ========================================================================
    private func pumpTxAudio() {
        guard bleReady, let p = peripheral, let ch = chAudioTx else { return }
        guard pttActive || cfg.voxTest || cfg.alwaysTx else { return }

        let maxWnr = p.maximumWriteValueLength(for: .withoutResponse)
        let frameSamples = (cfg.codec == 0x01) ? 160 : ((maxWnr >= 244) ? 120 : 80)

        // 每次 5ms 节拍最多发 2 包，遵守 CoreBluetooth 流控
        var sentThisTick = 0
        while sentThisTick < 2, audio.txRing.available() >= frameSamples {
            if !p.canSendWriteWithoutResponse {
                txBackpressure += 1
                break
            }
            guard let pcm = audio.txRing.popPcm16(count: frameSamples) else { break }
            var pkt = Data(capacity: 248)
            let seq = txSeq
            txSeq &+= 1
            pkt.append(UInt8(seq & 0xFF))
            pkt.append(UInt8((seq >> 8) & 0xFF))
            pkt.append(cfg.codec)
            pkt.append(cfg.voxTest ? 0x01 : 0x00)  // VOX 模式置 AUTO_PTT
            if cfg.codec == 0x01 {
                pkt.append(adpcmEncodeBlock(pcm, stepIndex: &txAdpcmIdx))
            } else {
                for s in pcm {
                    let u = UInt16(bitPattern: s)
                    pkt.append(UInt8(u & 0xFF))
                    pkt.append(UInt8((u >> 8) & 0xFF))
                }
            }
            p.writeValue(pkt, for: ch, type: .withoutResponse)
            txPkts += 1
            sentThisTick += 1
        }
    }

    private func printDashboard() {
        let rxPeak = audio.rxResampler?.readAndResetPeak() ?? 0.0
        let txPeak = audio.txDecimator?.readAndResetPeak() ?? 0.0
        let rxDb = (rxPeak > 1e-5) ? (20.0 * log10(Double(rxPeak))) : -99.0
        let txDb = (txPeak > 1e-5) ? (20.0 * log10(Double(txPeak))) : -99.0
        let rxRate = audio.rxResampler?.currentInRateHz ?? 8000.0
        let rxBufMs = Double(audio.rxRing.available()) / 8.0
        let macRxUnderruns = audio.rxResampler?.underruns ?? 0
        let deltaGaps = rxGaps - prevRxGaps
        prevRxGaps = rxGaps

        let rigSuffix = rigctld.map { " | RIG=:\($0.port)(\($0.clientCount))" } ?? ""
        if let st = lastStatus, bleReady {
            let itvl = Double(st.connIntervalUnits) * 1.25
            print(String(
                format: "[LIVE] BLE=%uM/MTU%u/%.0fms PTT=%@ | RX: %.1fHz buf=%.0fms pk=%+.0fdB gaps=%d(+%d,esp=%u,macU=%d) | TX: pk=%+.0fdB pkts=%d espBuf=%ums underrun=%u | CAT: tx=%dB rx=%dB%@",
                st.txPhy, st.mtu, itvl, pttActive ? "ON " : "OFF",
                rxRate, rxBufMs, rxDb, rxGaps, deltaGaps, st.rxDroppedFrames, macRxUnderruns,
                txDb, txPkts, st.txBufLevelMs, st.txUnderruns,
                catTxCount, catRxCount, rigSuffix
            ))
        } else {
            print("[LIVE] BLE=SCANNING/DISCONNECTED | PTY=\(cfg.ptyPath)\(rigSuffix) | CAT tx=\(catTxCount)B rx=\(catRxCount)B")
        }
    }
}

// ============================================================================
// 参数解析与入口
// ============================================================================
func printUsage() {
    print("""
    ft817pp_bridge — macOS BLE <-> WSJT-X (CoreAudio + Virtual CAT PTY) 桥接工具

    用法:
      ft817pp_bridge [选项]

    选项:
      --list-audio              列出所有 macOS CoreAudio 音频设备并退出
      --rx-device <名称>        指定 RX 音频输出设备（默认自动匹配 BlackHole 2ch）
      --tx-device <名称>        指定 TX 音频输入设备（默认自动匹配 BlackHole 2ch）
      --monitor                 同时从 Mac 系统默认扬声器监听接收音频
      --pty <路径>              虚拟 CAT 串口软链接路径（默认 /tmp/ft817pp_cat）
      --rigctld-port <端口>     启用内置 Hamlib rigctld TCP 服务（如 4532，直连 Gpredict）
      --codec <pcm16|adpcm>     音频编码（默认 pcm16 无损，适合 FT8 弱信号）
      --rx-gain <1..8>          ESP32 RX 数字增益（默认 1）
      --rx-scale <0.05..2.0>    macOS 侧 RX 音频缩放（默认 1.0，可调低匹配 WSJT-X 绿条）
      --fixed-rx-rate <Hz>      可选：强制固定 RX 重采样输入频率（如 8022.4）
      --tx-gain <0..100>        ESP32 TX 调制幅度百分比（默认 80）
      --ptt-tot <5..180>        配置 ESP32 硬件 PTT TOT 硬超时秒数并存 NVS（WSPR 建议 130）
      --cat-ptt-passthrough     不拦截 CAT 0x08/0x88，直接透传电台软件 PTT
      --always-tx               调试用：不拉 PTT，持续把 BlackHole 右声道音频经 BLE 发往 D1 输出
      --verbose-cat             打印每条 CAT 十六进制收发帧
      --no-audio                仅启动虚拟串口 CAT 桥接（不打开声卡）
      --help                    显示本帮助
    """)
}

var cfg = BridgeConfig()
let args = Array(CommandLine.arguments.dropFirst())
var i = 0
while i < args.count {
    switch args[i] {
    case "--help", "-h":
        printUsage()
        exit(0)
    case "--list-audio":
        print("=== macOS CoreAudio Devices ===")
        for d in listAudioDevices() {
            print(String(format: "  [ID %3u] %-34s  In=%dch  Out=%dch  SR=%.0fHz",
                         d.id, (d.name as NSString).utf8String!, d.inChannels, d.outChannels, d.sampleRate))
        }
        exit(0)
    case "--rx-device":
        i += 1; if i < args.count { cfg.rxDeviceName = args[i] }
    case "--tx-device":
        i += 1; if i < args.count { cfg.txDeviceName = args[i] }
    case "--pty":
        i += 1; if i < args.count { cfg.ptyPath = args[i] }
    case "--rigctld-port":
        i += 1
        if i < args.count, let v = UInt16(args[i]), v > 0 {
            cfg.rigctldPort = v
        } else {
            print("错误: --rigctld-port 需要有效端口号 (1..65535)")
            exit(1)
        }
    case "--codec":
        i += 1; if i < args.count { cfg.codec = (args[i].lowercased() == "adpcm") ? 0x01 : 0x00 }
    case "--rx-gain":
        i += 1; if i < args.count, let v = UInt8(args[i]) { cfg.rxGain = v }
    case "--rx-scale":
        i += 1; if i < args.count, let v = Float(args[i]) { cfg.rxScale = max(0.05, min(2.0, v)) }
    case "--fixed-rx-rate":
        i += 1; if i < args.count, let v = Double(args[i]) { cfg.fixedRxRateHz = v }
    case "--tx-gain":
        i += 1; if i < args.count, let v = UInt8(args[i]) { cfg.txGainPct = v }
    case "--ptt-tot":
        i += 1; if i < args.count, let v = UInt16(args[i]) { cfg.pttTotSec = max(5, min(180, v)) }
    case "--monitor":
        cfg.monitor = true
    case "--cat-ptt-passthrough":
        cfg.hwPttOnCat = false
    case "--verbose-cat":
        cfg.verboseCat = true
    case "--no-audio":
        cfg.noAudio = true
    case "--vox":
        cfg.voxTest = true
    case "--always-tx":
        cfg.alwaysTx = true
    default:
        print("未知参数: \(args[i])")
        printUsage()
        exit(1)
    }
    i += 1
}

let bridge = Ft817ppBridge(cfg: cfg)

// 注册 Ctrl+C / SIGTERM 优雅退出（确保关闭 PTT 并清理 /tmp/ft817pp_cat），忽略 SIGPIPE
signal(SIGPIPE, SIG_IGN)
signal(SIGINT, SIG_IGN)
signal(SIGTERM, SIG_IGN)
let sigInt = DispatchSource.makeSignalSource(signal: SIGINT, queue: .main)
sigInt.setEventHandler {
    bridge.shutdown()
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) { exit(0) }
}
sigInt.resume()

let sigTerm = DispatchSource.makeSignalSource(signal: SIGTERM, queue: .main)
sigTerm.setEventHandler {
    bridge.shutdown()
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) { exit(0) }
}
sigTerm.resume()

bridge.start()
RunLoop.main.run()
