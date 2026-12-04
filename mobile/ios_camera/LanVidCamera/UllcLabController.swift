@preconcurrency import AVFoundation
import CoreMedia
import CoreMotion
import CoreVideo
import Foundation
import LanVidCore
import simd
import SwiftUI
import UIKit

/// Lock-free / minimal-lock fast-path sink invoked on `CameraEngine.videoOutputQueue` during ULLC Lab 6s capture.
final class UllcLabFastSink: @unchecked Sendable {
    static let shared = UllcLabFastSink()

    private let lock = NSLock()
    private var active = false
    private var exposureNs: Int64 = 10_000_000
    private var iso: Float = 400.0
    private var lensPos: Float = 0.5
    private var focalMm: Float = 4.2
    private var onProgress: (@Sendable (Int32, Int32) -> Void)?
    private var onFull: (@Sendable () -> Void)?
    private var maxFrames: Int32 = 360
    private var previewSampleTick: UInt32 = 0

    func arm(
        maxFrames: Int32,
        exposureNs: Int64,
        iso: Float,
        lensPos: Float,
        focalMm: Float,
        onProgress: @escaping @Sendable (Int32, Int32) -> Void,
        onFull: @escaping @Sendable () -> Void
    ) {
        lock.lock()
        self.maxFrames = maxFrames
        self.exposureNs = exposureNs
        self.iso = iso
        self.lensPos = lensPos
        self.focalMm = focalMm
        self.onProgress = onProgress
        self.onFull = onFull
        self.active = true
        lock.unlock()
    }

    func updateLiveLensTelemetry(exposureNs: Int64, iso: Float, lensPos: Float) {
        if lock.try() {
            self.exposureNs = exposureNs
            self.iso = iso
            self.lensPos = lensPos
            lock.unlock()
        }
    }

    /// Lightweight ~4 Hz (every 15th preview frame) 32x18 grid luma + AE exposure invariant meter for iOS ULLC Lab UI.
    func samplePreviewPhotometry(pb: CVImageBuffer, device: AVCaptureDevice?) {
        previewSampleTick &+= 1
        guard (previewSampleTick % 15) == 0 else { return }
        guard !isActive else { return }
        guard CVPixelBufferGetPlaneCount(pb) >= 1 else { return }

        CVPixelBufferLockBaseAddress(pb, .readOnly)
        let w = CVPixelBufferGetWidthOfPlane(pb, 0)
        let h = CVPixelBufferGetHeightOfPlane(pb, 0)
        let stride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0)
        var sumY: UInt64 = 0
        var cntY: UInt64 = 0
        if w >= 64, h >= 36, let base = CVPixelBufferGetBaseAddressOfPlane(pb, 0)?.assumingMemoryBound(to: UInt8.self) {
            let stepX = max(1, w / 32)
            let stepY = max(1, h / 18)
            var yy = stepY / 2
            while yy < h {
                let row = base.advanced(by: yy * stride)
                var xx = stepX / 2
                while xx < w {
                    sumY &+= UInt64(row[xx])
                    cntY &+= 1
                    xx += stepX
                }
                yy += stepY
            }
        }
        CVPixelBufferUnlockBaseAddress(pb, .readOnly)
        guard cntY > 0 else { return }

        // Note: preview runs in 420v (video range 16..235), while ULLC capture runs in 420f (full range 0..255).
        // Convert 420v mean Y to equivalent 420f full-range luma if buffer is 420v so [95..125] target matches .y4m!
        let rawMean = Double(sumY) / Double(cntY)
        let pf = CVPixelBufferGetPixelFormatType(pb)
        let fullMean: Double
        if pf == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange {
            fullMean = min(255.0, max(0.0, (rawMean - 16.0) * (255.0 / 219.0)))
        } else {
            fullMean = rawMean
        }

        let curIso = device?.iso ?? 0.0
        let expSec = device.map { CMTimeGetSeconds($0.exposureDuration) } ?? 0.010
        let maxIso = device?.activeFormat.maxISO ?? 1536.0
        let minIso = device?.activeFormat.minISO ?? 25.0
        let iso10ms = (expSec > 0.00001) ? (curIso * Float(expSec / 0.010)) : curIso
        let expMs = expSec * 1000.0

        Task { @MainActor in
            let ctl = UllcLabController.shared
            ctl.liveMeanY = fullMean
            ctl.liveIsoAt10ms = iso10ms
            ctl.liveMaxIso = maxIso
            ctl.liveMinIso = minIso
            ctl.liveCurIso = curIso
            ctl.liveExpMs = expMs
        }
    }

    func disarm() {
        lock.lock()
        active = false
        onProgress = nil
        onFull = nil
        lock.unlock()
    }

    var isActive: Bool {
        lock.lock()
        let v = active
        lock.unlock()
        return v
    }

    func handleSampleBuffer(_ sampleBuffer: CMSampleBuffer, syncClock: CMClock?) {
        lock.lock()
        guard active else {
            lock.unlock()
            return
        }
        let expNs = exposureNs
        let isoVal = iso
        let lPos = lensPos
        let fMm = focalMm
        let maxF = maxFrames
        let progCb = onProgress
        let fullCb = onFull
        lock.unlock()

        var fx: Float = 0
        var fy: Float = 0
        var cx: Float = 0
        var cy: Float = 0
        if let rawData = CMGetAttachment(
            sampleBuffer,
            key: kCMSampleBufferAttachmentKey_CameraIntrinsicMatrix,
            attachmentModeOut: nil
        ) as? Data, rawData.count >= MemoryLayout<matrix_float3x3>.size {
            let m = rawData.withUnsafeBytes { $0.load(as: matrix_float3x3.self) }
            fx = m.columns.0.x
            fy = m.columns.1.y
            cx = m.columns.2.x
            cy = m.columns.2.y
        }

        let sbufPtr = Unmanaged.passUnretained(sampleBuffer).toOpaque()
        let clkPtr = syncClock.map { Unmanaged.passUnretained($0).toOpaque() }
        let cnt = lv_ullc_lab_apple_push_sample_buffer(
            sbufPtr, clkPtr, expNs, isoVal, lPos, fMm, fx, fy, cx, cy
        )

        if cnt > 0 {
            if cnt == 1 || cnt % 15 == 0 || cnt >= maxF {
                progCb?(cnt, maxF)
            }
            if cnt >= maxF {
                lock.lock()
                let wasActive = active
                active = false
                lock.unlock()
                if wasActive {
                    fullCb?()
                }
            }
        }
    }
}

@MainActor
final class UllcLabController: ObservableObject {
    static let shared = UllcLabController()

    @Published var selectedScene: String = "static_tripod"
    @Published var lockShutter10ms: Bool = true
    @Published var includeHevc: Bool = true
    @Published var isCapturing: Bool = false
    @Published var capturedFrames: Int = 0
    @Published var maxFrames: Int = 360
    @Published var isReplaying: Bool = false
    @Published var statusLine: String = "Готово · Files → LanVid Camera → ullc_lab"
    @Published var lastY4mURL: URL?

    // Live photometric & AE->10ms invariant readout (~4 Hz in preview)
    @Published var liveMeanY: Double = 0.0
    @Published var liveIsoAt10ms: Float = 0.0
    @Published var liveMaxIso: Float = 1536.0
    @Published var liveMinIso: Float = 25.0
    @Published var liveCurIso: Float = 0.0
    @Published var liveExpMs: Double = 0.0

    private let motionManager = CMMotionManager()
    private let motionQueue: OperationQueue = {
        let q = OperationQueue()
        q.name = "com.manul02.lanvid.ullclab.imu"
        q.maxConcurrentOperationCount = 1
        q.qualityOfService = .userInteractive
        return q
    }()
    private var pollTask: Task<Void, Never>?
    private var activeAeLocked: Bool = true
    private var activeOisEnabled: Bool = false
    private var activeFixedExpNs: Int64 = 10_000_000

    let scenes: [(id: String, titleUk: String, titleEn: String)] = [
        ("static_tripod", "1. Штатив", "1. Tripod"),
        ("pan_roll_imu", "2. Пан+Крен", "2. Pan+Roll"),
        ("person_track_10ms", "3. Рух 1/100", "3. Track 1/100"),
        ("low_light", "4. Low-Light", "4. Low-Light"),
        ("combo_a15", "5. Комбо 4+1+1с", "5. Combo 4+1+1s")
    ]

    var labDirectoryURL: URL {
        let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        let dir = docs.appendingPathComponent("ullc_lab", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    init() {
        refreshExistingY4m()
    }

    func selectScene(_ sceneId: String) {
        guard !isCapturing && !isReplaying else { return }
        selectedScene = sceneId
        lockShutter10ms = (sceneId != "low_light")
        refreshExistingY4m()
    }

    func refreshExistingY4m() {
        let candidate = labDirectoryURL.appendingPathComponent("\(selectedScene).y4m")
        lastY4mURL = FileManager.default.fileExists(atPath: candidate.path) ? candidate : nil
    }

    func startRawCapture(using engine: CameraEngine) {
        guard !isCapturing && !isReplaying else { return }
        let scene = selectedScene
        let lock10ms = lockShutter10ms
        let isoTarget: Float = (scene == "low_light") ? 1200.0 : 400.0
        let outDir = labDirectoryURL.path

        statusLine = "Перемикання камери у 1080p60 420f (EIS OFF)..."
        engine.prepareForUllcLabCapture(enable: true, lock10msShutter: lock10ms, isoOverride: isoTarget) { [weak self] ok, oisOn, w, h, fps, expNs, iso, lensPos, focalMm in
            Task { @MainActor [weak self] in
                guard let self else { return }
                guard ok else {
                    self.statusLine = "Помилка конфігурації 1080p60 420f"
                    return
                }
                let alloc = lv_ullc_lab_apple_start_capture(outDir, scene, Int32(w), Int32(h), Int32(fps), 360)
                guard alloc > 0 else {
                    self.statusLine = "Помилка відкриття кільця F_NOCACHE (\(alloc))"
                    engine.restoreFromUllcLabCapture()
                    return
                }

                self.activeAeLocked = lock10ms
                self.activeOisEnabled = oisOn
                self.activeFixedExpNs = lock10ms ? 10_000_000 : 0
                self.capturedFrames = 0
                self.maxFrames = Int(alloc)
                self.isCapturing = true
                self.statusLine = "Запис \(scene): 0 / \(alloc) кадрів..."

                // Start 100 Hz CoreMotion gyro in HostTimeClock domain
                if self.motionManager.isGyroAvailable {
                    self.motionManager.gyroUpdateInterval = 0.01 // 100 Hz max on iOS
                    self.motionManager.startGyroUpdates(to: self.motionQueue) { data, _ in
                        guard let g = data else { return }
                        let hostNs = Int64((g.timestamp * 1_000_000_000.0).rounded())
                        lv_ullc_lab_apple_push_gyro(hostNs, g.rotationRate.x, g.rotationRate.y, g.rotationRate.z)
                    }
                }

                UllcLabFastSink.shared.arm(
                    maxFrames: alloc,
                    exposureNs: expNs,
                    iso: iso,
                    lensPos: lensPos,
                    focalMm: focalMm,
                    onProgress: { cur, tot in
                        Task { @MainActor [weak self] in
                            self?.capturedFrames = Int(cur)
                            self?.maxFrames = Int(tot)
                            self?.statusLine = "Запис \(scene): \(cur) / \(tot) к."
                        }
                    },
                    onFull: {
                        Task { @MainActor [weak self] in
                            self?.stopRawCapture(using: engine)
                        }
                    }
                )
            }
        }
    }

    func stopRawCapture(using engine: CameraEngine) {
        guard isCapturing else { return }
        UllcLabFastSink.shared.disarm()
        if motionManager.isGyroActive {
            motionManager.stopGyroUpdates()
        }
        isCapturing = false
        statusLine = "Скидання кільця та експорт .y4m..."
        engine.restoreFromUllcLabCapture()

        let aeLock: Int32 = activeAeLocked ? 1 : 0
        let oisOn: Int32 = activeOisEnabled ? 1 : 0
        let expNs = activeFixedExpNs
        let devModel = Self.hardwareModelIdentifier()
        let osVer = "iOS \(UIDevice.current.systemVersion)"

        Task.detached(priority: .userInitiated) {
            let ptr = lv_ullc_lab_apple_finish_capture(devModel, osVer, aeLock, oisOn, expNs)
            let json = ptr.map { String(cString: $0) } ?? "{\"ok\":false}"
            lv_ullc_lab_free_string(ptr)

            await MainActor.run { [weak self] in
                guard let self else { return }
                self.refreshExistingY4m()
                if let data = json.data(using: .utf8),
                   let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                   (obj["ok"] as? Bool) == true {
                    let fCnt = obj["frames"] as? Int ?? 0
                    let drops = obj["ring_drops"] as? Int ?? 0
                    let meanY = obj["mean_y"] as? Double ?? 0.0
                    let imuHz = obj["imu_hz"] as? Double ?? 0.0
                    let fx = obj["fx"] as? Double ?? 0.0
                    let cx = obj["cx"] as? Double ?? 0.0
                    let cy = obj["cy"] as? Double ?? 0.0
                    let isoVal = obj["iso"] as? Double ?? 0.0
                    self.statusLine = String(
                        format: "Збережено %@.y4m (%dк, Ȳ=%.1f, ISO=%.0f, fx=%.0f cx=%.0f cy=%.0f, IMU %.1fHz, drops %d)",
                        self.selectedScene, fCnt, meanY, isoVal, fx, cx, cy, imuHz, drops
                    )
                } else {
                    self.statusLine = "Помилка експорту: \(json)"
                }
            }
        }
    }

    func runReplaySuite() {
        guard !isCapturing && !isReplaying, let y4m = lastY4mURL else { return }
        isReplaying = true
        let y4mPath = y4m.path
        let outDir = labDirectoryURL.path
        let prefix = selectedScene
        let incHevc: Int32 = includeHevc ? 1 : 0

        pollTask?.cancel()
        pollTask = Task { [weak self] in
            while !Task.isCancelled {
                let sPtr = lv_ullc_lab_get_status()
                let s = sPtr.map { String(cString: $0) } ?? "..."
                lv_ullc_lab_free_string(sPtr)
                await MainActor.run { self?.statusLine = s }
                try? await Task.sleep(nanoseconds: 250_000_000)
            }
        }

        Task.detached(priority: .userInitiated) { [weak self] in
            let ptr = lv_ullc_lab_run_replay_suite(y4mPath, outDir, prefix, "", "", incHevc)
            let json = ptr.map { String(cString: $0) } ?? "{\"ok\":false}"
            lv_ullc_lab_free_string(ptr)

            await MainActor.run { [weak self] in
                guard let self else { return }
                self.pollTask?.cancel()
                self.pollTask = nil
                self.isReplaying = false
                if json.contains("\"ok\": true") || json.contains("\"ok\":true") {
                    self.statusLine = "Готово: \(prefix)_replay_summary.json (у папці Files)"
                } else {
                    self.statusLine = "Помилка реплею: \(json)"
                }
            }
        }
    }

    private static func hardwareModelIdentifier() -> String {
        var sysinfo = utsname()
        uname(&sysinfo)
        return withUnsafePointer(to: &sysinfo.machine) {
            $0.withMemoryRebound(to: CChar.self, capacity: 1) { String(validatingUTF8: $0) ?? "iPhone" }
        }
    }
}
