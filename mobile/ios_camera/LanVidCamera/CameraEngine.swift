@preconcurrency import AVFoundation
import Foundation
import LanVidCore
import SwiftUI
import UIKit

/// Crash-proof, allocation-free full-duplex 48 kHz mono float32 Intercom audio controller.
/// - Runs ALL AVAudioSession & AVAudioEngine lifecycle work on a dedicated serial `audioQueue`.
/// - Uses `AVAudioSinkNode` connected directly to `inputNode` (instead of `installTap`, which
///   batches 100 ms / 4800-sample bursts on iOS!) -> smooth real-time 10 ms / 20 ms packet pacing,
///   ~80 ms lower latency, and zero receiver buffer burst overflows.
/// - Supports loudspeaker vs earpiece toggle while automatically preferring external headsets / BT / USB.
/// - Zero Swift Concurrency `Task` or `AVAudioPCMBuffer` allocations inside real-time audio callbacks.
final class IntercomAudioController {
    private let audioQueue = DispatchQueue(label: "com.manul02.lanvid.camera.intercom.audio", qos: .userInitiated)
    private let audioEngine = AVAudioEngine()
    private var sourceNode: AVAudioSourceNode?
    private var sinkNode: AVAudioSinkNode?
    private var isRunning = false
    private var shouldRun = false
    private var speakerOut = true
    private var routeDebounceWork: DispatchWorkItem?
    private var observers: [NSObjectProtocol] = []

    // Preallocated RT-safe staging buffers (zero heap allocation inside CoreAudio callbacks)
    private var micStage = [Float](repeating: 0, count: 480)
    private var micStageCount: Int = 0
    private var resampleFrac: Double = 0.0
    private var resamplePrev: Float = 0.0
    private var hasResamplePrev: Bool = false

    // Lock-guarded peak dBFS (zero MainActor wakeups from RT audio callbacks)
    private let levelLock = NSLock()
    private var _micPeakDbfs: Float = -60.0
    private var _ifbPeakDbfs: Float = -60.0

    var micPeakDbfs: Float {
        levelLock.lock()
        let v = _micPeakDbfs
        levelLock.unlock()
        return v
    }

    var ifbPeakDbfs: Float {
        levelLock.lock()
        let v = _ifbPeakDbfs
        levelLock.unlock()
        return v
    }

    var onMicFloat: ((UnsafePointer<Float>, Int) -> Void)?
    var onPullIfbFloat: ((UnsafeMutablePointer<Float>, Int) -> Bool)?

    init() {
        let nc = NotificationCenter.default
        observers.append(nc.addObserver(forName: AVAudioSession.interruptionNotification, object: nil, queue: nil) { [weak self] note in
            let raw = note.userInfo?[AVAudioSessionInterruptionTypeKey] as? UInt
            self?.audioQueue.async {
                self?.handleInterruptionOnQueue(rawType: raw)
            }
        })
        observers.append(nc.addObserver(forName: AVAudioSession.routeChangeNotification, object: nil, queue: nil) { [weak self] note in
            let rawReason = note.userInfo?[AVAudioSessionRouteChangeReasonKey] as? UInt
            self?.audioQueue.async {
                self?.handleRouteChangeOnQueue(rawReason: rawReason)
            }
        })
    }

    deinit {
        for obs in observers { NotificationCenter.default.removeObserver(obs) }
        routeDebounceWork?.cancel()
        stopSyncOnDeinit()
    }

    func setSpeakerOutput(_ useSpeaker: Bool) {
        audioQueue.async { [weak self] in
            guard let self else { return }
            self.speakerOut = useSpeaker
            if self.isRunning {
                self.applyAudioRouteOnQueue()
            }
        }
    }

    func start() {
        audioQueue.async { [weak self] in
            guard let self else { return }
            self.shouldRun = true
            self.startOnQueue()
        }
    }

    func ensureStarted() {
        audioQueue.async { [weak self] in
            guard let self else { return }
            self.shouldRun = true
            if !self.isRunning {
                self.startOnQueue()
            }
        }
    }

    func stop() {
        audioQueue.async { [weak self] in
            guard let self else { return }
            self.shouldRun = false
            self.routeDebounceWork?.cancel()
            self.routeDebounceWork = nil
            self.cleanupOnQueue(deactivateSession: true)
        }
    }

    private func stopSyncOnDeinit() {
        shouldRun = false
        if isRunning {
            audioEngine.stop()
            isRunning = false
        }
        if let sink = sinkNode {
            audioEngine.disconnectNodeInput(sink)
            audioEngine.detach(sink)
            sinkNode = nil
        }
        if let node = sourceNode {
            audioEngine.disconnectNodeOutput(node)
            audioEngine.detach(node)
            sourceNode = nil
        }
    }

    private func applyAudioRouteOnQueue() {
        let session = AVAudioSession.sharedInstance()
        let outputs = session.currentRoute.outputs.map(\.portType)
        let hasExternalHeadset = outputs.contains {
            $0 == .headphones || $0 == .bluetoothHFP || $0 == .bluetoothA2DP || $0 == .bluetoothLE || $0 == .usbAudio
        }
        if hasExternalHeadset {
            try? session.overrideOutputAudioPort(.none)
        } else {
            try? session.overrideOutputAudioPort(speakerOut ? .speaker : .none)
        }
    }

    private func emitStagedMicFrame() {
        micStage.withUnsafeBufferPointer { bp in
            guard let base = bp.baseAddress else { return }
            var peak: Float = 0.00001
            for i in 0..<480 {
                let a = abs(base[i])
                if a > peak { peak = a }
            }
            if self.levelLock.try() {
                self._micPeakDbfs = max(-60.0, 20.0 * log10f(peak))
                self.levelLock.unlock()
            }
            self.onMicFloat?(base, 480)
        }
        micStageCount = 0
    }

    @inline(__always)
    private func push48kSample(_ s: Float) {
        micStage[micStageCount] = s
        micStageCount += 1
        if micStageCount == 480 {
            emitStagedMicFrame()
        }
    }

    @inline(__always)
    private func pushInputSample(_ sample: Float, exact48k: Bool, step: Double) {
        if exact48k {
            push48kSample(sample)
        } else if !hasResamplePrev {
            resamplePrev = sample
            hasResamplePrev = true
            resampleFrac = 0.0
        } else {
            let prev = resamplePrev
            let diff = sample - prev
            while resampleFrac < 1.0 {
                push48kSample(prev + Float(resampleFrac) * diff)
                resampleFrac += step
            }
            resampleFrac -= 1.0
            resamplePrev = sample
        }
    }

    private func handleSinkBuffer(
        frameCount: AVAudioFrameCount,
        ablPtr: UnsafePointer<AudioBufferList>,
        hwRate: Double,
        hwCh: Int,
        isInterleaved: Bool,
        commonFmt: AVAudioCommonFormat
    ) -> OSStatus {
        guard frameCount > 0 else { return noErr }
        let nFrames = Int(frameCount)
        let exact48k = abs(hwRate - 48_000.0) <= 1.0
        let step = hwRate / 48_000.0
        let abl = UnsafeMutableAudioBufferListPointer(UnsafeMutablePointer(mutating: ablPtr))
        guard let firstBuf = abl.first, let rawData = firstBuf.mData else { return noErr }

        if commonFmt == .pcmFormatFloat32 {
            if exact48k && hwCh == 1 {
                let src = rawData.assumingMemoryBound(to: Float.self)
                var idx = 0
                while idx < nFrames {
                    let dstOffset = self.micStageCount
                    let take = min(480 - dstOffset, nFrames - idx)
                    self.micStage.withUnsafeMutableBufferPointer { dst in
                        guard let base = dst.baseAddress else { return }
                        memcpy(base.advanced(by: dstOffset),
                               src.advanced(by: idx),
                               take * MemoryLayout<Float>.size)
                    }
                    self.micStageCount += take
                    idx += take
                    if self.micStageCount == 480 {
                        self.emitStagedMicFrame()
                    }
                }
            } else {
                let src0 = rawData.assumingMemoryBound(to: Float.self)
                let src1: UnsafeMutablePointer<Float>? =
                    (!isInterleaved && abl.count > 1)
                    ? abl[1].mData?.assumingMemoryBound(to: Float.self)
                    : nil
                for i in 0..<nFrames {
                    let sample: Float
                    if isInterleaved {
                        var sum: Float = 0.0
                        let baseIdx = i * hwCh
                        for c in 0..<hwCh { sum += src0[baseIdx + c] }
                        sample = sum / Float(hwCh)
                    } else if let s1 = src1 {
                        sample = 0.5 * (src0[i] + s1[i])
                    } else {
                        sample = src0[i]
                    }
                    pushInputSample(sample, exact48k: exact48k, step: step)
                }
            }
        } else if commonFmt == .pcmFormatInt16 {
            let src0 = rawData.assumingMemoryBound(to: Int16.self)
            let scale: Float = 1.0 / 32768.0
            for i in 0..<nFrames {
                let sample = Float(src0[isInterleaved ? i * hwCh : i]) * scale
                pushInputSample(sample, exact48k: exact48k, step: step)
            }
        }
        return noErr
    }

    private func startOnQueue() {
        guard !isRunning else { return }
        cleanupOnQueue()

        let session = AVAudioSession.sharedInstance()
        let micGranted: Bool = {
            if #available(iOS 17.0, *) {
                return AVAudioApplication.shared.recordPermission == .granted ||
                       AVCaptureDevice.authorizationStatus(for: .audio) == .authorized
            } else {
                return session.recordPermission == .granted ||
                       AVCaptureDevice.authorizationStatus(for: .audio) == .authorized
            }
        }()

        // Progressive fallback chain so Intercom NEVER dies silently if .voiceChat or mic hardware conflicts:
        // 1) Full-duplex .playAndRecord + .voiceChat (hardware AEC)
        // 2) Full-duplex .playAndRecord + .default
        // 3) Playback-only .playback (Director IFB still heard even if mic unavailable)
        #if compiler(>=6.2)
        let bluetoothOpt: AVAudioSession.CategoryOptions = .allowBluetoothHFP
        #else
        let bluetoothOpt: AVAudioSession.CategoryOptions = .allowBluetooth
        #endif
        var duplexOpts: AVAudioSession.CategoryOptions = [bluetoothOpt, .allowBluetoothA2DP, .mixWithOthers]
        if speakerOut { duplexOpts.insert(.defaultToSpeaker) }
        var fallbackOpts: AVAudioSession.CategoryOptions = [.mixWithOthers]
        if speakerOut { fallbackOpts.insert(.defaultToSpeaker) }

        let attempts: [(AVAudioSession.Category, AVAudioSession.Mode, AVAudioSession.CategoryOptions, Bool)] = micGranted
            ? [
                (.playAndRecord, .voiceChat, duplexOpts, true),
                (.playAndRecord, .default, fallbackOpts, true),
                (.playback, .default, [.mixWithOthers], false)
            ]
            : [
                (.playback, .default, [.mixWithOthers], false)
            ]

        for (category, mode, options, wantRecord) in attempts {
            if startAttemptOnQueue(session: session, category: category, mode: mode, options: options, canRecord: wantRecord) {
                return
            }
            cleanupOnQueue()
        }
    }

    private func startAttemptOnQueue(
        session: AVAudioSession,
        category: AVAudioSession.Category,
        mode: AVAudioSession.Mode,
        options: AVAudioSession.CategoryOptions,
        canRecord: Bool
    ) -> Bool {
        do {
            try session.setCategory(category, mode: mode, options: options)
            try? session.setPreferredSampleRate(48_000)
            // 20 ms hardware I/O slice aligns 1:1 with 20 ms Opus FEC packets -> smooth pacing
            try? session.setPreferredIOBufferDuration(0.020)
            try session.setActive(true, options: [])

            if canRecord {
                applyAudioRouteOnQueue()
            }

            guard let targetFmt = AVAudioFormat(
                commonFormat: .pcmFormatFloat32,
                sampleRate: 48_000,
                channels: 1,
                interleaved: false
            ) else { return false }

            // 1. Attach IFB playback source node at 48 kHz mono Float32 (zero RT allocations)
            let node = AVAudioSourceNode(format: targetFmt) { [weak self] _, _, frameCount, audioBufferList -> OSStatus in
                let abl = UnsafeMutableAudioBufferListPointer(audioBufferList)
                let count = Int(frameCount)
                guard let dst = abl.first?.mData?.assumingMemoryBound(to: Float.self), count > 0 else {
                    return noErr
                }
                let gotAudio = self?.onPullIfbFloat?(dst, count) ?? false
                if !gotAudio {
                    memset(dst, 0, count * MemoryLayout<Float>.size)
                    if let self, self.levelLock.try() {
                        self._ifbPeakDbfs = -60.0
                        self.levelLock.unlock()
                    }
                    return noErr
                }
                var peak: Float = 0.00001
                for i in 0..<count {
                    let a = abs(dst[i])
                    if a > peak { peak = a }
                }
                if let self, self.levelLock.try() {
                    self._ifbPeakDbfs = max(-60.0, 20.0 * log10f(peak))
                    self.levelLock.unlock()
                }
                return noErr
            }
            audioEngine.attach(node)
            audioEngine.connect(node, to: audioEngine.mainMixerNode, format: targetFmt)
            audioEngine.mainMixerNode.outputVolume = 1.0
            sourceNode = node

            // 2. Attach direct CoreAudio AVAudioSinkNode for mic capture (eliminates installTap 100 ms bursts!)
            if canRecord {
                micStageCount = 0
                resampleFrac = 0.0
                resamplePrev = 0.0
                hasResamplePrev = false

                let input = audioEngine.inputNode
                let hwFmt = input.outputFormat(forBus: 0)
                if hwFmt.sampleRate > 0 && hwFmt.channelCount > 0 {
                    let hwRate = hwFmt.sampleRate
                    let hwCh = Int(hwFmt.channelCount)
                    let isInterleaved = hwFmt.isInterleaved
                    let commonFmt = hwFmt.commonFormat

                    let sink = AVAudioSinkNode { [weak self] _, frameCount, ablPtr -> OSStatus in
                        guard let self else { return noErr }
                        return self.handleSinkBuffer(
                            frameCount: frameCount,
                            ablPtr: ablPtr,
                            hwRate: hwRate,
                            hwCh: hwCh,
                            isInterleaved: isInterleaved,
                            commonFmt: commonFmt
                        )
                    }
                    audioEngine.attach(sink)
                    audioEngine.connect(input, to: sink, format: hwFmt)
                    sinkNode = sink
                }
            }

            audioEngine.prepare()
            try audioEngine.start()
            isRunning = true
            return true
        } catch {
            return false
        }
    }

    private func cleanupOnQueue(deactivateSession: Bool = false) {
        if isRunning {
            audioEngine.stop()
            isRunning = false
        }
        if let sink = sinkNode {
            audioEngine.disconnectNodeInput(sink)
            audioEngine.detach(sink)
            sinkNode = nil
        }
        if let node = sourceNode {
            audioEngine.disconnectNodeOutput(node)
            audioEngine.detach(node)
            sourceNode = nil
        }
        audioEngine.reset()
        micStageCount = 0
        hasResamplePrev = false
        levelLock.lock()
        _micPeakDbfs = -60.0
        _ifbPeakDbfs = -60.0
        levelLock.unlock()
        if deactivateSession {
            try? AVAudioSession.sharedInstance().setActive(false, options: .notifyOthersOnDeactivation)
        }
    }

    private func handleRouteChangeOnQueue(rawReason: UInt?) {
        guard shouldRun, let rawReason, let reason = AVAudioSession.RouteChangeReason(rawValue: rawReason) else { return }
        // ONLY restart on genuine external hardware route changes; ignore .categoryChange / .override loops!
        guard reason == .newDeviceAvailable || reason == .oldDeviceUnavailable else { return }
        routeDebounceWork?.cancel()
        let work = DispatchWorkItem { [weak self] in
            guard let self, self.shouldRun else { return }
            self.cleanupOnQueue()
            self.startOnQueue()
        }
        routeDebounceWork = work
        audioQueue.asyncAfter(deadline: .now() + 0.30, execute: work)
    }

    private func handleInterruptionOnQueue(rawType: UInt?) {
        guard let rawType, let type = AVAudioSession.InterruptionType(rawValue: rawType) else { return }
        if type == .began {
            cleanupOnQueue()
        } else if type == .ended && shouldRun {
            startOnQueue()
        }
    }
}

/// Complete Pro Cine Camera, Hardware VideoToolbox / LanVidCore Sender, Multi-Level Stabilization,
/// Intuitive Touch Controls (Zoom, Exposure, Focus, AE/AF Lock), Tally + Duplex Intercom,
/// AVCaptureMultiCamSession Dual-Cam (PIP / 50-50 Split), iPhone Duo Sync, and Demo Cine Studio engine.
@MainActor
final class CameraEngine: NSObject, ObservableObject {
    // MARK: - Studio Appearance
    @Published var themeMode: StudioThemeMode {
        didSet { UserDefaults.standard.set(themeMode.rawValue, forKey: "cam_theme_mode") }
    }
    @Published var cleanHUD: Bool = false

    // MARK: - Connection & Lifecycle
    @Published var destIp: String {
        didSet {
            UserDefaults.standard.set(destIp, forKey: "cam_dest_ip")
            if oldValue != destIp { destLastSeenAt = nil }
            if !isAutoUpdatingDestIp && oldValue != destIp {
                userManuallyPickedIp = true
            }
        }
    }
    @Published var videoPort: Int {
        didSet { UserDefaults.standard.set(videoPort, forKey: "cam_video_port") }
    }
    @Published var tallyPort: Int {
        didSet { UserDefaults.standard.set(tallyPort, forKey: "cam_tally_port") }
    }
    /// Additional simultaneous video receivers (zero-re-encode UDP fan-out, up to 7 extra = 8 total).
    @Published var extraVideoDestinations: [VideoDestination] {
        didSet {
            if let data = try? JSONEncoder().encode(extraVideoDestinations) {
                UserDefaults.standard.set(data, forKey: "cam_extra_video_dsts")
            }
            syncExtraVideoDestinationsToSender()
        }
    }
    /// Independent Intercom Receiver (e.g. standalone LanVid Intercom :5024) separated from Video/Tally Studio!
    @Published var useSeparateIntercom: Bool {
        didSet { UserDefaults.standard.set(useSeparateIntercom, forKey: "cam_split_intercom") }
    }
    @Published var intercomIp: String {
        didSet { UserDefaults.standard.set(intercomIp, forKey: "cam_intercom_ip") }
    }
    @Published var intercomPort: Int {
        didSet { UserDefaults.standard.set(intercomPort, forKey: "cam_intercom_port") }
    }
    @Published var cameraLabel: String {
        didSet { UserDefaults.standard.set(cameraLabel, forKey: "cam_label") }
    }

    var effectiveIntercomIp: String {
        let ic = intercomIp.trimmingCharacters(in: .whitespacesAndNewlines)
        if useSeparateIntercom && !ic.isEmpty { return ic }
        return destIp.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    var effectiveIntercomPort: Int {
        let ic = intercomIp.trimmingCharacters(in: .whitespacesAndNewlines)
        if useSeparateIntercom && !ic.isEmpty { return intercomPort }
        return tallyPort
    }

    var isIntercomSplitFromTally: Bool {
        let ic = intercomIp.trimmingCharacters(in: .whitespacesAndNewlines)
        guard useSeparateIntercom && !ic.isEmpty else { return false }
        let vidIp = destIp.trimmingCharacters(in: .whitespacesAndNewlines)
        return ic != vidIp || intercomPort != tallyPort
    }

    var activeVideoReceiverCount: Int {
        let cleanPrimary = destIp.trimmingCharacters(in: .whitespacesAndNewlines)
        let extraCount = extraVideoDestinations.filter {
            !($0.host == cleanPrimary && Int($0.port) == videoPort)
        }.count
        return 1 + extraCount
    }
    @Published var assignedCamNumber: Int {
        didSet { UserDefaults.standard.set(assignedCamNumber, forKey: "cam_assigned_number") }
    }
    @Published var assignedCamTag: String {
        didSet { UserDefaults.standard.set(assignedCamTag, forKey: "cam_assigned_tag") }
    }
    @Published var configSynced = false
    @Published var syncedDelayMs: Int {
        didSet {
            let clamped = max(5, min(500, syncedDelayMs))
            if syncedDelayMs != clamped {
                syncedDelayMs = clamped
                return
            }
            guard oldValue != syncedDelayMs else { return }
            UserDefaults.standard.set(syncedDelayMs, forKey: "cam_playout_delay_ms")
            if !isApplyingRemoteSync {
                scheduleDebouncedConfigSync()
            }
        }
    }
    @Published var syncedFixedDelay: Bool {
        didSet {
            guard oldValue != syncedFixedDelay else { return }
            UserDefaults.standard.set(syncedFixedDelay, forKey: "cam_playout_fixed")
            if !isApplyingRemoteSync {
                sendLocalConfigSyncToStudio()
            }
        }
    }
    @Published var isStreaming = false
    @Published var isPreviewActive = false
    @Published var isDemoMode = false
    @Published var statusText = ""

    var displayBadgeTag: String {
        if !assignedCamTag.isEmpty { return assignedCamTag }
        if assignedCamNumber > 0 { return "CAM \(assignedCamNumber)" }
        return cameraLabel.isEmpty ? "CAM A" : cameraLabel
    }

    // MARK: - Tally & Duplex Intercom (independent of video streaming!)
    @Published var isIntercomActive = false
    @Published var intercomDeskConfirmed = false
    @Published var tallyState: ProTallyState = .standby
    private struct TallySourceReg {
        var state: ProTallyState = .standby
        var lastRxMonoNs: UInt64 = 0
    }
    private var tallySrcUllc = TallySourceReg()
    private var tallySrcStudio5022 = TallySourceReg()
    private var tallySrcIntercom5024 = TallySourceReg()
    private let tallyStaleTimeoutNs: UInt64 = 3_000_000_000

    private func resolveArbitratedTally(nowNs: UInt64 = DispatchTime.now().uptimeNanoseconds) -> ProTallyState {
        func isFresh(_ r: TallySourceReg) -> Bool {
            r.lastRxMonoNs != 0 && nowNs >= r.lastRxMonoNs && (nowNs - r.lastRxMonoNs) <= tallyStaleTimeoutNs
        }
        let fUllc = isFresh(tallySrcUllc)
        let fStudio = isFresh(tallySrcStudio5022)
        let fIntercom = isFresh(tallySrcIntercom5024)
        let uV = fUllc ? tallySrcUllc.state.rawValue : 0
        let sV = fStudio ? tallySrcStudio5022.state.rawValue : 0
        let iV = fIntercom ? tallySrcIntercom5024.state.rawValue : 0
        let resolvedRaw: Int
        if fStudio || fUllc {
            // Studio video (:5022 / ULLC) takes supremacy over :5024 Intercom (capped at PVW).
            resolvedRaw = max(max(sV, uV), min(iV, ProTallyState.preview.rawValue))
        } else if fIntercom {
            resolvedRaw = iV
        } else {
            resolvedRaw = ProTallyState.standby.rawValue
        }
        return ProTallyState(rawValue: resolvedRaw) ?? .standby
    }
    @Published var studioMatchRole: Int = 0
    private var lastAppliedColorCtrlSeq: UInt32 = 0
    @Published var remoteRec = false
    @Published var directorSpeaking = false
    @Published var duckingGain: Float = 1.0
    @Published var pttActive = false { didSet { syncIntercomState() } }
    @Published var latchActive = false {
        didSet {
            pttActive = latchActive
            syncIntercomState()
        }
    }
    @Published var ifbEnabled = true { didSet { syncIntercomState() } }
    @Published var ifbVolume: Float = 0.85 { didSet { syncIntercomState() } }
    @Published var micGain: Float = 1.0 {
        didSet {
            UserDefaults.standard.set(micGain, forKey: "cam_ic_mic_gain")
            applyIntercomVoiceConfig()
        }
    }
    @Published var chimeActive = false

    // Intercom V2: Isolated Groups (synced from Director Desk)
    @Published var assignedGroupId: UInt8 = 0
    @Published var allowGroupSwitch: Bool = true
    @Published var groupPartylineEnabled: Bool = true
    @Published var intercomGroups: [IsolatedIntercomGroup] = []
    @Published var intercomStats = IntercomVoiceStats()

    var activeIntercomGroup: IsolatedIntercomGroup? {
        intercomGroups.first(where: { $0.id == assignedGroupId })
    }

    // Intercom V2: Real-Time Voice DSP, Spectral NR & Low-Bandwidth Speech Profile
    @Published var intercomNrEnabled: Bool {
        didSet {
            UserDefaults.standard.set(intercomNrEnabled, forKey: "cam_ic_nr_enabled")
            applyIntercomVoiceConfig()
        }
    }
    @Published var intercomNrIntensity: Double {
        didSet {
            UserDefaults.standard.set(intercomNrIntensity, forKey: "cam_ic_nr_intensity")
            applyIntercomVoiceConfig()
        }
    }
    @Published var intercomSpeechClarity: Bool {
        didSet {
            UserDefaults.standard.set(intercomSpeechClarity, forKey: "cam_ic_speech_clarity")
            applyIntercomVoiceConfig()
        }
    }
    @Published var intercomBitrateKbps: Int {
        didSet {
            UserDefaults.standard.set(intercomBitrateKbps, forKey: "cam_ic_bitrate_kbps")
            applyIntercomVoiceConfig()
        }
    }
    @Published var intercomFrameMs: Int {
        didSet {
            UserDefaults.standard.set(intercomFrameMs, forKey: "cam_ic_frame_ms")
            applyIntercomVoiceConfig()
        }
    }
    @Published var intercomInbandFec: Bool {
        didSet {
            UserDefaults.standard.set(intercomInbandFec, forKey: "cam_ic_inband_fec")
            applyIntercomVoiceConfig()
        }
    }
    @Published var intercomDtx: Bool {
        didSet {
            UserDefaults.standard.set(intercomDtx, forKey: "cam_ic_dtx")
            applyIntercomVoiceConfig()
        }
    }
    @Published var intercomWifiRedundancy: Bool {
        didSet {
            UserDefaults.standard.set(intercomWifiRedundancy, forKey: "cam_ic_wifi_red")
            applyIntercomVoiceConfig()
        }
    }
    @Published var intercomSpeakerOut: Bool {
        didSet {
            UserDefaults.standard.set(intercomSpeakerOut, forKey: "cam_ic_speaker_out")
            intercomAudio.setSpeakerOutput(intercomSpeakerOut)
        }
    }

    // MARK: - Manual Pro Cine Camera Controls & Touch Gestures
    @Published var lens: CineLens = .wide
    @Published var zoomFactor: CGFloat = 1.0
    @Published var minDisplayZoom: CGFloat = 0.5
    @Published var maxDisplayZoom: CGFloat = 10.0
    @Published var shutterAngle: Int = 180
    @Published var isoValue: Float = 400
    @Published var autoExposure = true
    @Published var exposureBias: Float = 0.0
    @Published var wbKelvin: Float = 5600
    @Published var wbTint: Float = 0
    @Published var autoWhiteBalance = true
    @Published var focusPosition: Float = 0.48
    @Published var focusPointA: Float = 0.25
    @Published var focusPointB: Float = 0.78
    @Published var autoFocus = true
    @Published var aeAfLocked = false
    @Published var focusPeaking = false
    @Published var zebra = false
    @Published var showGuides = true
    @Published var showHistogram = true
    @Published var touchHUD = TouchReticleState()

    // MARK: - Multi-Level Image Stabilization
    @Published var stabilizationLevel: StabilizationLevel {
        didSet { UserDefaults.standard.set(stabilizationLevel.rawValue, forKey: "cam_stabilization_level_v4") }
    }
    @Published var activeHardwareStabilization: StabilizationLevel = .off
    @Published var supportedStabilizationLevels: [StabilizationLevel] = StabilizationLevel.allCases

    // MARK: - Secondary Camera Exposure (Dual-Cam PIP / Split)
    @Published var secondaryAutoExposure = true
    @Published var secondaryExposureBias: Float = 0.0

    // MARK: - Encoder & Stream Profile
    @Published var resolution: CineResolution = .fhd1080 {
        didSet {
            guard oldValue != resolution else { return }
            if !isApplyingRemoteSync {
                sendLocalConfigSyncToStudio()
                if isStreaming && !isDemoMode {
                    applyLiveEncoderChange(updateCapture: true, forceKeyframe: true)
                } else if isPreviewActive && !isDemoMode && duoMode != .duoCompanion {
                    configureAndStartCapture()
                }
            }
        }
    }
    @Published var fps: Int = 60 {
        didSet {
            guard oldValue != fps else { return }
            ullcTxLock.lock()
            if !isApplyingRemoteSync {
                ullcLocalFps = UInt32(max(15, min(60, fps)))
            }
            ullcTxLock.unlock()
            if !isApplyingRemoteSync {
                UserDefaults.standard.set(fps, forKey: "cam_fps")
                sendLocalConfigSyncToStudio()
                if isStreaming && !isDemoMode {
                    applyLiveEncoderChange(updateCapture: true, updateFps: true, forceKeyframe: true)
                } else if isPreviewActive && !isDemoMode && duoMode != .duoCompanion {
                    configureAndStartCapture()
                }
            }
        }
    }
    @Published var imageProfile: ImageProfileMode = .lowLightClean {
        didSet {
            guard oldValue != imageProfile else { return }
            imageProfileRaw = UInt8(imageProfile.rawValue)
            if imageProfile == .hardwareHevc && codec != .hevc {
                codec = .hevc
            }
            if let cam = primaryDevice {
                let curFps = fps
                sessionQueue.async {
                    Self.applyFormatAndFrameRate(to: cam, format: nil, targetFps: curFps, hwZoom: nil,
                                                 allowLowLight30Shutter: false)
                }
            }
        }
    }
    @Published var pipelineProfile: PipelineProfileMode = PipelineProfileMode(
        rawValue: UserDefaults.standard.integer(forKey: "cam_pipeline_profile_v1")
    ) ?? .stageUll {
        didSet {
            guard oldValue != pipelineProfile else { return }
            UserDefaults.standard.set(pipelineProfile.rawValue, forKey: "cam_pipeline_profile_v1")
            let prof = UInt8(pipelineProfile.rawValue)
            senderLock.lock()
            if let s = senderHandle {
                lv_sender_set_pipeline_profile(s, prof)
            }
            senderLock.unlock()
        }
    }
    @Published var gimbalMode: Bool = UserDefaults.standard.bool(forKey: "cam_gimbal_mode_v1") {
        didSet {
            guard oldValue != gimbalMode else { return }
            UserDefaults.standard.set(gimbalMode, forKey: "cam_gimbal_mode_v1")
            let effectiveLevel: StabilizationLevel = gimbalMode ? .off : stabilizationLevel
            applyStabilizationToActiveSessions(effectiveLevel)
        }
    }
    private nonisolated(unsafe) var imageProfileRaw: UInt8 = 0
    private nonisolated(unsafe) var lastCaptureTelemetryNs: UInt64 = 0

    @Published var codec: CineCodec = .hevc {
        didSet {
            guard oldValue != codec else { return }
            if codec == .ullc {
                if duoMode.isMultiCam {
                    duoMode = .singleHUD
                    showTouchToast(tr("ULLC працює в режимі однієї камери", "ULLC uses Single Camera mode"), icon: "bolt.fill")
                }
                if resolution == .uhd4k { resolution = .fhd1080 }
                if ![24, 25, 30, 50, 60].contains(fps) { fps = 60 }
                if !isStreaming && videoPort == 5006 {
                    videoPort = 51220
                }
            } else if oldValue == .ullc {
                if !isStreaming && videoPort == 51220 {
                    videoPort = 5006
                }
            }
            if !isApplyingRemoteSync {
                sendLocalConfigSyncToStudio()
                if isStreaming && !isDemoMode {
                    if oldValue == .ullc || codec == .ullc {
                        startLiveStreamingAuthorized()
                    } else {
                        // Instant zero-disconnect codec switch on the exact same UDP socket & port!
                        applyLiveEncoderChange(updateCapture: false, updateCodec: true, forceKeyframe: true)
                    }
                } else if isPreviewActive && !isDemoMode && duoMode != .duoCompanion {
                    configureAndStartCapture()
                }
            }
        }
    }
    @Published var ullcBitrateProfile: UllcBitrateProfile = .autoTally {
        didSet {
            guard oldValue != ullcBitrateProfile else { return }
            UserDefaults.standard.set(ullcBitrateProfile.rawValue, forKey: "cam_ullc_profile")
            let targetMbps = Double(ullcBitrateProfile.onAirKbps) / 1000.0
            if abs(bitrateMbps - targetMbps) >= 0.5 {
                bitrateMbps = targetMbps
            }
            ullcTxLock.lock()
            if let utx = ullcTxHandle, lv_ios_ullc_tx_is_running(utx) != 0 {
                let w = UInt32(resolution == .hd720 ? 1280 : 1920)
                let h = UInt32(resolution == .hd720 ? 720 : 1080)
                _ = lv_ios_ullc_tx_reconfigure_ex(
                    utx,
                    ullcBitrateProfile.onAirKbps,
                    ullcBitrateProfile.previewKbps,
                    ullcBitrateProfile == .autoTally ? 1 : 0,
                    w,
                    h,
                    UInt32(max(15, min(60, fps)))
                )
            }
            ullcTxLock.unlock()
        }
    }
    @Published var bitrateMbps: Double = 20.0 {
        didSet {
            guard abs(oldValue - bitrateMbps) >= 0.1 else { return }
            if isStreaming && !isDemoMode {
                let kbps = UInt32(max(2000, Int(bitrateMbps * 1000.0)))
                senderLock.lock()
                if let s = senderHandle {
                    lv_sender_set_bitrate(s, kbps)
                }
                senderLock.unlock()
            }
            if !isApplyingRemoteSync {
                scheduleDebouncedConfigSync()
            }
        }
    }
    @Published var adaptiveQuality: Bool = true {
        didSet {
            guard oldValue != adaptiveQuality else { return }
            if isStreaming && !isDemoMode {
                let on: Int32 = adaptiveQuality ? 1 : 0
                senderLock.lock()
                if let s = senderHandle {
                    lv_sender_set_adaptive_quality(s, on, 35, 95)
                }
                senderLock.unlock()
            }
        }
    }
    @Published var fecEnabled: Bool = true {
        didSet {
            guard oldValue != fecEnabled else { return }
            if isStreaming && !isDemoMode {
                let fec: Int32 = fecEnabled ? 6 : 0
                senderLock.lock()
                if let s = senderHandle {
                    lv_sender_set_fec_group(s, fec)
                }
                senderLock.unlock()
            }
        }
    }
    @Published var colorProfile = "Rec.709"
    private var isApplyingRemoteSync = false
    private var isAutoUpdatingDestIp = false
    // Persisted: a studio the user picked survives relaunches and is never silently replaced.
    private var userManuallyPickedIp = UserDefaults.standard.bool(forKey: "cam_dest_manual") {
        didSet { UserDefaults.standard.set(userManuallyPickedIp, forKey: "cam_dest_manual") }
    }
    // Last time the current destination was seen in discovery. A receiver that restarts or misses a
    // few mDNS/UDP announcements must not make the camera jump to another studio's OBS.
    private var destLastSeenAt: Date?
    private static let destSwitchGrace: TimeInterval = 8

    /// RFC 5737 documentation addresses (incl. the `198.51.100.24` first-launch default) are never real
    /// studio PCs: treat them as "no destination yet" so Bonjour discovery may replace them.
    nonisolated static func isDocumentationPlaceholderIp(_ ip: String) -> Bool {
        ip.hasPrefix("192.0.2.") || ip.hasPrefix("198.51.100.") || ip.hasPrefix("203.0.113.")
    }

    private func currentDestinationIsOnline(_ studios: [DiscoveredStudio], cleanIp: String) -> Bool {
        let online = studios.contains { $0.host == cleanIp && Int($0.videoPort) == videoPort }
        if online { destLastSeenAt = Date() }
        return online
    }

    /// True when the auto-selected destination has been absent long enough to pick another studio.
    private func currentDestinationIsGone(_ studios: [DiscoveredStudio], cleanIp: String) -> Bool {
        if currentDestinationIsOnline(studios, cleanIp: cleanIp) { return false }
        guard let seen = destLastSeenAt else {
            destLastSeenAt = Date()  // start the grace window from the first miss
            return false
        }
        return Date().timeIntervalSince(seen) >= Self.destSwitchGrace
    }
    private var localConfigSyncRev: UInt64 = 0
    private var lastRemoteConfigSyncRev: UInt64 = 0
    private var configSyncDebounceTask: Task<Void, Never>?
    private var initialRegisterTask: Task<Void, Never>?
    private var activeStreamIp: String = ""
    private var activeVideoPort: Int = 0
    private var activeTallyIp: String = ""
    private var activeTallyPort: Int = 0
    private var activeIntercomIp: String = ""
    private var activeIntercomPort: Int = 0
    private var senderGeneration: UInt64 = 0
    private let senderLifecycleQueue = DispatchQueue(label: "com.manul02.lanvid.camera.sender.lifecycle", qos: .userInitiated)

    // MARK: - iPhone Duo Mode
    @Published var duoMode: DuoMode = .singleHUD
    @Published var duoRole: DuoRole = .camA
    @Published var selectedDuoPeerHost: String?
    @Published var multiCamSupported: Bool = AVCaptureMultiCamSession.isMultiCamSupported

    // MARK: - Telemetry
    @Published var telemetry = CameraTelemetry()

    // MARK: - Discovery & Duo Sync
    let browser = DuoSyncBrowser()

    // MARK: - AVFoundation Sessions (strictly separated sessionQueue & videoOutputQueue!)
    nonisolated let singleSession = AVCaptureSession()
    nonisolated let multiCamSession: AVCaptureMultiCamSession? = AVCaptureMultiCamSession.isMultiCamSupported ? AVCaptureMultiCamSession() : nil
    private let sessionQueue = DispatchQueue(label: "com.manul02.lanvid.camera.session", qos: .userInitiated)
    private let videoOutputQueue = DispatchQueue(label: "com.manul02.lanvid.camera.videoout", qos: .userInteractive)

    // Device state owned on sessionQueue (never lockForConfiguration on Main Thread!)
    private nonisolated(unsafe) var primaryDevice: AVCaptureDevice?
    private nonisolated(unsafe) var secondaryDevice: AVCaptureDevice?
    private nonisolated(unsafe) var activePhysicalBaseZoom: CGFloat = 1.0
    private nonisolated(unsafe) var configuredLensKey: String = ""
    private nonisolated(unsafe) var configuredResolution: CineResolution?
    private nonisolated(unsafe) var configuredFps: Int = 0
    private nonisolated(unsafe) var configuredMultiCam = false
    private nonisolated(unsafe) var configuredUllcMode = false
    private var sessionObservers: [NSObjectProtocol] = []

    // Haptics & Reticle auto-hide tasks
    private let lightImpact = UIImpactFeedbackGenerator(style: .light)
    private let mediumImpact = UIImpactFeedbackGenerator(style: .medium)
    private let selectionFeedback = UISelectionFeedbackGenerator()
    private var reticleHideTask: Task<Void, Never>?
    private var toastHideTask: Task<Void, Never>?
    private var lastEvHapticZeroCross: Bool = true
    private var lastZoomDetent: Int = 10

    // MARK: - LanVidCore C ABI Handles (all cross-thread access guarded by locks)
    private let senderLock = NSLock()
    private nonisolated(unsafe) var senderHandle: OpaquePointer?

    // Gate M6 Live Apple Metal ULLC v12.2 Transmitter & Standby LVSP / Bonjour `_lanvid._tcp` Server
    private let ullcTxLock = NSLock()
    private nonisolated(unsafe) var ullcTxHandle: OpaquePointer?
    private nonisolated(unsafe) var ullcAudioSenderHandle: OpaquePointer?
    private nonisolated(unsafe) var ullcCamServerHandle: OpaquePointer?
    private nonisolated(unsafe) var ullcLocalFps: UInt32 = 60
    nonisolated let cameraUuid: String
    nonisolated let ullcStreamId: UInt16
    var ullcAuditSlotHash: Bool = false
    private var ullcEpochTickCounter: Int = 0

    // Real AVFoundation capture-to-delegate pipeline lag (exposes EIS lookahead buffer in real time!)
    private let captureLagLock = NSLock()
    private nonisolated(unsafe) var _smoothedCaptureLagMs: Double = 0.0

    private let tallyLock = NSLock()
    private nonisolated(unsafe) var tallyHandle: OpaquePointer?
    private nonisolated(unsafe) var intercomHandle: OpaquePointer?
    private nonisolated(unsafe) var isMicTalkOpen: Bool = false
    private nonisolated(unsafe) var isIfbListenOpen: Bool = true
    private let tallyPollQueue = DispatchQueue(label: "com.manul02.lanvid.camera.tally", qos: .userInitiated)
    private var tallyPollTimer: DispatchSourceTimer?
    private nonisolated(unsafe) var lastPolledSpeaking: Bool = false
    private nonisolated(unsafe) var lastPolledDuck: Float = 1.0

    private let intercomAudio = IntercomAudioController()
    private var tickTimer: Timer?
    private var streamStartWallTime: CFTimeInterval = CACurrentMediaTime()
    private var demoPhaseCounter: Int = 0
    private var prevIntercomTxBytes: UInt64 = 0
    private var prevIntercomRxBytes: UInt64 = 0
    private var prevIntercomRateTime: CFTimeInterval = CACurrentMediaTime()
    private let cameraId: UInt32

    override init() {
        let ud = UserDefaults.standard
        self.themeMode = StudioThemeMode(rawValue: ud.string(forKey: "cam_theme_mode") ?? "") ?? .dark
        self.destIp = ud.string(forKey: "cam_dest_ip") ?? "198.51.100.24"
        let vp = ud.integer(forKey: "cam_video_port")
        self.videoPort = vp > 0 ? vp : 5006
        if let savedUllcProf = UllcBitrateProfile(rawValue: ud.string(forKey: "cam_ullc_profile") ?? "") {
            self.ullcBitrateProfile = savedUllcProf
        }
        let savedFps = ud.integer(forKey: "cam_fps")
        if [24, 25, 30, 50, 60].contains(savedFps) {
            self.fps = savedFps
            self.ullcLocalFps = UInt32(savedFps)
        }
        let persistedUuid: String = {
            if let existing = ud.string(forKey: "cam_ullc_uuid"), !existing.isEmpty {
                return existing
            }
            let fresh = UUID().uuidString.lowercased()
            ud.set(fresh, forKey: "cam_ullc_uuid")
            return fresh
        }()
        self.cameraUuid = persistedUuid
        self.ullcStreamId = persistedUuid.withCString { lv_ullc_stream_id_from_uuid($0) }
        let tp = ud.integer(forKey: "cam_tally_port")
        self.tallyPort = tp > 0 ? tp : 5022
        if let rawExtra = ud.data(forKey: "cam_extra_video_dsts"),
           let decoded = try? JSONDecoder().decode([VideoDestination].self, from: rawExtra) {
            self.extraVideoDestinations = decoded
        } else {
            self.extraVideoDestinations = []
        }
        self.useSeparateIntercom = ud.bool(forKey: "cam_split_intercom")
        self.intercomIp = ud.string(forKey: "cam_intercom_ip") ?? ""
        let ipPort = ud.integer(forKey: "cam_intercom_port")
        self.intercomPort = ipPort > 0 ? ipPort : 5024
        self.cameraLabel = ud.string(forKey: "cam_label") ?? "CAM A"
        self.assignedCamNumber = ud.integer(forKey: "cam_assigned_number")
        self.assignedCamTag = ud.string(forKey: "cam_assigned_tag") ?? ""
        let savedDelay = ud.integer(forKey: "cam_playout_delay_ms")
        self.syncedDelayMs = (savedDelay >= 5 && savedDelay <= 500) ? savedDelay : 33
        self.syncedFixedDelay = ud.object(forKey: "cam_playout_fixed") != nil ? ud.bool(forKey: "cam_playout_fixed") : true
        // Default to live-safe low-latency EIS (.standard = ~20-30 ms previewOptimized/lowLatency + OIS)
        // using v4 key so previous ULLC sessions that overwrote v3 to "off" migrate cleanly!
        let savedStab = StabilizationLevel(rawValue: ud.string(forKey: "cam_stabilization_level_v4") ?? "") ?? .standard
        self.stabilizationLevel = savedStab
        self.activeHardwareStabilization = savedStab

        // Intercom V2 Voice DSP & Low-Bandwidth Speech Profile defaults (matching LanVid Intercom V2)
        self.intercomNrEnabled = ud.object(forKey: "cam_ic_nr_enabled") != nil ? ud.bool(forKey: "cam_ic_nr_enabled") : true
        let savedNrInt = ud.object(forKey: "cam_ic_nr_intensity") != nil ? ud.double(forKey: "cam_ic_nr_intensity") : 0.35
        self.intercomNrIntensity = max(0.0, min(1.0, savedNrInt))
        self.intercomSpeechClarity = ud.object(forKey: "cam_ic_speech_clarity") != nil ? ud.bool(forKey: "cam_ic_speech_clarity") : true
        let savedBr = ud.integer(forKey: "cam_ic_bitrate_kbps")
        self.intercomBitrateKbps = (savedBr == 12 || savedBr == 16 || savedBr == 24) ? savedBr : 16
        let savedFm = ud.integer(forKey: "cam_ic_frame_ms")
        self.intercomFrameMs = (savedFm == 10 || savedFm == 20) ? savedFm : 20
        self.intercomInbandFec = ud.object(forKey: "cam_ic_inband_fec") != nil ? ud.bool(forKey: "cam_ic_inband_fec") : true
        self.intercomDtx = ud.object(forKey: "cam_ic_dtx") != nil ? ud.bool(forKey: "cam_ic_dtx") : false
        self.intercomWifiRedundancy = ud.object(forKey: "cam_ic_wifi_red") != nil ? ud.bool(forKey: "cam_ic_wifi_red") : true
        self.intercomSpeakerOut = ud.object(forKey: "cam_ic_speaker_out") != nil ? ud.bool(forKey: "cam_ic_speaker_out") : true
        let savedMicGain = ud.object(forKey: "cam_ic_mic_gain") != nil ? ud.float(forKey: "cam_ic_mic_gain") : 1.0
        self.micGain = max(0.0, min(2.0, savedMicGain))

        let storedId = ud.integer(forKey: "cam_unique_id")
        if storedId > 0 {
            self.cameraId = UInt32(storedId)
        } else {
            let newId = UInt32.random(in: 1000...999_999)
            ud.set(Int(newId), forKey: "cam_unique_id")
            self.cameraId = newId
        }
        super.init()

        // Critical: prevent AVCaptureSession from hijacking AVAudioSession behind IntercomAudioController
        // AND disable automatic Wide Color / P3 reconfiguration so SDR sRGB/Rec.709 capture stays zero-lag!
        singleSession.automaticallyConfiguresApplicationAudioSession = false
        singleSession.automaticallyConfiguresCaptureDeviceForWideColor = false
        multiCamSession?.automaticallyConfiguresApplicationAudioSession = false
        multiCamSession?.automaticallyConfiguresCaptureDeviceForWideColor = false

        lv_init()
        UIDevice.current.isBatteryMonitoringEnabled = true
        updateThermalTemperature()
        let simd = lv_get_cpu_simd_info().map { String(cString: $0) } ?? "NEON"
        self.statusText = tr("Готово • ", "Ready • ") + simd

        let nc = NotificationCenter.default
        sessionObservers.append(nc.addObserver(forName: ProcessInfo.thermalStateDidChangeNotification, object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor in self?.updateThermalTemperature() }
        })
        sessionObservers.append(nc.addObserver(forName: AVCaptureSession.wasInterruptedNotification, object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor in
                guard let self, self.isStreaming, !self.isDemoMode else { return }
                self.statusText = tr("Камеру призупинено системою", "Camera session interrupted")
            }
        })
        sessionObservers.append(nc.addObserver(forName: AVCaptureSession.interruptionEndedNotification, object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor in
                guard let self, self.isStreaming, !self.isDemoMode else { return }
                self.statusText = "\(self.resolution.rawValue) \(self.fps)p \(self.codec.shortName) → \(self.destIp):\(self.videoPort)"
            }
        })
        sessionObservers.append(nc.addObserver(forName: UIDevice.orientationDidChangeNotification, object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor in self?.syncCaptureConnectionOrientation() }
        })
        sessionObservers.append(nc.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor in
                guard let self else { return }
                if !self.isStreaming {
                    self.sessionQueue.async { [singleSession = self.singleSession, multiCamSession = self.multiCamSession] in
                        if singleSession.isRunning { singleSession.stopRunning() }
                        if let mc = multiCamSession, mc.isRunning { mc.stopRunning() }
                    }
                    self.isPreviewActive = false
                }
            }
        })
        sessionObservers.append(nc.addObserver(forName: UIApplication.willEnterForegroundNotification, object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor in
                guard let self else { return }
                if !self.isDemoMode && !self.isPreviewActive && self.duoMode != .duoCompanion {
                    self.startLocalPreviewIfAuthorized()
                }
            }
        })

        browser.onStudiosUpdated = { [weak self] studios in
            self?.autoSelectDiscoveredStudioIfNeeded(studios)
        }
        browser.onRemoteDuoCommand = { [weak self] tally, focus, iso, shutter, wb, tc in
            guard let self else { return }
            if let t = tally { self.tallyState = t }
            if let f = focus {
                self.autoFocus = false
                self.focusPosition = f
                self.applyManualCameraControls()
            }
            if let i = iso {
                self.autoExposure = false
                self.isoValue = i
                self.applyManualCameraControls()
            }
            if let sh = shutter {
                self.autoExposure = false
                self.shutterAngle = sh
                self.applyManualCameraControls()
            }
            if let w = wb {
                self.autoWhiteBalance = false
                self.wbKelvin = w
                self.applyManualCameraControls()
            }
            if let tc, !tc.isEmpty {
                self.telemetry.timecode = tc
            }
        }

        intercomAudio.setSpeakerOutput(intercomSpeakerOut)
        // Always push 48 kHz mono mic frames to LanVidCore while Intercom is active so the built-in
        // STFT Spectral Noise Suppressor stays calibrated even before PTT press and Call Chime
        // transmits cleanly without hot-mic bleed!
        intercomAudio.onMicFloat = { [weak self] ptr, count in
            guard let self else { return }
            if self.ullcTxLock.try() {
                if let aud = self.ullcAudioSenderHandle {
                    let audioPtsUs = UInt32(truncatingIfNeeded: DispatchTime.now().uptimeNanoseconds / 1000)
                    _ = lv_sender_push_audio_chunk(
                        aud,
                        UnsafeRawPointer(ptr),
                        Int32(count),
                        48_000,
                        1,
                        Int32(LV_AUDIO_FORMAT_F32.rawValue),
                        audioPtsUs
                    )
                }
                self.ullcTxLock.unlock()
            }
            guard self.tallyLock.try() else { return }
            defer { self.tallyLock.unlock() }
            if let vh = self.intercomHandle ?? self.tallyHandle {
                lv_intercom_push_mic_pcm(vh, ptr, Int32(count))
            }
        }
        intercomAudio.onPullIfbFloat = { [weak self] dst, count in
            guard let self else { return false }
            guard self.tallyLock.try() else { return false }
            defer { self.tallyLock.unlock() }
            guard let vh = self.intercomHandle ?? self.tallyHandle, self.isIfbListenOpen else { return false }
            return lv_intercom_pull_rx_pcm(vh, dst, Int32(count)) > 0
        }
    }

    deinit {
        for obs in sessionObservers { NotificationCenter.default.removeObserver(obs) }
        reticleHideTask?.cancel()
        toastHideTask?.cancel()
        tickTimer?.invalidate()
        tallyPollTimer?.cancel()
        tallyPollTimer = nil
        intercomAudio.stop()
        if singleSession.isRunning { singleSession.stopRunning() }
        if let mc = multiCamSession, mc.isRunning { mc.stopRunning() }
        senderLock.lock()
        let s = senderHandle
        senderHandle = nil
        senderLock.unlock()
        if let s {
            lv_sender_stop(s)
            lv_sender_destroy(s)
        }
        ullcTxLock.lock()
        let utx = ullcTxHandle
        let uaud = ullcAudioSenderHandle
        let usrv = ullcCamServerHandle
        ullcTxHandle = nil
        ullcAudioSenderHandle = nil
        ullcCamServerHandle = nil
        ullcTxLock.unlock()
        if let utx {
            lv_ios_ullc_tx_stop(utx)
            lv_ios_ullc_tx_destroy(utx)
        }
        if let uaud {
            lv_sender_stop(uaud)
            lv_sender_destroy(uaud)
        }
        if let usrv {
            lv_ullc_cam_server_set_callbacks(usrv, nil, nil, nil, nil)
            lv_ullc_cam_server_destroy(usrv)
        }
        tallyLock.lock()
        let t = tallyHandle
        let ic = intercomHandle
        tallyHandle = nil
        intercomHandle = nil
        tallyLock.unlock()
        if let t {
            lv_camera_set_tally_callback(t, nil, nil)
            lv_camera_set_control_callback(t, nil, nil)
            lv_tally_intercom_set_video_config_sync_callback(t, nil, nil)
            lv_intercom_set_group_sync_callback(t, nil, nil)
            lv_tally_intercom_destroy(t)
        }
        if let ic {
            lv_camera_set_tally_callback(ic, nil, nil)
            lv_tally_intercom_set_video_config_sync_callback(ic, nil, nil)
            lv_intercom_set_group_sync_callback(ic, nil, nil)
            lv_tally_intercom_destroy(ic)
        }
    }

    // MARK: - Theme Toggle

    func toggleTheme() {
        withAnimation(.easeInOut(duration: 0.16)) {
            themeMode = (themeMode == .dark) ? .light : .dark
        }
    }

    // MARK: - Local Camera Preview (immediate live framing before GO LIVE)

    func startLocalPreviewIfAuthorized() {
        #if targetEnvironment(simulator)
        return
        #else
        guard !isDemoMode, duoMode != .duoCompanion else { return }
        let status = AVCaptureDevice.authorizationStatus(for: .video)
        if status == .authorized {
            configureAndStartCapture()
        } else if status == .notDetermined {
            AVCaptureDevice.requestAccess(for: .video) { [weak self] granted in
                Task { @MainActor in
                    guard let self, granted, !self.isDemoMode else { return }
                    self.configureAndStartCapture()
                }
            }
        }
        #endif
    }

    // MARK: - Discovery & Demo Cine Studio

    func startDiscovery() {
        browser.start(localRole: duoRole, localLabel: cameraLabel, demoMode: isDemoMode, enableDuoListener: duoMode != .singleHUD)
        if !isDemoMode {
            ensureUllcCamServerStarted()
        }
    }

    private func autoSelectDiscoveredStudioIfNeeded(_ studios: [DiscoveredStudio]) {
        guard !isStreaming && !isIntercomActive && !isDemoMode, let preferred = studios.first else { return }
        let clean = destIp.trimmingCharacters(in: .whitespacesAndNewlines)
        let currentGone = currentDestinationIsGone(studios, cleanIp: clean)
        if clean.isEmpty || clean == "198.51.100.24" || (!userManuallyPickedIp && currentGone) {
            isAutoUpdatingDestIp = true
            defer { isAutoUpdatingDestIp = false }
            destIp = preferred.host
            videoPort = Int(preferred.videoPort)
            tallyPort = Int(preferred.tallyPort)
            extraVideoDestinations.removeAll { $0.host == preferred.host && $0.port == preferred.videoPort }
        }
    }

    func selectStudio(_ studio: DiscoveredStudio) {
        let wasStreaming = isStreaming && !isDemoMode
        let wasIntercom = isIntercomActive && !isDemoMode
        let videoChanged = (destIp != studio.host || videoPort != Int(studio.videoPort))
        let tallyChanged = (destIp != studio.host || tallyPort != Int(studio.tallyPort))
        userManuallyPickedIp = true
        destIp = studio.host
        videoPort = Int(studio.videoPort)
        tallyPort = Int(studio.tallyPort)
        // Remove primary from extra destinations if it was listed there to avoid duplicate packets
        extraVideoDestinations.removeAll { $0.host == studio.host && $0.port == studio.videoPort }
        statusText = tr("Обрано відео-студію: ", "Selected video studio: ") + studio.name
        showTouchToast(studio.name, icon: "desktopcomputer")
        if wasStreaming && (videoChanged || tallyChanged) {
            startLiveStreamingAuthorized()
        } else if wasIntercom && tallyChanged && !isIntercomSplitFromTally {
            _ = ensureStudioControlLink(ip: studio.host, port: tallyPort, forceReconnect: true)
            statusText = tr("Інтерком → ", "Intercom → ") + "\(studio.host):\(tallyPort)"
        }
    }

    func isExtraVideoDestination(_ studio: DiscoveredStudio) -> Bool {
        extraVideoDestinations.contains { $0.host == studio.host && $0.port == studio.videoPort }
    }

    func toggleExtraVideoDestination(_ studio: DiscoveredStudio) {
        if studio.host == destIp && Int(studio.videoPort) == videoPort { return }
        if let idx = extraVideoDestinations.firstIndex(where: { $0.host == studio.host && $0.port == studio.videoPort }) {
            extraVideoDestinations.remove(at: idx)
            showTouchToast(tr("Прибрано: ", "Removed: ") + studio.name, icon: "minus.circle")
        } else if extraVideoDestinations.count < 7 {
            extraVideoDestinations.append(VideoDestination(host: studio.host, port: studio.videoPort, name: studio.name))
            showTouchToast(tr("Додано відео → ", "Added video → ") + studio.name, icon: "plus.circle.fill")
        }
    }

    func addExtraVideoDestination(host: String, port: Int, name: String = "") {
        let clean = host.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !clean.isEmpty, port > 0, port <= 65535 else { return }
        if clean == destIp.trimmingCharacters(in: .whitespacesAndNewlines) && port == videoPort { return }
        if extraVideoDestinations.contains(where: { $0.host == clean && Int($0.port) == port }) { return }
        guard extraVideoDestinations.count < 7 else { return }
        extraVideoDestinations.append(VideoDestination(host: clean, port: UInt16(port), name: name.isEmpty ? "\(clean):\(port)" : name))
    }

    func removeExtraVideoDestination(_ dst: VideoDestination) {
        extraVideoDestinations.removeAll { $0.id == dst.id }
    }

    private func syncExtraVideoDestinationsToSender() {
        let cleanPrimary = destIp.trimmingCharacters(in: .whitespacesAndNewlines)
        let extras = extraVideoDestinations.filter { !($0.host == cleanPrimary && Int($0.port) == videoPort) }
        senderLock.lock()
        if let s = senderHandle {
            lv_sender_clear_extra_destinations(s)
            for dst in extras {
                dst.host.withCString { cIp in
                    _ = lv_sender_add_destination(s, cIp, dst.port)
                }
            }
        }
        senderLock.unlock()
        if isStreaming && !isDemoMode {
            let suffix = extras.isEmpty ? "" : " (+\(extras.count))"
            statusText = "\(resolution.rawValue) \(fps)p \(codec.shortName) → \(cleanPrimary):\(videoPort)\(suffix)"
        }
    }

    func selectIntercomDesk(_ desk: DiscoveredIntercomDesk) {
        let sameAsStudio = (!desk.isDedicated && desk.host == destIp && Int(desk.port) == tallyPort)
        useSeparateIntercom = !sameAsStudio
        intercomIp = desk.host
        intercomPort = Int(desk.port)
        showTouchToast(tr("Інтерком → ", "Intercom → ") + desk.name, icon: "headphones")
        if isIntercomActive && !isDemoMode {
            reconnectIntercomEndpoint()
        }
    }

    func selectSameIntercomAsVideo() {
        useSeparateIntercom = false
        showTouchToast(tr("Інтерком: як у відео-студії", "Intercom: Same as Video Studio"), icon: "headphones")
        if isIntercomActive && !isDemoMode {
            reconnectIntercomEndpoint()
        }
    }

    func handlePairingURL(_ url: URL) {
        guard url.scheme?.lowercased() == "lanvid",
              let comps = URLComponents(url: url, resolvingAgainstBaseURL: false) else { return }
        var q: [String: String] = [:]
        for item in comps.queryItems ?? [] {
            if let v = item.value, !v.isEmpty { q[item.name.lowercased()] = v }
        }
        let role = (q["role"] ?? "").lowercased()
        if role == "intercom" {
            let host = q["ihost"] ?? q["host"] ?? ""
            let port = Int(q["iport"] ?? q["tport"] ?? "5024") ?? 5024
            if !host.isEmpty {
                useSeparateIntercom = true
                intercomIp = host
                intercomPort = port
                showTouchToast(tr("Інтерком QR → ", "Intercom QR → ") + "\(host):\(port)", icon: "qrcode")
                if !isDemoMode {
                    if isIntercomActive {
                        reconnectIntercomEndpoint()
                    } else {
                        startIntercom()
                    }
                }
            }
            return
        }
        if let host = q["host"], !host.isEmpty {
            destIp = host
        }
        if let vp = q["vport"].flatMap(Int.init), vp > 0 { videoPort = vp }
        if let tp = q["tport"].flatMap(Int.init), tp > 0 { tallyPort = tp }
        if let ihost = q["ihost"], !ihost.isEmpty {
            useSeparateIntercom = true
            intercomIp = ihost
            intercomPort = Int(q["iport"] ?? "5024") ?? 5024
        }
        showTouchToast(tr("Підключено за QR", "Paired via QR"), icon: "qrcode")
        reconnectIfEndpointChanged()
    }

    func startDemoCineStudio(tally: ProTallyState = .preview, mode: DuoMode = .singleHUD) {
        stopIntercom(silent: true)
        stopStreaming(keepPreview: false)
        isDemoMode = true
        isStreaming = true
        isIntercomActive = true
        isPreviewActive = true
        UIApplication.shared.isIdleTimerDisabled = true
        streamStartWallTime = CACurrentMediaTime()
        duoMode = mode
        tallyState = tally
        remoteRec = (tally == .program)
        directorSpeaking = (tally == .program)
        isApplyingRemoteSync = true
        resolution = .uhd4k
        fps = 60
        codec = .hevc
        bitrateMbps = 35.0
        isApplyingRemoteSync = false
        shutterAngle = 180
        isoValue = 400
        wbKelvin = 5600
        exposureBias = 0.0
        zoomFactor = 1.0
        minDisplayZoom = 0.5
        maxDisplayZoom = 10.0
        autoExposure = false
        autoWhiteBalance = false
        autoFocus = false
        aeAfLocked = false
        focusPosition = 0.48
        stabilizationLevel = .standard
        activeHardwareStabilization = .standard
        supportedStabilizationLevels = StabilizationLevel.allCases

        var t = telemetry
        t.codecBackend = "VideoToolbox H.265 (HW)"
        t.bitrateMbps = 35.2
        t.latencyMs = 7.8
        t.jitterMs = 0.31
        t.lossPct = 0.0
        t.bufferPct = 98
        t.actualFps = 60.0
        telemetry = t

        intercomDeskConfirmed = true
        assignedGroupId = 1
        allowGroupSwitch = true
        groupPartylineEnabled = true
        intercomGroups = [
            IsolatedIntercomGroup(id: 1, colorIdx: 2, memberCount: 3, speakingCount: 1, name: tr("Камери", "Cameras")),
            IsolatedIntercomGroup(id: 2, colorIdx: 3, memberCount: 2, speakingCount: 0, name: tr("Світло", "Lighting")),
            IsolatedIntercomGroup(id: 3, colorIdx: 1, memberCount: 2, speakingCount: 0, name: tr("Звук", "Audio"))
        ]
        intercomStats = IntercomVoiceStats(
            txKbps: 18.2, rxKbps: 22.4, txPackets: 840, rxPackets: 1120,
            fecRecovered: 2, plcConcealed: 0, duplicatesDropped: 14,
            bitrateKbps: intercomBitrateKbps, frameMs: intercomFrameMs, nrReductionDb: 11.2
        )

        statusText = tr("Demo Cine Studio активна • Без підключення ПК", "Demo Cine Studio active • No PC required")
        browser.start(localRole: duoRole, localLabel: cameraLabel, demoMode: true, enableDuoListener: false)
        startTelemetryTimer()
    }

    func exitDemoMode() {
        isDemoMode = false
        stopIntercom(silent: true)
        stopStreaming(keepPreview: false)
        statusText = tr("Демо завершено • Готово до підключення", "Demo ended • Ready to connect")
        browser.start(localRole: duoRole, localLabel: cameraLabel, demoMode: false, enableDuoListener: duoMode != .singleHUD)
        ensureUllcCamServerStarted()
        startLocalPreviewIfAuthorized()
    }

    func cycleDemoTally() {
        switch tallyState {
        case .standby:
            tallyState = .preview
            remoteRec = false
            directorSpeaking = false
        case .preview:
            tallyState = .program
            remoteRec = true
            directorSpeaking = true
        case .program:
            tallyState = .standby
            remoteRec = false
            directorSpeaking = false
        }
        syncDuoStateToPeers()
    }

    // MARK: - Multi-Level Image Stabilization (runs asynchronously on sessionQueue)

    func setStabilizationLevel(_ level: StabilizationLevel) {
        stabilizationLevel = level
        selectionFeedback.selectionChanged()
        let effectiveLevel: StabilizationLevel = gimbalMode ? .off : level
        if isDemoMode {
            activeHardwareStabilization = effectiveLevel
            showTouchToast(tr("Стабілізація: ", "Stabilization: ") + effectiveLevel.title, icon: effectiveLevel.systemIcon)
            return
        }
        applyStabilizationToActiveSessions(effectiveLevel)
        showTouchToast(tr("Стабілізація: ", "Stabilization: ") + effectiveLevel.title, icon: effectiveLevel.systemIcon)
    }

    /// Synchronizes AVCaptureVideoPreviewLayer connection stabilization on sessionQueue right after UIView attachment.
    func syncPreviewLayerStabilization() {
        let level: StabilizationLevel = gimbalMode ? .off : stabilizationLevel
        sessionQueue.async { [weak self] in
            guard let self else { return }
            let fmt = self.primaryDevice?.activeFormat
            for conn in self.singleSession.connections where conn.videoPreviewLayer != nil {
                Self.applyPreviewConnectionStabilization(conn, level: level, format: fmt)
            }
            if let mc = self.multiCamSession {
                for conn in mc.connections where conn.videoPreviewLayer != nil {
                    Self.applyPreviewConnectionStabilization(conn, level: level, format: fmt)
                }
            }
        }
    }

    func cycleStabilizationLevel() {
        let all = StabilizationLevel.allCases
        if let idx = all.firstIndex(of: stabilizationLevel) {
            setStabilizationLevel(all[(idx + 1) % all.count])
        }
    }

    private nonisolated static func isHeavyLookaheadMode(_ mode: AVCaptureVideoStabilizationMode) -> Bool {
        if mode == .cinematic || mode == .cinematicExtended { return true }
        if #available(iOS 18.0, *), mode == .cinematicExtendedEnhanced { return true }
        return false
    }

    private nonisolated static func resolveAVStabilizationMode(
        for requested: StabilizationLevel,
        format: AVCaptureDevice.Format?
    ) -> (mode: AVCaptureVideoStabilizationMode, resolvedLevel: StabilizationLevel) {
        // Honest 5-tier latency ladder:
        // .off       -> .off (0 ms, hardware OIS stays active)
        // .standard  -> .lowLatency (iOS 26) / .previewOptimized (iOS 17+) (~20-35 ms, live-safe!)
        // .cinematic -> .standard (~70-100 ms, balanced live-safe EIS)
        // .active    -> .cinematic (~350-600 ms lookahead)
        // .ultra     -> .cinematicExtendedEnhanced / .cinematicExtended (~1.5-2.0 s lookahead!)
        let candidates: [(AVCaptureVideoStabilizationMode, StabilizationLevel)]
        switch requested {
        case .off:
            return (.off, .off)
        case .standard:
            #if compiler(>=6.2)
            if #available(iOS 26.0, *) {
                candidates = [(.lowLatency, .standard), (.previewOptimized, .standard), (.standard, .cinematic), (.off, .off)]
            } else if #available(iOS 17.0, *) {
                candidates = [(.previewOptimized, .standard), (.standard, .cinematic), (.off, .off)]
            } else {
                candidates = [(.standard, .cinematic), (.off, .off)]
            }
            #else
            if #available(iOS 17.0, *) {
                candidates = [(.previewOptimized, .standard), (.standard, .cinematic), (.off, .off)]
            } else {
                candidates = [(.standard, .cinematic), (.off, .off)]
            }
            #endif
        case .cinematic:
            candidates = [(.standard, .cinematic), (.off, .off)]
        case .active:
            candidates = [(.cinematic, .active), (.standard, .cinematic), (.off, .off)]
        case .ultra:
            if #available(iOS 18.0, *) {
                candidates = [
                    (.cinematicExtendedEnhanced, .ultra),
                    (.cinematicExtended, .ultra),
                    (.cinematic, .active),
                    (.standard, .cinematic),
                    (.off, .off)
                ]
            } else {
                candidates = [
                    (.cinematicExtended, .ultra),
                    (.cinematic, .active),
                    (.standard, .cinematic),
                    (.off, .off)
                ]
            }
        }
        guard let fmt = format else { return candidates.first ?? (.off, .off) }
        for (mode, lvl) in candidates {
            if mode == .off || fmt.isVideoStabilizationModeSupported(mode) {
                return (mode, lvl)
            }
        }
        return (.off, .off)
    }

    private nonisolated static func querySupportedStabilizationLevels(format: AVCaptureDevice.Format) -> [StabilizationLevel] {
        var result: [StabilizationLevel] = [.off]
        var lowLatSupported = false
        if #available(iOS 17.0, *), format.isVideoStabilizationModeSupported(.previewOptimized) {
            lowLatSupported = true
        }
        #if compiler(>=6.2)
        if #available(iOS 26.0, *), format.isVideoStabilizationModeSupported(.lowLatency) {
            lowLatSupported = true
        }
        #endif
        if lowLatSupported { result.append(.standard) }
        if format.isVideoStabilizationModeSupported(.standard) { result.append(.cinematic) }
        if format.isVideoStabilizationModeSupported(.cinematic) { result.append(.active) }
        var ultraSupported = format.isVideoStabilizationModeSupported(.cinematicExtended)
        if #available(iOS 18.0, *), format.isVideoStabilizationModeSupported(.cinematicExtendedEnhanced) {
            ultraSupported = true
        }
        if ultraSupported { result.append(.ultra) }
        return result
    }

    private nonisolated static func applyOutputConnectionStabilization(
        _ conn: AVCaptureConnection,
        mode: AVCaptureVideoStabilizationMode,
        wantIntrinsicMatrixWhenOff: Bool
    ) {
        // AVFoundation forbids cameraIntrinsicMatrixDeliveryEnabled == true when video stabilization warps frames:
        // disable intrinsic matrix delivery BEFORE enabling EIS, and only enable it when mode == .off.
        if mode != .off && conn.isCameraIntrinsicMatrixDeliveryEnabled {
            conn.isCameraIntrinsicMatrixDeliveryEnabled = false
        }
        if conn.isVideoStabilizationSupported && conn.preferredVideoStabilizationMode != mode {
            conn.preferredVideoStabilizationMode = mode
        }
        let wantIntr = (mode == .off) && wantIntrinsicMatrixWhenOff
        if conn.isCameraIntrinsicMatrixDeliverySupported && conn.isCameraIntrinsicMatrixDeliveryEnabled != wantIntr {
            conn.isCameraIntrinsicMatrixDeliveryEnabled = wantIntr
        }
    }

    private nonisolated static func applyPreviewConnectionStabilization(
        _ conn: AVCaptureConnection,
        level: StabilizationLevel,
        format: AVCaptureDevice.Format?
    ) {
        guard conn.isVideoStabilizationSupported else { return }
        let desired: AVCaptureVideoStabilizationMode
        if level == .off {
            desired = .off
        } else {
            #if compiler(>=6.2)
            if #available(iOS 26.0, *), level == .standard,
               let fmt = format, fmt.isVideoStabilizationModeSupported(.lowLatency) {
                desired = .lowLatency
            } else if #available(iOS 17.0, *),
                      let fmt = format, fmt.isVideoStabilizationModeSupported(.previewOptimized) {
                desired = (level == .standard) ? .previewOptimized : .auto
            } else {
                desired = .auto
            }
            #else
            if #available(iOS 17.0, *),
               let fmt = format, fmt.isVideoStabilizationModeSupported(.previewOptimized) {
                desired = (level == .standard) ? .previewOptimized : .auto
            } else {
                desired = .auto
            }
            #endif
        }
        if conn.preferredVideoStabilizationMode != desired {
            conn.preferredVideoStabilizationMode = desired
        }
    }

    private func applyStabilizationToActiveSessions(_ level: StabilizationLevel) {
        let fallbackRes: CineResolution = (codec == .ullc && resolution == .uhd4k) ? .fhd1080 : resolution
        let fallbackFps: Int = max(15, min(60, fps))
        sessionQueue.async { [weak self] in
            guard let self else { return }
            let dev = self.primaryDevice
            let effRes = self.configuredResolution ?? fallbackRes
            let effFps = self.configuredFps > 0 ? self.configuredFps : fallbackFps
            var resolved = Self.resolveAVStabilizationMode(for: level, format: dev?.activeFormat)
            var upgradedFormat: (format: AVCaptureDevice.Format, effectiveFps: Int)?
            if level != .off, let cam = dev, (resolved.mode == .off || resolved.resolvedLevel != level) {
                if let better = Self.selectOptimalFormat(
                    for: cam,
                    targetRes: effRes,
                    targetFps: effFps,
                    targetStab: level,
                    preferFullRange420f: self.configuredUllcMode
                ) {
                    let candRes = Self.resolveAVStabilizationMode(for: level, format: better.format)
                    if candRes.mode != .off && better.format != cam.activeFormat {
                        upgradedFormat = better
                        resolved = candRes
                    }
                }
            }
            var appliedLevel = resolved.resolvedLevel

            // If leaving a heavy temporal lookahead EIS mode (0.5–2.0 s buffer), briefly cycle the
            // capture session so Apple's ISP immediately flushes its buffered frames (UDP sender stays open!).
            var leavingHeavySingle = false
            for out in self.singleSession.outputs {
                if let conn = out.connection(with: .video),
                   Self.isHeavyLookaheadMode(conn.activeVideoStabilizationMode),
                   !Self.isHeavyLookaheadMode(resolved.mode) {
                    leavingHeavySingle = true
                }
            }
            let wasRunningSingle = self.singleSession.isRunning
            if leavingHeavySingle && wasRunningSingle {
                self.singleSession.stopRunning()
            }
            self.singleSession.beginConfiguration()
            if let cam = dev, let up = upgradedFormat {
                if self.singleSession.sessionPreset != .inputPriority {
                    self.singleSession.sessionPreset = .inputPriority
                }
                let preservedZoom = max(cam.minAvailableVideoZoomFactor, min(up.format.videoMaxZoomFactor, cam.videoZoomFactor))
                Self.applyFormatAndFrameRate(to: cam, format: up.format, targetFps: up.effectiveFps, hwZoom: preservedZoom)
            }
            for out in self.singleSession.outputs {
                if let conn = out.connection(with: .video) {
                    Self.applyOutputConnectionStabilization(
                        conn,
                        mode: resolved.mode,
                        wantIntrinsicMatrixWhenOff: self.configuredUllcMode
                    )
                }
            }
            for conn in self.singleSession.connections where conn.videoPreviewLayer != nil {
                Self.applyPreviewConnectionStabilization(conn, level: level, format: dev?.activeFormat)
            }
            self.singleSession.commitConfiguration()
            if leavingHeavySingle && wasRunningSingle {
                self.singleSession.startRunning()
            }
            for out in self.singleSession.outputs {
                if let conn = out.connection(with: .video), conn.isVideoStabilizationSupported {
                    let act = conn.activeVideoStabilizationMode
                    appliedLevel = (act != .off || resolved.mode == .off)
                        ? Self.level(from: act, fallback: resolved.resolvedLevel)
                        : resolved.resolvedLevel
                }
            }

            if let mc = self.multiCamSession {
                var leavingHeavyMulti = false
                for out in mc.outputs {
                    if let conn = out.connection(with: .video),
                       Self.isHeavyLookaheadMode(conn.activeVideoStabilizationMode),
                       !Self.isHeavyLookaheadMode(resolved.mode) {
                        leavingHeavyMulti = true
                    }
                }
                let wasRunningMulti = mc.isRunning
                if leavingHeavyMulti && wasRunningMulti { mc.stopRunning() }
                mc.beginConfiguration()
                for out in mc.outputs {
                    if let conn = out.connection(with: .video) {
                        Self.applyOutputConnectionStabilization(conn, mode: resolved.mode, wantIntrinsicMatrixWhenOff: false)
                    }
                }
                for conn in mc.connections where conn.videoPreviewLayer != nil {
                    Self.applyPreviewConnectionStabilization(conn, level: level, format: dev?.activeFormat)
                }
                mc.commitConfiguration()
                if leavingHeavyMulti && wasRunningMulti { mc.startRunning() }
                for out in mc.outputs {
                    if let conn = out.connection(with: .video), conn.isVideoStabilizationSupported {
                        let act = conn.activeVideoStabilizationMode
                        appliedLevel = (act != .off || resolved.mode == .off)
                            ? Self.level(from: act, fallback: resolved.resolvedLevel)
                            : resolved.resolvedLevel
                    }
                }
            }

            self.captureLagLock.lock()
            self._smoothedCaptureLagMs = 0.0
            self.captureLagLock.unlock()

            let supported = dev.map { Self.querySupportedStabilizationLevels(format: $0.activeFormat) } ?? StabilizationLevel.allCases
            Task { @MainActor [weak self] in
                self?.activeHardwareStabilization = appliedLevel
                self?.supportedStabilizationLevels = supported
            }
        }
    }

    private nonisolated static func level(from mode: AVCaptureVideoStabilizationMode, fallback: StabilizationLevel) -> StabilizationLevel {
        switch mode {
        case .off: return .off
        case .standard: return .cinematic
        case .cinematic: return .active
        case .cinematicExtended: return .ultra
        case .auto: return fallback
        default:
            #if compiler(>=6.2)
            if #available(iOS 26.0, *), mode == .lowLatency {
                return .standard
            }
            #endif
            if #available(iOS 17.0, *), mode == .previewOptimized {
                return .standard
            }
            if #available(iOS 18.0, *), mode == .cinematicExtendedEnhanced {
                return .ultra
            }
            return fallback
        }
    }

    // MARK: - Intuitive Viewfinder Touch Interactions (all hardware locks off Main Thread!)

    func showTouchToast(_ text: String, icon: String = "viewfinder") {
        if touchHUD.toastText != text || touchHUD.toastIcon != icon {
            touchHUD.toastText = text
            touchHUD.toastIcon = icon
        }
        toastHideTask?.cancel()
        toastHideTask = Task { [weak self] in
            try? await Task.sleep(nanoseconds: 1_500_000_000)
            guard !Task.isCancelled else { return }
            withAnimation(.easeOut(duration: 0.22)) {
                self?.touchHUD.toastText = nil
            }
        }
    }

    private func scheduleReticleAutoHide(after seconds: Double = 2.6) {
        reticleHideTask?.cancel()
        reticleHideTask = Task { [weak self] in
            try? await Task.sleep(nanoseconds: UInt64(seconds * 1_000_000_000))
            guard !Task.isCancelled, let self else { return }
            if !self.aeAfLocked && !self.touchHUD.adjustingExposure && !self.touchHUD.adjustingFocus {
                withAnimation(.easeOut(duration: 0.25)) {
                    self.touchHUD.visible = false
                }
            }
        }
    }

    func focusAndExpose(atDevicePoint devicePoint: CGPoint, viewNormalizedPoint: CGPoint) {
        lightImpact.impactOccurred()
        aeAfLocked = false
        autoFocus = true
        autoExposure = true
        exposureBias = 0.0

        var hud = touchHUD
        hud.normalizedPoint = viewNormalizedPoint
        hud.visible = true
        hud.locked = false
        hud.adjustingExposure = false
        hud.adjustingFocus = false
        withAnimation(.spring(response: 0.22, dampingFraction: 0.78)) {
            touchHUD = hud
        }
        scheduleReticleAutoHide(after: 2.8)

        if isDemoMode {
            let distFromCenter = hypot(viewNormalizedPoint.x - 0.5, viewNormalizedPoint.y - 0.5)
            focusPosition = Float(max(0.15, min(0.85, 0.48 + (distFromCenter - 0.15) * 0.25)))
            showTouchToast(tr("Фокус і експозиція", "Focus & Exposure"), icon: "viewfinder")
            return
        }

        sessionQueue.async { [weak self] in
            guard let dev = self?.primaryDevice else { return }
            do {
                try dev.lockForConfiguration()
                if dev.isFocusPointOfInterestSupported {
                    dev.focusPointOfInterest = devicePoint
                    if dev.isFocusModeSupported(.autoFocus) {
                        dev.focusMode = .autoFocus
                    } else if dev.isFocusModeSupported(.continuousAutoFocus) {
                        dev.focusMode = .continuousAutoFocus
                    }
                }
                if dev.isExposurePointOfInterestSupported {
                    dev.exposurePointOfInterest = devicePoint
                    if dev.isExposureModeSupported(.continuousAutoExposure) {
                        dev.exposureMode = .continuousAutoExposure
                    } else if dev.isExposureModeSupported(.autoExpose) {
                        dev.exposureMode = .autoExpose
                    }
                }
                dev.setExposureTargetBias(0.0, completionHandler: nil)
                dev.isSubjectAreaChangeMonitoringEnabled = true
                dev.unlockForConfiguration()
            } catch {}
        }
    }

    func lockFocusAndExposure(atDevicePoint devicePoint: CGPoint, viewNormalizedPoint: CGPoint) {
        mediumImpact.impactOccurred()
        aeAfLocked = true
        autoFocus = false
        autoExposure = false

        var hud = touchHUD
        hud.normalizedPoint = viewNormalizedPoint
        hud.visible = true
        hud.locked = true
        hud.adjustingExposure = false
        hud.adjustingFocus = false
        withAnimation(.spring(response: 0.22, dampingFraction: 0.72)) {
            touchHUD = hud
        }
        reticleHideTask?.cancel()
        showTouchToast(tr("AE / AF заблоковано", "AE / AF Locked"), icon: "lock.fill")

        if isDemoMode { return }

        sessionQueue.async { [weak self] in
            guard let self, let dev = self.primaryDevice else { return }
            var lockedLensPos: Float?
            do {
                try dev.lockForConfiguration()
                if dev.isFocusPointOfInterestSupported { dev.focusPointOfInterest = devicePoint }
                if dev.isExposurePointOfInterestSupported { dev.exposurePointOfInterest = devicePoint }
                if dev.isFocusModeSupported(.locked) {
                    dev.focusMode = .locked
                    lockedLensPos = dev.lensPosition
                }
                if dev.isExposureModeSupported(.locked) {
                    dev.exposureMode = .locked
                }
                dev.unlockForConfiguration()
            } catch {}
            if let lp = lockedLensPos {
                Task { @MainActor [weak self] in self?.focusPosition = lp }
            }
        }
    }

    func unlockAeAf() {
        guard aeAfLocked else { return }
        resetTouchFocusAndExposure()
    }

    func setExposureBias(_ newBias: Float, activeDrag: Bool = false) {
        let clamped = max(-3.0, min(3.0, newBias))
        let nearZero = abs(clamped) < 0.08
        if nearZero && !lastEvHapticZeroCross {
            selectionFeedback.selectionChanged()
        }
        lastEvHapticZeroCross = nearZero

        let snapped = nearZero ? 0.0 : (round(clamped * 10.0) / 10.0)
        if abs(exposureBias - snapped) >= 0.04 || touchHUD.adjustingExposure != activeDrag {
            exposureBias = snapped
            var hud = touchHUD
            hud.visible = true
            hud.adjustingExposure = activeDrag
            touchHUD = hud
        }

        if !activeDrag {
            scheduleReticleAutoHide(after: 2.2)
        } else {
            reticleHideTask?.cancel()
        }

        let sign = snapped >= 0 ? "+" : ""
        showTouchToast(String(format: "%@ %@%.1f EV", tr("Експозиція", "Exposure"), sign, snapped), icon: "sun.max.fill")

        if isDemoMode { return }

        sessionQueue.async { [weak self] in
            guard let dev = self?.primaryDevice else { return }
            do {
                try dev.lockForConfiguration()
                if dev.exposureMode == .custom && dev.isExposureModeSupported(.continuousAutoExposure) {
                    dev.exposureMode = .continuousAutoExposure
                    Task { @MainActor [weak self] in self?.autoExposure = true }
                }
                let hwClamped = max(dev.minExposureTargetBias, min(dev.maxExposureTargetBias, snapped))
                dev.setExposureTargetBias(hwClamped, completionHandler: nil)
                dev.unlockForConfiguration()
            } catch {}
        }
    }

    func setTouchManualFocus(_ position: Float, activeDrag: Bool = false) {
        let clamped = max(0.0, min(1.0, position))
        let quantized = round(clamped * 100.0) / 100.0
        autoFocus = false
        if abs(focusPosition - quantized) >= 0.005 || touchHUD.adjustingFocus != activeDrag {
            focusPosition = quantized
            touchHUD.adjustingFocus = activeDrag
        }
        if !activeDrag {
            scheduleReticleAutoHide(after: 1.8)
        } else {
            reticleHideTask?.cancel()
        }
        showTouchToast(String(format: "%@ %d%%", tr("Фокус MF", "Manual Focus"), Int(quantized * 100)), icon: "scope")

        if isDemoMode { return }

        sessionQueue.async { [weak self] in
            guard let dev = self?.primaryDevice else { return }
            do {
                try dev.lockForConfiguration()
                if dev.isLockingFocusWithCustomLensPositionSupported {
                    dev.setFocusModeLocked(lensPosition: quantized, completionHandler: nil)
                } else if dev.isFocusModeSupported(.locked) {
                    // Virtual multi-lens cameras (e.g. iPhone 13 mini DualWide) don't support custom lensPosition
                    dev.focusMode = .locked
                }
                dev.unlockForConfiguration()
            } catch {}
        }
    }

    func resetTouchFocusAndExposure() {
        mediumImpact.impactOccurred()
        aeAfLocked = false
        autoFocus = true
        autoExposure = true
        exposureBias = 0.0

        var hud = touchHUD
        hud.locked = false
        hud.normalizedPoint = CGPoint(x: 0.5, y: 0.5)
        hud.visible = true
        hud.adjustingExposure = false
        hud.adjustingFocus = false
        withAnimation(.easeOut(duration: 0.18)) {
            touchHUD = hud
        }
        scheduleReticleAutoHide(after: 1.3)
        showTouchToast(tr("AF / AE Авто · 0.0 EV", "AF / AE Auto · 0.0 EV"), icon: "arrow.counterclockwise")

        if isDemoMode {
            focusPosition = 0.48
            return
        }

        sessionQueue.async { [weak self] in
            guard let dev = self?.primaryDevice else { return }
            do {
                try dev.lockForConfiguration()
                if dev.isFocusPointOfInterestSupported { dev.focusPointOfInterest = CGPoint(x: 0.5, y: 0.5) }
                if dev.isFocusModeSupported(.continuousAutoFocus) { dev.focusMode = .continuousAutoFocus }
                if dev.isExposurePointOfInterestSupported { dev.exposurePointOfInterest = CGPoint(x: 0.5, y: 0.5) }
                if dev.isExposureModeSupported(.continuousAutoExposure) { dev.exposureMode = .continuousAutoExposure }
                dev.setExposureTargetBias(0.0, completionHandler: nil)
                dev.unlockForConfiguration()
            } catch {}
        }
    }

    func setDisplayZoom(_ requestedDisplayZoom: CGFloat, animated: Bool = false, showOverlay: Bool = true) {
        let clampedDisplay = max(minDisplayZoom, min(maxDisplayZoom, requestedDisplayZoom))
        if abs(zoomFactor - clampedDisplay) < 0.01 && !animated { return }
        zoomFactor = clampedDisplay

        let quantized = Int(round(clampedDisplay * 10))
        if [5, 10, 20, 30, 50].contains(quantized) && quantized != lastZoomDetent {
            selectionFeedback.selectionChanged()
        }
        lastZoomDetent = quantized

        let currentLens = lens
        if currentLens != .front {
            let nextLens: CineLens
            if clampedDisplay < 0.95 { nextLens = .ultraWide }
            else if clampedDisplay < 1.75 { nextLens = .wide }
            else if clampedDisplay < 2.65 { nextLens = .tele }
            else { nextLens = .tele3x }
            if lens != nextLens {
                let nextKey = Self.selectPhysicalDevice(for: nextLens).lensKey
                if nextKey == configuredLensKey {
                    lens = nextLens
                } else if !isDemoMode && !duoMode.isMultiCam && nextKey != lensSwitchInFlightKey {
                    // Crossing an optical boundary (e.g. pinch/"−" below 1×): switch the physical camera once,
                    // instead of silently clamping the zoom at the current lens' base factor.
                    lensSwitchInFlightKey = nextKey
                    selectLens(nextLens)
                    return
                }
            }
        }

        if showOverlay {
            showTouchToast(String(format: "%@ %.1f×", tr("Зум", "Zoom"), clampedDisplay), icon: "magnifyingglass")
        }

        if isDemoMode { return }

        let maxDisp = maxDisplayZoom
        sessionQueue.async { [weak self] in
            guard let self, let dev = self.primaryDevice else { return }
            let base = max(0.5, self.activePhysicalBaseZoom)
            let hwTarget = max(1.0, clampedDisplay / base)
            let maxHw = min(dev.activeFormat.videoMaxZoomFactor, maxDisp / base)
            let finalHw = max(dev.minAvailableVideoZoomFactor, min(maxHw, hwTarget))
            do {
                try dev.lockForConfiguration()
                if animated {
                    dev.ramp(toVideoZoomFactor: finalHw, withRate: 12.0)
                } else {
                    dev.cancelVideoZoomRamp()
                    dev.videoZoomFactor = finalHw
                }
                dev.unlockForConfiguration()
            } catch {}
        }
    }

    /// Physical lens key currently being opened by a zoom-driven lens switch (debounces repeated pinch events).
    private var lensSwitchInFlightKey: String = ""

    func stepZoom(up: Bool) {
        let steps: [CGFloat] = [0.5, 1.0, 1.5, 2.0, 3.0, 5.0, 8.0, 10.0].filter { $0 >= minDisplayZoom && $0 <= maxDisplayZoom }
        if up {
            if let next = steps.first(where: { $0 > zoomFactor + 0.05 }) {
                setDisplayZoom(next, animated: true)
            }
        } else {
            if let prev = steps.last(where: { $0 < zoomFactor - 0.05 }) {
                setDisplayZoom(prev, animated: true)
            }
        }
    }

    // MARK: - Live Streaming (LanVidCore + VideoToolbox + TallyIntercom)

    func toggleStreaming() {
        if isDemoMode {
            exitDemoMode()
            return
        }
        if isStreaming {
            stopStreaming(keepPreview: true)
        } else {
            startLiveStreaming()
        }
    }

    // MARK: - Shared Studio Control Link (:5022 Tally / ConfigSync / Intercom)

    @discardableResult
    private func ensureStudioControlLink(ip: String, port: Int, forceReconnect: Bool = false) -> Bool {
        let cleanIp = ip.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !cleanIp.isEmpty else { return false }

        tallyLock.lock()
        let existing = tallyHandle
        tallyLock.unlock()

        if existing != nil && !forceReconnect && activeTallyIp == cleanIp && activeTallyPort == port {
            syncIntercomState()
            if tallyPollTimer == nil {
                startTallyPollTimer()
            }
            sendLocalConfigSyncToStudio()
            return true
        }

        // Tear down stale handle before reconnecting to a new IP/port
        tallyPollTimer?.cancel()
        tallyPollTimer = nil
        tallyLock.lock()
        let oldTally = tallyHandle
        tallyHandle = nil
        tallyLock.unlock()
        if let old = oldTally {
            lv_camera_set_tally_callback(old, nil, nil)
            lv_camera_set_control_callback(old, nil, nil)
            lv_tally_intercom_set_video_config_sync_callback(old, nil, nil)
            lv_intercom_set_group_sync_callback(old, nil, nil)
            lv_tally_intercom_destroy(old)
        }

        let th = cleanIp.withCString { ipC in
            cameraLabel.withCString { lblC in
                lv_tally_intercom_create_camera(ipC, UInt16(clamping: port), cameraId, lblC)
            }
        }
        guard let th else {
            activeTallyIp = ""
            activeTallyPort = 0
            return false
        }

        configureIntercomHandle(th)
        attachControlAndIntercomCallbacks(to: th, includeCameraControl: true)

        tallyLock.lock()
        tallyHandle = th
        tallyLock.unlock()
        activeTallyIp = cleanIp
        activeTallyPort = port

        syncIntercomState()
        startTallyPollTimer()

        // Immediately register camera_id & video profile with Studio / LanVid Monitor so Tally & Intercom bind instantly!
        sendLocalConfigSyncToStudio()
        initialRegisterTask?.cancel()
        initialRegisterTask = Task { [weak self] in
            try? await Task.sleep(nanoseconds: 450_000_000)
            guard !Task.isCancelled, let self, (self.isStreaming || self.isIntercomActive), !self.isDemoMode else { return }
            self.sendLocalConfigSyncToStudio()
        }
        return true
    }

    private func configureIntercomHandle(_ h: OpaquePointer) {
        lv_intercom_set_voice_profile(
            h,
            Int32(intercomBitrateKbps * 1000),
            Int32(intercomFrameMs),
            intercomInbandFec ? 1 : 0,
            intercomDtx ? 1 : 0
        )
        lv_tally_intercom_set_wifi_redundancy(h, intercomWifiRedundancy ? 1 : 0, 1500)
        lv_intercom_set_voice_dsp(
            h,
            micGain,
            intercomNrEnabled ? 1 : 0,
            Float(intercomNrIntensity),
            intercomSpeechClarity ? 1 : 0,
            0,
            -48.0
        )
    }

    private func attachControlAndIntercomCallbacks(to h: OpaquePointer, includeCameraControl: Bool) {
        let ctx = Unmanaged.passUnretained(self).toOpaque()
        if includeCameraControl {
            lv_camera_set_tally_callback(h, { statePtr, userData in
                guard let statePtr, let userData else { return }
                let st = statePtr.pointee
                let engine = Unmanaged<CameraEngine>.fromOpaque(userData).takeUnretainedValue()
                let nextTally = ProTallyState(rawValue: Int(st.tally_state)) ?? .standby
                let nextRec = (st.flags & 0x01) != 0
                let lbl = withUnsafePointer(to: st.camera_label) { ptr in
                    ptr.withMemoryRebound(to: CChar.self, capacity: 24) { String(cString: $0) }
                }
                Task { @MainActor in
                    engine.intercomDeskConfirmed = true
                    let nowNs = DispatchTime.now().uptimeNanoseconds
                    engine.tallySrcStudio5022 = TallySourceReg(state: nextTally, lastRxMonoNs: nowNs)
                    let arbitrated = engine.resolveArbitratedTally(nowNs: nowNs)
                    if engine.tallyState != arbitrated { engine.tallyState = arbitrated }
                    if engine.remoteRec != nextRec { engine.remoteRec = nextRec }
                    if !lbl.isEmpty && engine.assignedCamTag.isEmpty {
                        engine.cameraLabel = lbl
                    }
                }
            }, ctx)
        } else {
            lv_camera_set_tally_callback(h, { statePtr, userData in
                guard let statePtr, let userData else { return }
                let st = statePtr.pointee
                let engine = Unmanaged<CameraEngine>.fromOpaque(userData).takeUnretainedValue()
                let nextTally = ProTallyState(rawValue: Int(st.tally_state)) ?? .standby
                let nextRec = (st.flags & 0x01) != 0
                let lbl = withUnsafePointer(to: st.camera_label) { ptr in
                    ptr.withMemoryRebound(to: CChar.self, capacity: 24) { String(cString: $0) }
                }
                Task { @MainActor in
                    engine.intercomDeskConfirmed = true
                    let nowNs = DispatchTime.now().uptimeNanoseconds
                    engine.tallySrcIntercom5024 = TallySourceReg(state: nextTally, lastRxMonoNs: nowNs)
                    let arbitrated = engine.resolveArbitratedTally(nowNs: nowNs)
                    if engine.tallyState != arbitrated { engine.tallyState = arbitrated }
                    if engine.remoteRec != nextRec { engine.remoteRec = nextRec }
                    if !lbl.isEmpty && engine.assignedCamTag.isEmpty {
                        engine.cameraLabel = lbl
                    }
                }
            }, ctx)
        }

        if includeCameraControl {
            lv_camera_set_control_callback(h, { ctrlPtr, userData in
                guard let ctrlPtr, let userData else { return }
                let ctrl = ctrlPtr.pointee
                let engine = Unmanaged<CameraEngine>.fromOpaque(userData).takeUnretainedValue()
                Task { @MainActor in
                    engine.applyRemoteStudioControl(ctrl)
                }
            }, ctx)
        }

        if includeCameraControl {
            lv_tally_intercom_set_video_config_sync_callback(h, { cfgPtr, userData in
                guard let cfgPtr, let userData else { return }
                let cfg = cfgPtr.pointee
                let engine = Unmanaged<CameraEngine>.fromOpaque(userData).takeUnretainedValue()
                Task { @MainActor in
                    engine.applyRemoteVideoConfigSync(cfg, fromIntercomDesk: false)
                }
            }, ctx)
        } else {
            lv_tally_intercom_set_video_config_sync_callback(h, { cfgPtr, userData in
                guard let cfgPtr, let userData else { return }
                let cfg = cfgPtr.pointee
                let engine = Unmanaged<CameraEngine>.fromOpaque(userData).takeUnretainedValue()
                Task { @MainActor in
                    engine.applyRemoteVideoConfigSync(cfg, fromIntercomDesk: true)
                }
            }, ctx)
        }

        lv_intercom_set_group_sync_callback(h, { gsPtr, userData in
            guard let gsPtr, let userData else { return }
            let gs = gsPtr.pointee
            let engine = Unmanaged<CameraEngine>.fromOpaque(userData).takeUnretainedValue()
            let assigned = gs.assigned_group_id
            let allowSw = (gs.flags & UInt8(LV_GROUP_SYNC_FLAG_ALLOW_SWITCH)) != 0
            let partyline = (gs.flags & UInt8(LV_GROUP_SYNC_FLAG_PARTYLINE)) != 0
            let count = min(Int(gs.group_count), Int(LV_MAX_INTERCOM_GROUPS))
            var parsed: [IsolatedIntercomGroup] = []
            withUnsafePointer(to: gs.groups) { tuplePtr in
                tuplePtr.withMemoryRebound(to: LV_IntercomGroupEntry.self, capacity: Int(LV_MAX_INTERCOM_GROUPS)) { arr in
                    for i in 0..<count {
                        let e = arr[i]
                        if e.id == 0 { continue }
                        let nm = withUnsafePointer(to: e.name) { np in
                            np.withMemoryRebound(to: CChar.self, capacity: 20) { String(cString: $0) }
                        }
                        parsed.append(IsolatedIntercomGroup(
                            id: e.id,
                            colorIdx: e.color_idx,
                            memberCount: e.member_count,
                            speakingCount: e.speaking_count,
                            name: nm.isEmpty ? "Group \(e.id)" : nm
                        ))
                    }
                }
            }
            Task { @MainActor in
                engine.intercomDeskConfirmed = true
                engine.assignedGroupId = assigned
                engine.allowGroupSwitch = allowSw
                engine.groupPartylineEnabled = partyline
                engine.intercomGroups = parsed
            }
        }, ctx)
    }

    @discardableResult
    private func ensureDedicatedIntercomLink(ip: String, port: Int, forceReconnect: Bool = false) -> Bool {
        let cleanIp = ip.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !cleanIp.isEmpty else { return false }

        tallyLock.lock()
        let existing = intercomHandle
        tallyLock.unlock()

        if existing != nil && !forceReconnect && activeIntercomIp == cleanIp && activeIntercomPort == port {
            syncIntercomState()
            if tallyPollTimer == nil { startTallyPollTimer() }
            return true
        }

        teardownDedicatedIntercomLink()

        let ih = cleanIp.withCString { ipC in
            cameraLabel.withCString { lblC in
                lv_tally_intercom_create_camera(ipC, UInt16(clamping: port), cameraId, lblC)
            }
        }
        guard let ih else {
            activeIntercomIp = ""
            activeIntercomPort = 0
            return false
        }

        configureIntercomHandle(ih)
        attachControlAndIntercomCallbacks(to: ih, includeCameraControl: false)

        tallyLock.lock()
        intercomHandle = ih
        tallyLock.unlock()
        activeIntercomIp = cleanIp
        activeIntercomPort = port
        intercomDeskConfirmed = false
        prevIntercomTxBytes = 0
        prevIntercomRxBytes = 0
        prevIntercomRateTime = CACurrentMediaTime()

        syncIntercomState()
        startTallyPollTimer()
        return true
    }

    private func teardownDedicatedIntercomLink() {
        tallyLock.lock()
        let oldIc = intercomHandle
        intercomHandle = nil
        tallyLock.unlock()
        if let oldIc {
            lv_camera_set_tally_callback(oldIc, nil, nil)
            lv_tally_intercom_set_video_config_sync_callback(oldIc, nil, nil)
            lv_intercom_set_group_sync_callback(oldIc, nil, nil)
            lv_tally_intercom_destroy(oldIc)
        }
        activeIntercomIp = ""
        activeIntercomPort = 0
    }

    private func reconnectIntercomEndpoint() {
        guard isIntercomActive && !isDemoMode else { return }
        if isIntercomSplitFromTally {
            _ = ensureDedicatedIntercomLink(ip: effectiveIntercomIp, port: effectiveIntercomPort, forceReconnect: true)
            if !isStreaming {
                statusText = tr("Інтерком → ", "Intercom → ") + "\(effectiveIntercomIp):\(effectiveIntercomPort)"
            }
        } else {
            teardownDedicatedIntercomLink()
            let cleanIp = resolveCleanStudioIp()
            if !cleanIp.isEmpty {
                _ = ensureStudioControlLink(ip: cleanIp, port: tallyPort, forceReconnect: true)
                if !isStreaming {
                    statusText = tr("Інтерком → ", "Intercom → ") + "\(cleanIp):\(tallyPort)"
                }
            }
        }
        syncIntercomState()
    }

    private func teardownStudioControlLinkIfUnused() {
        guard !isStreaming && (!isIntercomActive || isIntercomSplitFromTally) else { return }
        configSyncDebounceTask?.cancel()
        configSyncDebounceTask = nil
        initialRegisterTask?.cancel()
        initialRegisterTask = nil
        lastRemoteConfigSyncRev = 0

        tallyLock.lock()
        let oldTally = tallyHandle
        tallyHandle = nil
        let stillHasIntercom = (intercomHandle != nil)
        if !stillHasIntercom {
            isMicTalkOpen = false
            isIfbListenOpen = false
        }
        tallyLock.unlock()

        if !stillHasIntercom {
            tallyPollTimer?.cancel()
            tallyPollTimer = nil
        }
        if let t = oldTally {
            lv_camera_set_tally_callback(t, nil, nil)
            lv_camera_set_control_callback(t, nil, nil)
            lv_tally_intercom_set_video_config_sync_callback(t, nil, nil)
            lv_intercom_set_group_sync_callback(t, nil, nil)
            lv_tally_intercom_destroy(t)
        }
        activeTallyIp = ""
        activeTallyPort = 0

        if !isDemoMode {
            tallyState = .standby
            remoteRec = false
            if !stillHasIntercom {
                directorSpeaking = false
                duckingGain = 1.0
            }
        }
    }

    private func updateIdleTimerAndTelemetry() {
        let keepTelemetry = isStreaming || isIntercomActive || isDemoMode
        let keepScreenAwake = keepTelemetry || isPreviewActive || (ullcCamServerHandle != nil)
        UIApplication.shared.isIdleTimerDisabled = keepScreenAwake
        if keepTelemetry {
            if tickTimer == nil {
                startTelemetryTimer()
            }
        } else {
            tickTimer?.invalidate()
            tickTimer = nil
        }
    }

    private func resolveCleanStudioIp() -> String {
        var cleanIp = destIp.trimmingCharacters(in: .whitespacesAndNewlines)
        let currentGone = currentDestinationIsGone(browser.studios, cleanIp: cleanIp)
        if let discovered = browser.studios.first,
           (cleanIp.isEmpty || Self.isDocumentationPlaceholderIp(cleanIp) || (!userManuallyPickedIp && currentGone)) {
            isAutoUpdatingDestIp = true
            defer { isAutoUpdatingDestIp = false }
            cleanIp = discovered.host
            destIp = discovered.host
            videoPort = Int(discovered.videoPort)
            tallyPort = Int(discovered.tallyPort)
            extraVideoDestinations.removeAll { $0.host == discovered.host && $0.port == discovered.videoPort }
        } else if cleanIp != destIp {
            isAutoUpdatingDestIp = true
            destIp = cleanIp
            isAutoUpdatingDestIp = false
        }
        return cleanIp
    }

    // MARK: - Independent Duplex Intercom Lifecycle (works WITH or WITHOUT video stream!)

    func toggleIntercom() {
        selectionFeedback.selectionChanged()
        if isDemoMode {
            if isIntercomActive {
                isIntercomActive = false
                if latchActive { latchActive = false }
                if pttActive { pttActive = false }
                showTouchToast(tr("Інтерком вимкнено", "Intercom OFF"), icon: "speaker.slash")
            } else {
                isIntercomActive = true
                showTouchToast(tr("Інтерком увімкнено", "Intercom ON"), icon: "headphones")
            }
            return
        }
        if isIntercomActive {
            stopIntercom()
        } else {
            startIntercom()
        }
    }

    func startIntercom(activatePtt: Bool = false, activateLatch: Bool = false, forceIfbOn: Bool = false) {
        if isDemoMode {
            isIntercomActive = true
            if forceIfbOn { ifbEnabled = true }
            if activateLatch { latchActive = true }
            else if activatePtt { pttActive = true }
            showTouchToast(tr("Інтерком увімкнено", "Intercom ON"), icon: "headphones")
            return
        }

        let aStatus = AVCaptureDevice.authorizationStatus(for: .audio)
        if aStatus == .notDetermined {
            AVCaptureDevice.requestAccess(for: .audio) { [weak self] _ in
                Task { @MainActor in
                    self?.startIntercomAuthorized(activatePtt: activatePtt, activateLatch: activateLatch, forceIfbOn: forceIfbOn)
                }
            }
            return
        }
        startIntercomAuthorized(activatePtt: activatePtt, activateLatch: activateLatch, forceIfbOn: forceIfbOn)
    }

    private func startIntercomAuthorized(activatePtt: Bool = false, activateLatch: Bool = false, forceIfbOn: Bool = false) {
        let targetIp: String
        let targetPort: Int
        let splitMode: Bool
        if isIntercomSplitFromTally {
            targetIp = effectiveIntercomIp
            targetPort = effectiveIntercomPort
            splitMode = true
        } else {
            targetIp = resolveCleanStudioIp()
            targetPort = tallyPort
            splitMode = false
        }
        guard !targetIp.isEmpty else {
            statusText = tr("Вкажіть IP-адресу приймача інтеркому", "Enter Intercom receiver IP address")
            showTouchToast(tr("Вкажіть IP інтеркому", "Enter Intercom IP"), icon: "network")
            return
        }

        isIntercomActive = true
        if forceIfbOn { ifbEnabled = true }
        if activateLatch {
            latchActive = true
        } else if activatePtt {
            pttActive = true
        }

        let ok: Bool
        if splitMode {
            ok = ensureDedicatedIntercomLink(ip: targetIp, port: targetPort)
        } else {
            teardownDedicatedIntercomLink()
            ok = ensureStudioControlLink(ip: targetIp, port: targetPort)
        }
        if !ok {
            isIntercomActive = false
            if latchActive { latchActive = false }
            if pttActive { pttActive = false }
            statusText = tr("Помилка запуску інтеркому", "Failed to start intercom")
            return
        }

        intercomAudio.start()
        syncIntercomState()
        updateIdleTimerAndTelemetry()

        if !isStreaming {
            streamStartWallTime = CACurrentMediaTime()
            statusText = tr("Інтерком → ", "Intercom → ") + "\(targetIp):\(targetPort)"
        }
        let micDenied = AVCaptureDevice.authorizationStatus(for: .audio) == .denied
            || AVCaptureDevice.authorizationStatus(for: .audio) == .restricted
        showTouchToast(
            micDenied
                ? tr("Інтерком: лише прослуховування", "Intercom: Listen Only (No Mic)")
                : tr("Інтерком увімкнено", "Intercom ON"),
            icon: "headphones"
        )
    }

    func stopIntercom(silent: Bool = false) {
        let wasActive = isIntercomActive
        isIntercomActive = false
        intercomDeskConfirmed = false
        chimeActive = false
        assignedGroupId = 0
        intercomGroups = []
        intercomStats = IntercomVoiceStats(bitrateKbps: intercomBitrateKbps, frameMs: intercomFrameMs)
        if latchActive { latchActive = false }
        if pttActive { pttActive = false }
        intercomAudio.stop()
        teardownDedicatedIntercomLink()
        syncIntercomState()
        teardownStudioControlLinkIfUnused()
        if !isStreaming {
            tallyPollTimer?.cancel()
            tallyPollTimer = nil
        }
        updateIdleTimerAndTelemetry()

        if !isStreaming && !isDemoMode {
            statusText = tr("Готово • Інтерком вимкнено", "Ready • Intercom off")
        }
        if wasActive && !silent {
            showTouchToast(tr("Інтерком вимкнено", "Intercom OFF"), icon: "speaker.slash")
        }
    }

    func applyIntercomVoiceConfig() {
        intercomAudio.setSpeakerOutput(intercomSpeakerOut)
        tallyLock.lock()
        if let th = tallyHandle { configureIntercomHandle(th) }
        if let ih = intercomHandle { configureIntercomHandle(ih) }
        tallyLock.unlock()
    }

    func joinIntercomGroup(_ groupId: UInt8) {
        if isDemoMode {
            assignedGroupId = groupId
            lightImpact.impactOccurred()
            let nm = intercomGroups.first(where: { $0.id == groupId })?.name ?? tr("Без групи", "No Group")
            showTouchToast(tr("Група: ", "Group: ") + nm, icon: "person.2.fill")
            return
        }
        guard allowGroupSwitch else {
            showTouchToast(tr("Групу призначає режисер", "Group assigned by Director"), icon: "lock.fill")
            return
        }
        tallyLock.lock()
        if let vh = intercomHandle ?? tallyHandle {
            _ = lv_intercom_request_group_join(vh, groupId)
        }
        tallyLock.unlock()
        assignedGroupId = groupId
        lightImpact.impactOccurred()
        let nm = intercomGroups.first(where: { $0.id == groupId })?.name ?? tr("Без групи", "No Group")
        showTouchToast(tr("Група: ", "Group: ") + nm, icon: "person.2.fill")
    }

    func triggerCallChime() {
        if isDemoMode {
            chimeActive = true
            mediumImpact.impactOccurred()
            showTouchToast(tr("Сигнал виклику надіслано", "Call alert chime sent"), icon: "bell.fill")
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.35) { [weak self] in
                self?.chimeActive = false
            }
            return
        }
        if !isIntercomActive {
            startIntercom()
        }
        tallyLock.lock()
        if let vh = intercomHandle ?? tallyHandle {
            lv_intercom_trigger_call_chime(vh)
        }
        tallyLock.unlock()
        chimeActive = true
        mediumImpact.impactOccurred()
        showTouchToast(tr("Сигнал виклику надіслано", "Call alert chime sent"), icon: "bell.fill")
    }

    func toggleIntercomSpeaker() {
        intercomSpeakerOut.toggle()
        selectionFeedback.selectionChanged()
        showTouchToast(
            intercomSpeakerOut
                ? tr("Вивід: Гучномовець", "Output: Loudspeaker")
                : tr("Вивід: Слухавка / Гарнітура", "Output: Earpiece / Headset"),
            icon: intercomSpeakerOut ? "speaker.wave.2.fill" : "ear.fill"
        )
    }

    func setPttHeld(_ held: Bool) {
        if held && !isIntercomActive {
            startIntercom(activatePtt: true)
            return
        }
        if pttActive != held {
            pttActive = held
            if held { mediumImpact.impactOccurred() } else { lightImpact.impactOccurred() }
        }
    }

    func togglePtt() {
        lightImpact.impactOccurred()
        if !isIntercomActive {
            startIntercom(activatePtt: true)
            return
        }
        if latchActive {
            latchActive = false
        } else {
            pttActive.toggle()
        }
    }

    func toggleLatch() {
        lightImpact.impactOccurred()
        if !isIntercomActive {
            startIntercom(activateLatch: true)
            return
        }
        latchActive.toggle()
    }

    func toggleIfb() {
        lightImpact.impactOccurred()
        if !isIntercomActive {
            startIntercom(forceIfbOn: true)
            return
        }
        ifbEnabled.toggle()
    }

    // MARK: - Live Video Streaming (independent of Intercom!)

    func startLiveStreaming() {
        if duoMode != .duoCompanion {
            let vStatus = AVCaptureDevice.authorizationStatus(for: .video)
            if vStatus == .notDetermined {
                AVCaptureDevice.requestAccess(for: .video) { [weak self] granted in
                    Task { @MainActor in
                        guard let self else { return }
                        if granted {
                            self.startLiveStreaming()
                        } else {
                            self.statusText = tr("Надайте доступ до камери в Налаштуваннях", "Enable Camera access in Settings")
                        }
                    }
                }
                return
            } else if vStatus == .denied || vStatus == .restricted {
                statusText = tr("Доступ до камери заборонено", "Camera access denied")
                return
            }
        }
        startLiveStreamingAuthorized()
    }

    // MARK: - Gate M6 Standby LVSP / Bonjour `_lanvid._tcp` Camera Control Server

    func ensureUllcCamServerStarted() {
        ullcTxLock.lock()
        let existing = ullcCamServerHandle
        ullcTxLock.unlock()
        if existing != nil { return }

        let friendlyName = "\(cameraLabel) (\(UIDevice.current.name))"
        let srv = cameraUuid.withCString { uuidC in
            friendlyName.withCString { nameC in
                "ullc12.2,hevc,h264".withCString { codecsC in
                    lv_ullc_cam_server_create(uuidC, nameC, codecsC, UInt16(LV_DEFAULT_LVSP_CTRL_PORT))
                }
            }
        }
        guard let srv else { return }

        let ctx = Unmanaged.passUnretained(self).toOpaque()
        lv_ullc_cam_server_set_callbacks(
            srv,
            { cmdPtr, ackPtr, userData -> Int32 in
                guard let cmdPtr, let ackPtr, let userData else { return -1 }
                let engine = Unmanaged<CameraEngine>.fromOpaque(userData).takeUnretainedValue()
                return engine.handleLvspStartOnServerThread(cmd: cmdPtr.pointee, outAck: ackPtr)
            },
            { cmdPtr, userData in
                guard let cmdPtr, let userData else { return }
                let rcmd = cmdPtr.pointee
                let engine = Unmanaged<CameraEngine>.fromOpaque(userData).takeUnretainedValue()
                engine.handleLvspReconfigOnServerThread(cmd: rcmd)
            },
            { cmdPtr, userData in
                guard let userData else { return }
                let scmd = cmdPtr?.pointee ?? LV_UllcStopCmd()
                let engine = Unmanaged<CameraEngine>.fromOpaque(userData).takeUnretainedValue()
                Task { @MainActor in
                    engine.handleLvspStopOnMain(cmd: scmd)
                }
            },
            ctx
        )
        lv_ullc_cam_server_set_camera_ctrl_callback(
            srv,
            { cmdPtr, userData in
                guard let cmdPtr, let userData else { return }
                let ccmd = cmdPtr.pointee
                let engine = Unmanaged<CameraEngine>.fromOpaque(userData).takeUnretainedValue()
                Task { @MainActor in
                    engine.handleLvspCameraCtrlOnMain(cmd: ccmd)
                }
            },
            ctx
        )
        lv_ullc_cam_server_set_color_ctrl_callback(
            srv,
            { cmdPtr, userData in
                guard let cmdPtr, let userData else { return }
                let ccmd = cmdPtr.pointee
                let engine = Unmanaged<CameraEngine>.fromOpaque(userData).takeUnretainedValue()
                Task { @MainActor in
                    engine.handleLvspColorCtrlOnMain(cmd: ccmd)
                }
            },
            ctx
        )

        ullcTxLock.lock()
        ullcCamServerHandle = srv
        ullcTxLock.unlock()
    }

    private nonisolated func handleLvspStartOnServerThread(
        cmd: LV_UllcStartCmd,
        outAck: UnsafeMutablePointer<LV_UllcStartAck>
    ) -> Int32 {
        let rxIp = withUnsafePointer(to: cmd.rx_ipv4) {
            $0.withMemoryRebound(to: CChar.self, capacity: 48) { String(cString: $0) }
        }.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !rxIp.isEmpty, cmd.rx_udp_port > 0 else { return -1 }

        let targetW: UInt32 = (cmd.width > 0 && cmd.width <= 1280) ? 1280 : 1920
        let targetH: UInt32 = (targetW <= 1280) ? 720 : 1080
        ullcTxLock.lock()
        let savedLocFps = ullcLocalFps
        ullcTxLock.unlock()
        let targetFpsU32: UInt32 = (cmd.fps >= 15 && cmd.fps <= 60) ? cmd.fps : savedLocFps
        let onAirKbps: UInt32 = cmd.on_air_kbps >= 3000 ? cmd.on_air_kbps : 40_000
        let previewKbps: UInt32 = cmd.preview_kbps >= 2000 ? cmd.preview_kbps : 12_000
        let autoTally: UInt8 = (cmd.auto_tally_bitrate != 0) ? 1 : 0
        let initOnAir: UInt8 = (cmd.initial_tally == 1) ? 0 : 1
        let effStreamId: UInt16 = (cmd.stream_id != 0) ? cmd.stream_id : ullcStreamId
        let nsTherm = ProcessInfo.processInfo.thermalState.rawValue

        var ctrlPort: UInt16 = 0
        var epochNow: UInt8 = 1
        var halUs: UInt32 = 11_400

        ullcTxLock.lock()
        if let oldTx = ullcTxHandle {
            lv_ios_ullc_tx_stop(oldTx)
            lv_ios_ullc_tx_destroy(oldTx)
            ullcTxHandle = nil
        }
        if let oldAud = ullcAudioSenderHandle {
            lv_sender_stop(oldAud)
            lv_sender_destroy(oldAud)
            ullcAudioSenderHandle = nil
        }

        var startedOk = false
        if let newTx = lv_ios_ullc_tx_create() {
            var tcfg = LV_IosUllcTxConfig()
            lv_ios_ullc_tx_config_default(&tcfg)
            let ipBytes = Array(rxIp.utf8.prefix(63))
            withUnsafeMutableBytes(of: &tcfg.dst_ip) { raw in
                raw.initializeMemory(as: UInt8.self, repeating: 0)
                for (i, b) in ipBytes.enumerated() { raw[i] = b }
            }
            tcfg.dst_port = cmd.rx_udp_port
            tcfg.stream_id = effStreamId
            tcfg.width = targetW
            tcfg.height = targetH
            tcfg.target_fps = UInt16(targetFpsU32)
            tcfg.on_air_kbps = onAirKbps
            tcfg.preview_kbps = previewKbps
            tcfg.auto_tally_bitrate = autoTally
            tcfg.initial_tally_on_air = initOnAir
            tcfg.initial_epoch_id = 1
            tcfg.enable_core_motion = 1
            tcfg.audit_slot_hash = 0
            if lv_ios_ullc_tx_start(newTx, &tcfg) == LV_OK.rawValue {
                lv_ios_ullc_tx_set_thermal_state(newTx, Int32(nsTherm))
                ctrlPort = lv_ios_ullc_tx_canonical_ctrl_port(newTx)
                var ust = LV_IosUllcTxStats()
                if lv_ios_ullc_tx_get_stats(newTx, &ust) == LV_OK.rawValue {
                    epochNow = ust.active_epoch_id
                    if ust.t_hal_p50_ms > 1.0 {
                        halUs = UInt32((ust.t_hal_p50_ms * 1000.0).rounded())
                    }
                }
                ullcTxHandle = newTx
                startedOk = true
            } else {
                lv_ios_ullc_tx_destroy(newTx)
            }
        }

        if startedOk && cmd.rx_audio_port > 0, let aud = lv_sender_create() {
            var acfg = LV_SenderConfig()
            lv_sdk_sender_config_default(&acfg)
            let ipBytes = Array(rxIp.utf8.prefix(63))
            withUnsafeMutableBytes(of: &acfg.dest_ip) { raw in
                raw.initializeMemory(as: UInt8.self, repeating: 0)
                for (i, b) in ipBytes.enumerated() { raw[i] = b }
            }
            acfg.dest_port = cmd.rx_audio_port
            acfg.width = Int32(targetW)
            acfg.height = Int32(targetH)
            acfg.fps = 60.0
            acfg.codec = CineCodec.hevc.lvCodecValue
            acfg.bitrate_kbps = 8000
            if lv_sdk_sender_start(aud, &acfg) == LV_OK.rawValue {
                ullcAudioSenderHandle = aud
            } else {
                lv_sender_destroy(aud)
            }
        }
        ullcTxLock.unlock()

        guard startedOk else { return -5 }

        outAck.pointee.status = 0
        outAck.pointee.stream_id = effStreamId
        outAck.pointee.canonical_ctrl_port = ctrlPort
        outAck.pointee.epoch_id = epochNow
        outAck.pointee.thermal_level = UInt8(clamping: nsTherm >= 2 ? 3 : nsTherm)
        outAck.pointee.sensor_fps_x10 = UInt16(targetFpsU32 * 10)
        outAck.pointee.t_hal_p50_us = halUs

        Task { @MainActor [weak self] in
            self?.completeLvspStartOnMain(
                rxIp: rxIp,
                rxUdpPort: Int(cmd.rx_udp_port),
                rxAudioPort: Int(cmd.rx_audio_port),
                rxIntercomPort: Int(cmd.rx_intercom_port),
                width: Int(targetW),
                targetFps: Int(targetFpsU32),
                onAirKbps: onAirKbps,
                autoTally: autoTally != 0,
                initialTally: cmd.initial_tally
            )
        }
        return 0
    }

    private func completeLvspStartOnMain(
        rxIp: String,
        rxUdpPort: Int,
        rxAudioPort: Int,
        rxIntercomPort: Int,
        width: Int,
        targetFps: Int,
        onAirKbps: UInt32,
        autoTally: Bool,
        initialTally: UInt8
    ) {
        // Stop any legacy H.264/HEVC sender without touching the freshly started `ullcTxHandle`
        senderGeneration &+= 1
        senderLock.lock()
        let oldLegacy = senderHandle
        senderHandle = nil
        senderLock.unlock()
        if let s = oldLegacy {
            senderLifecycleQueue.async {
                lv_sender_stop(s)
                lv_sender_destroy(s)
            }
        }

        isDemoMode = false
        isApplyingRemoteSync = true
        if duoMode.isMultiCam {
            duoMode = .singleHUD
        }
        destIp = rxIp
        videoPort = rxUdpPort
        if rxIntercomPort > 0 {
            tallyPort = rxIntercomPort
        }
        codec = .ullc
        resolution = (width <= 1280) ? .hd720 : .fhd1080
        fps = max(15, min(60, targetFps))
        bitrateMbps = Double(onAirKbps) / 1000.0
        ullcBitrateProfile = UllcBitrateProfile.closest(toKbps: onAirKbps, autoTally: autoTally)
        tallyState = (initialTally == 1) ? .preview : .program
        isApplyingRemoteSync = false

        browser.pauseForStreaming(keepDuoListener: duoMode != .singleHUD)
        if duoMode != .duoCompanion {
            configureAndStartCapture(reuseIfMatching: false)
        }
        activeStreamIp = rxIp
        activeVideoPort = rxUdpPort
        streamStartWallTime = CACurrentMediaTime()
        isStreaming = true
        statusText = "\(resolution.rawValue) \(fps)p ULLC → \(rxIp):\(rxUdpPort)"
        let ctlPort = rxIntercomPort > 0 ? rxIntercomPort : tallyPort
        _ = ensureStudioControlLink(ip: rxIp, port: ctlPort)
        if rxAudioPort > 0 {
            intercomAudio.ensureStarted()
        }
        updateIdleTimerAndTelemetry()
        showTouchToast("ULLC v12.2 → \(rxIp):\(rxUdpPort)", icon: "bolt.horizontal.circle.fill")
    }

    private nonisolated func handleLvspReconfigOnServerThread(cmd: LV_UllcReconfigCmd) {
        let w: UInt32 = (cmd.width == 0) ? 0 : ((cmd.width <= 1280) ? 1280 : 1920)
        let h: UInt32 = (cmd.width == 0 && cmd.height == 0) ? 0 : ((w == 1280 || (cmd.height > 0 && cmd.height <= 720)) ? 720 : 1080)
        let onAir: UInt32 = cmd.on_air_kbps >= 3000 ? cmd.on_air_kbps : 0
        let prev: UInt32 = cmd.preview_kbps >= 2000 ? cmd.preview_kbps : 0
        let autoB: Int32 = (cmd.auto_tally_bitrate != 0) ? 1 : 0
        let reqFps: UInt32 = (cmd.fps >= 15 && cmd.fps <= 60) ? cmd.fps : 0
        ullcTxLock.lock()
        let effFps: UInt32 = (reqFps > 0) ? reqFps : ullcLocalFps
        if let utx = ullcTxHandle {
            _ = lv_ios_ullc_tx_reconfigure_ex(utx, onAir, prev, autoB, w, h, effFps)
        }
        ullcTxLock.unlock()

        Task { @MainActor [weak self] in
            guard let self else { return }
            self.isApplyingRemoteSync = true
            let wantRes: CineResolution = (w == 0) ? self.resolution : ((w <= 1280) ? .hd720 : .fhd1080)
            let wantFps: Int = Int(effFps)
            let captureChanged = (self.resolution != wantRes) || (self.fps != wantFps)
            self.resolution = wantRes
            self.fps = wantFps
            if onAir >= 3000 {
                self.bitrateMbps = Double(onAir) / 1000.0
                self.ullcBitrateProfile = UllcBitrateProfile.closest(toKbps: onAir, autoTally: autoB != 0)
            }
            self.isApplyingRemoteSync = false
            if captureChanged && self.duoMode != .duoCompanion {
                self.configureAndStartCapture(reuseIfMatching: false)
            }
            self.broadcastCurrentUllcEpochInfo()
        }
    }

    private func handleLvspStopOnMain(cmd: LV_UllcStopCmd) {
        _ = cmd
        guard isStreaming, codec == .ullc else { return }
        stopStreaming(keepPreview: true)
        showTouchToast(tr("ULLC зупинено студією", "ULLC stopped by Studio"), icon: "stop.circle")
    }

    private func broadcastCurrentUllcEpochInfo() {
        var ust = LV_IosUllcTxStats()
        var srv: OpaquePointer?
        var got = false
        ullcTxLock.lock()
        if let utx = ullcTxHandle {
            got = (lv_ios_ullc_tx_get_stats(utx, &ust) == LV_OK.rawValue)
        }
        srv = ullcCamServerHandle
        ullcTxLock.unlock()
        guard let srv else { return }

        var ep = LV_UllcEpochInfo()
        ep.stream_id = ullcStreamId
        ep.epoch_id = got ? ust.active_epoch_id : telemetry.ullcEpochId
        ep.thermal_level = got ? (ust.thermal_state >= 2 ? 3 : ust.thermal_state) : 0
        ep.width = got ? ust.active_width : UInt32(resolution == .hd720 ? 1280 : 1920)
        ep.height = got ? ust.active_height : UInt32(resolution == .hd720 ? 720 : 1080)
        ep.fx_q4 = 1430 * 16
        ep.fy_q4 = 1430 * 16
        ep.sensor_fps_x10 = UInt16(clamping: Int(((got && ust.sensor_fps > 1.0 ? ust.sensor_fps : 60.0) * 10.0).rounded()))
        let rawBat = UIDevice.current.batteryLevel
        if rawBat >= 0 {
            let pct = max(0, min(100, Int((rawBat * 100.0).rounded())))
            let bState = UIDevice.current.batteryState
            let charging = (bState == .charging || bState == .full)
            ep.reserved = lv_ullc_pack_battery(Int32(pct), charging ? 1 : 0)
        }
        ep.t_hal_p50_us = UInt32(clamping: Int(((got && ust.t_hal_p50_ms > 0.5 ? ust.t_hal_p50_ms : 11.4) * 1000.0).rounded()))
        ep.tx_frames_sent = got ? ust.frames_encoded : 0
        let tVal: UInt8 = isStreaming ? (tallyState == .program ? 2 : 1) : 0
        let snapRole = studioMatchRole
        let snapSeq = lastAppliedColorCtrlSeq
        sessionQueue.async { [weak self] in
            guard let self else { return }
            self.ullcTxLock.lock()
            let srvNow = self.ullcCamServerHandle
            self.ullcTxLock.unlock()
            if let srvNow {
                self.updateServerPhysColorTelemetry(
                    srv: srvNow,
                    devOverride: self.primaryDevice,
                    roleOverride: snapRole,
                    seq: snapSeq,
                    broadcastNow: false
                )
            }
        }
        lv_ullc_cam_server_update_state(srv, tVal, &ep)
        if isStreaming && codec == .ullc {
            _ = lv_ullc_cam_server_broadcast_epoch_info(srv, &ep)
        }
    }

    private func stopVideoSenderOnly() {
        senderGeneration &+= 1
        senderLock.lock()
        let oldSender = senderHandle
        senderHandle = nil
        senderLock.unlock()
        if let s = oldSender {
            senderLifecycleQueue.async {
                lv_sender_stop(s)
                lv_sender_destroy(s)
            }
        }

        ullcTxLock.lock()
        let oldUllc = ullcTxHandle
        let oldUllcAud = ullcAudioSenderHandle
        ullcTxHandle = nil
        ullcAudioSenderHandle = nil
        ullcTxLock.unlock()
        if let utx = oldUllc {
            lv_ios_ullc_tx_stop(utx)
            lv_ios_ullc_tx_destroy(utx)
        }
        if let uaud = oldUllcAud {
            senderLifecycleQueue.async {
                lv_sender_stop(uaud)
                lv_sender_destroy(uaud)
            }
        }
    }

    private func startLiveStreamingAuthorized() {
        stopVideoSenderOnly()
        isDemoMode = false
        lastRemoteConfigSyncRev = 0

        let cleanIp = resolveCleanStudioIp()
        guard !cleanIp.isEmpty else {
            statusText = tr("Вкажіть IP-адресу LanVid Studio", "Enter LanVid Studio IP address")
            return
        }

        if codec == .ullc {
            if duoMode.isMultiCam {
                duoMode = .singleHUD
            }
            if resolution == .uhd4k {
                resolution = .fhd1080
            }
            if ![24, 25, 30, 50, 60].contains(fps) {
                fps = 60
            }
            let targetPort = (videoPort == 5006) ? 51220 : videoPort
            if videoPort != targetPort { videoPort = targetPort }

            guard let utx = lv_ios_ullc_tx_create() else {
                statusText = tr("Не вдалося ініціалізувати Metal ULLC v12.2", "Failed to initialize Metal ULLC v12.2")
                return
            }
            var ucfg = LV_IosUllcTxConfig()
            lv_ios_ullc_tx_config_default(&ucfg)
            let ipBytes = Array(cleanIp.utf8.prefix(63))
            withUnsafeMutableBytes(of: &ucfg.dst_ip) { raw in
                raw.initializeMemory(as: UInt8.self, repeating: 0)
                for (i, b) in ipBytes.enumerated() { raw[i] = b }
            }
            ucfg.dst_port = UInt16(clamping: targetPort)
            ucfg.stream_id = ullcStreamId
            ucfg.width = UInt32(resolution == .hd720 ? 1280 : 1920)
            ucfg.height = UInt32(resolution == .hd720 ? 720 : 1080)
            ucfg.target_fps = UInt16(max(15, min(60, fps)))
            ucfg.on_air_kbps = ullcBitrateProfile.onAirKbps
            ucfg.preview_kbps = ullcBitrateProfile.previewKbps
            ucfg.auto_tally_bitrate = (ullcBitrateProfile == .autoTally) ? 1 : 0
            ucfg.initial_tally_on_air = (tallyState == .preview) ? 0 : 1
            ucfg.initial_epoch_id = 1
            ucfg.enable_core_motion = 1
            ucfg.audit_slot_hash = ullcAuditSlotHash ? 1 : 0

            let rc = lv_ios_ullc_tx_start(utx, &ucfg)
            guard rc == LV_OK.rawValue else {
                lv_ios_ullc_tx_destroy(utx)
                statusText = tr("Помилка запуску Metal ULLC (", "Metal ULLC start error (") + "\(rc))"
                return
            }
            lv_ios_ullc_tx_set_thermal_state(utx, Int32(ProcessInfo.processInfo.thermalState.rawValue))
            ullcTxLock.lock()
            ullcTxHandle = utx
            ullcTxLock.unlock()
            if tallyState == .standby {
                tallyState = .program
            }
        } else if let s = lv_sender_create() {
            var cfg = LV_SenderConfig()
            lv_sdk_sender_config_default(&cfg)
            let ipBytes = Array(cleanIp.utf8.prefix(63))
            withUnsafeMutableBytes(of: &cfg.dest_ip) { raw in
                raw.initializeMemory(as: UInt8.self, repeating: 0)
                for (i, b) in ipBytes.enumerated() { raw[i] = b }
            }
            cfg.dest_port = UInt16(clamping: videoPort)
            cfg.width = resolution.width
            cfg.height = resolution.height
            cfg.fps = Double(fps)
            cfg.codec = codec.lvCodecValue
            cfg.bitrate_kbps = UInt32(max(2000, Int(bitrateMbps * 1000.0)))
            cfg.fec_group_size = fecEnabled ? 6 : 0
            cfg.adaptive_quality = adaptiveQuality ? 1 : 0
            cfg.keyframe_interval = UInt32(max(48, fps * 2))

            lv_sender_set_pipeline_profile(s, UInt8(pipelineProfile.rawValue))
            let rc = lv_sdk_sender_start(s, &cfg)
            if rc == LV_OK.rawValue {
                senderLock.lock()
                senderHandle = s
                senderLock.unlock()
            } else {
                lv_sender_destroy(s)
                statusText = tr("Помилка запуску потоку (", "Stream start error (") + "\(rc))"
                return
            }
        } else {
            statusText = tr("Не вдалося ініціалізувати відеопотік", "Failed to initialize sender")
            return
        }

        // Pause active Wi-Fi discovery only after the video sender actually started (no leak on early error).
        browser.pauseForStreaming(keepDuoListener: duoMode != .singleHUD)

        if duoMode != .duoCompanion {
            configureAndStartCapture(reuseIfMatching: codec != .ullc)
        }
        activeStreamIp = cleanIp
        activeVideoPort = videoPort
        streamStartWallTime = CACurrentMediaTime()
        isStreaming = true
        syncExtraVideoDestinationsToSender()
        // Open :5022 Tally/Control link to primary Video Studio (independent of dedicated Intercom if split!)
        _ = ensureStudioControlLink(ip: cleanIp, port: tallyPort)
        broadcastCurrentUllcEpochInfo()
        updateIdleTimerAndTelemetry()
    }

    func reconnectIfEndpointChanged() {
        guard !isDemoMode else { return }
        let cleanIp = destIp.trimmingCharacters(in: .whitespacesAndNewlines)
        if cleanIp != destIp { destIp = cleanIp }
        guard !cleanIp.isEmpty else { return }

        let videoChanged = (cleanIp != activeStreamIp || videoPort != activeVideoPort)
        let tallyChanged = (cleanIp != activeTallyIp || tallyPort != activeTallyPort)

        if isStreaming && (videoChanged || tallyChanged) {
            startLiveStreamingAuthorized()
        }
        if isIntercomActive {
            let icIp = effectiveIntercomIp
            let icPort = effectiveIntercomPort
            let wantSplit = isIntercomSplitFromTally
            if wantSplit {
                if icIp != activeIntercomIp || icPort != activeIntercomPort {
                    reconnectIntercomEndpoint()
                }
            } else if activeIntercomPort != 0 || tallyChanged {
                reconnectIntercomEndpoint()
            }
        }
    }

    func stopStreaming(keepPreview: Bool = true) {
        stopVideoSenderOnly()
        if !keepPreview {
            isPreviewActive = false
            sessionQueue.async { [weak self] in
                guard let self else { return }
                if self.singleSession.isRunning { self.singleSession.stopRunning() }
                if let mc = self.multiCamSession, mc.isRunning { mc.stopRunning() }
            }
        }

        isStreaming = false
        if tallyState != .standby { tallyState = .standby }
        broadcastCurrentUllcEpochInfo()
        teardownStudioControlLinkIfUnused()
        updateIdleTimerAndTelemetry()
        browser.resumeAfterStreaming(localRole: duoRole, localLabel: cameraLabel, demoMode: isDemoMode, enableDuoListener: duoMode != .singleHUD)

        if !isDemoMode {
            if isIntercomActive {
                statusText = tr("Інтерком → ", "Intercom → ") + "\(effectiveIntercomIp):\(effectiveIntercomPort)"
            } else {
                statusText = tr("Ефір зупинено", "Stream stopped")
            }
        }
    }

    private func startTallyPollTimer() {
        tallyPollTimer?.cancel()
        lastPolledSpeaking = directorSpeaking
        lastPolledDuck = duckingGain
        let timer = DispatchSource.makeTimerSource(queue: tallyPollQueue)
        // Poll at 200 Hz (5 ms) for silky-smooth 20 ms Opus FEC/PLC & instant Tally/Group Sync
        timer.schedule(deadline: .now(), repeating: .milliseconds(5), leeway: .milliseconds(1))
        timer.setEventHandler { [weak self] in
            guard let self else { return }
            self.tallyLock.lock()
            var speaking = false
            var duck: Float = 1.0
            if let th = self.tallyHandle {
                lv_tally_intercom_poll(th)
            }
            if let ih = self.intercomHandle {
                lv_tally_intercom_poll(ih)
            }
            if let vh = self.intercomHandle ?? self.tallyHandle {
                speaking = (lv_tally_intercom_is_director_speaking(vh) != 0)
                duck = lv_tally_intercom_ducking_gain(vh)
            }
            self.tallyLock.unlock()

            // Only hop to MainActor when state ACTUALLY changes (avoids 50-100 Hz idle Task spam!)
            let speakingChanged = (speaking != self.lastPolledSpeaking)
            let duckChanged = (abs(duck - self.lastPolledDuck) > 0.02)
            if speakingChanged || duckChanged {
                self.lastPolledSpeaking = speaking
                self.lastPolledDuck = duck
                Task { @MainActor [weak self] in
                    guard let self else { return }
                    if speakingChanged { self.directorSpeaking = speaking }
                    if duckChanged { self.duckingGain = duck }
                }
            }
        }
        timer.resume()
        tallyPollTimer = timer
    }

    // MARK: - iPhone Duo Mode Switching & Companion Remote Control

    func setDuoMode(_ newMode: DuoMode) {
        if newMode.isMultiCam && codec == .ullc {
            codec = .hevc
            fps = 30
            showTouchToast(tr("MultiCam підтримує до 30 fps — перемкнено на HEVC", "MultiCam supports up to 30 fps — switched to HEVC"), icon: "rectangle.split.2x1")
        }
        duoMode = newMode
        if newMode == .duoCompanion {
            duoRole = .companion
        } else if duoRole == .companion {
            duoRole = .camA
        }
        if (isStreaming || isPreviewActive) && !isDemoMode {
            if newMode == .duoCompanion {
                sessionQueue.async { [weak self] in
                    guard let self else { return }
                    if self.singleSession.isRunning { self.singleSession.stopRunning() }
                    if let mc = self.multiCamSession, mc.isRunning { mc.stopRunning() }
                }
            } else {
                configureAndStartCapture()
            }
        }
        syncDuoStateToPeers()
    }

    func sendCompanionCommandToSelectedPeer() {
        guard let host = selectedDuoPeerHost ?? browser.duoPeers.first?.host else { return }
        browser.sendDuoPacket(
            to: host,
            role: duoRole,
            label: cameraLabel,
            tally: tallyState,
            timecode: telemetry.timecode,
            focus: focusPosition,
            iso: isoValue,
            shutter: shutterAngle,
            wb: wbKelvin,
            isCommand: true
        )
    }

    func syncDuoStateToPeers() {
        for peer in browser.duoPeers {
            browser.sendDuoPacket(
                to: peer.host,
                role: duoRole,
                label: cameraLabel,
                tally: tallyState,
                timecode: telemetry.timecode,
                focus: focusPosition,
                iso: isoValue,
                shutter: shutterAngle,
                wb: wbKelvin,
                isCommand: false
            )
        }
    }

    // MARK: - Manual Camera Deck Controls

    func rackFocus(to target: Float) {
        autoFocus = false
        focusPosition = target
        applyManualCameraControls()
        showTouchToast(String(format: "Rack Focus → %d%%", Int(target * 100)), icon: "scope")
        if duoMode == .duoCompanion { sendCompanionCommandToSelectedPeer() }
    }

    func selectLens(_ newLens: CineLens) {
        lens = newLens
        selectionFeedback.selectionChanged()

        if isDemoMode {
            zoomFactor = newLens.targetDisplayZoom
            showTouchToast(tr("Об'єктив: ", "Lens: ") + newLens.displayLabel, icon: "camera.aperture")
            return
        }

        let targetPick = Self.selectPhysicalDevice(for: newLens)
        if !duoMode.isMultiCam && (isStreaming || isPreviewActive) &&
            targetPick.lensKey == configuredLensKey && primaryDevice != nil {
            setDisplayZoom(newLens.targetDisplayZoom, animated: true, showOverlay: true)
            if !isApplyingRemoteSync { sendLocalConfigSyncToStudio() }
            return
        }

        zoomFactor = newLens.targetDisplayZoom
        showTouchToast(tr("Об'єктив: ", "Lens: ") + newLens.displayLabel, icon: "camera.aperture")
        let physicalCameraChanged = (targetPick.lensKey != configuredLensKey)
        if (isStreaming || isPreviewActive) && !duoMode.isMultiCam {
            configureAndStartCapture()
        }
        if physicalCameraChanged && codec == .ullc {
            var bumpedEpoch: UInt8 = 0
            ullcTxLock.lock()
            if let utx = ullcTxHandle, lv_ios_ullc_tx_is_running(utx) != 0 {
                bumpedEpoch = lv_ios_ullc_tx_bump_epoch_lens(
                    utx, 0.0, 0.0, 0.0, 0.0,
                    targetPick.lensKey == "front" ? 1 : 0
                )
            }
            ullcTxLock.unlock()
            if bumpedEpoch > 0 {
                telemetry.ullcEpochId = bumpedEpoch
                broadcastCurrentUllcEpochInfo()
            }
        }
        if !isApplyingRemoteSync { sendLocalConfigSyncToStudio() }
    }

    func applyManualCameraControls() {
        let snapAutoExp = autoExposure
        let snapShutter = shutterAngle
        let snapIso = isoValue
        let snapExpBias = exposureBias
        let snapAutoWB = autoWhiteBalance
        let snapKelvin = wbKelvin
        let snapTint = wbTint
        let snapAutoFoc = autoFocus
        let snapFocusPos = focusPosition
        let snapFps = fps
        let snapSecAuto = secondaryAutoExposure
        let snapSecBias = secondaryExposureBias

        sessionQueue.async { [weak self] in
            guard let self else { return }
            if let dev = self.primaryDevice {
                Self.applyExposureAndFocus(
                    to: dev,
                    fps: snapFps,
                    autoExp: snapAutoExp,
                    shutter: snapShutter,
                    iso: snapIso,
                    exposureBias: snapExpBias,
                    autoWB: snapAutoWB,
                    kelvin: snapKelvin,
                    tint: snapTint,
                    autoFoc: snapAutoFoc,
                    focusPos: snapFocusPos
                )
            }
            if let sec = self.secondaryDevice {
                do {
                    try sec.lockForConfiguration()
                    if snapSecAuto {
                        if sec.isExposureModeSupported(.continuousAutoExposure) {
                            sec.exposureMode = .continuousAutoExposure
                        }
                        let clampedBias = max(sec.minExposureTargetBias, min(sec.maxExposureTargetBias, snapSecBias))
                        sec.setExposureTargetBias(clampedBias, completionHandler: nil)
                    }
                    sec.unlockForConfiguration()
                } catch {}
            }
        }
        if duoMode == .duoCompanion {
            sendCompanionCommandToSelectedPeer()
        }
    }

    private nonisolated static func applyExposureAndFocus(
        to dev: AVCaptureDevice,
        fps: Int,
        autoExp: Bool,
        shutter: Int,
        iso: Float,
        exposureBias: Float,
        autoWB: Bool,
        kelvin: Float,
        tint: Float,
        autoFoc: Bool,
        focusPos: Float
    ) {
        do {
            try dev.lockForConfiguration()
            if autoExp {
                if dev.isExposureModeSupported(.continuousAutoExposure) { dev.exposureMode = .continuousAutoExposure }
                let clampedBias = max(dev.minExposureTargetBias, min(dev.maxExposureTargetBias, exposureBias))
                dev.setExposureTargetBias(clampedBias, completionHandler: nil)
            } else if dev.isExposureModeSupported(.custom) {
                let denom = Double(max(1, fps)) * (360.0 / Double(max(1, shutter)))
                let rawDur = CMTime(value: 1, timescale: CMTimeScale(max(24, Int(denom))))
                let minDur = dev.activeFormat.minExposureDuration
                var maxDur = dev.activeFormat.maxExposureDuration
                let maxFrameDur = dev.activeVideoMaxFrameDuration
                if CMTIME_IS_NUMERIC(maxFrameDur) && CMTimeCompare(maxFrameDur, .zero) > 0 {
                    maxDur = CMTimeMinimum(maxDur, maxFrameDur)
                }
                let clampedDur = CMTimeMinimum(maxDur, CMTimeMaximum(minDur, rawDur))
                let clampedIso = max(dev.activeFormat.minISO, min(dev.activeFormat.maxISO, iso))
                dev.setExposureModeCustom(duration: clampedDur, iso: clampedIso)
            }
            if autoWB {
                if dev.isWhiteBalanceModeSupported(.continuousAutoWhiteBalance) { dev.whiteBalanceMode = .continuousAutoWhiteBalance }
            } else if dev.isLockingWhiteBalanceWithCustomDeviceGainsSupported {
                let tt = AVCaptureDevice.WhiteBalanceTemperatureAndTintValues(temperature: kelvin, tint: tint)
                let gains = dev.deviceWhiteBalanceGains(for: tt)
                let clamped = AVCaptureDevice.WhiteBalanceGains(
                    redGain: max(1.0, min(dev.maxWhiteBalanceGain, gains.redGain)),
                    greenGain: max(1.0, min(dev.maxWhiteBalanceGain, gains.greenGain)),
                    blueGain: max(1.0, min(dev.maxWhiteBalanceGain, gains.blueGain))
                )
                dev.setWhiteBalanceModeLocked(with: clamped)
            } else if dev.isWhiteBalanceModeSupported(.locked) {
                dev.whiteBalanceMode = .locked
            }
            if autoFoc {
                if dev.isFocusModeSupported(.continuousAutoFocus) { dev.focusMode = .continuousAutoFocus }
            } else if dev.isLockingFocusWithCustomLensPositionSupported {
                dev.setFocusModeLocked(lensPosition: max(0.0, min(1.0, focusPos)))
            } else if dev.isFocusModeSupported(.locked) {
                dev.focusMode = .locked
            }
            dev.unlockForConfiguration()
        } catch {}
    }

    private func applyRemoteStudioControl(_ ctrl: LV_CameraControl) {
        isApplyingRemoteSync = true
        defer { isApplyingRemoteSync = false }

        let targetLens: CineLens = {
            switch ctrl.lens {
            case 1: return .ultraWide
            case 2: return .tele
            case 3: return .front
            default: return .wide
            }
        }()
        if targetLens != lens { selectLens(targetLens) }

        let targetRes: CineResolution = {
            switch ctrl.quality {
            case 0, 1: return .hd720
            case 3: return .uhd4k
            default: return .fhd1080
            }
        }()
        if targetRes != resolution {
            resolution = targetRes
            if isStreaming && !isDemoMode {
                applyLiveEncoderChange(updateCapture: true, forceKeyframe: true)
            }
        }

        autoFocus = (ctrl.focus_auto != 0)
        if autoFocus {
            aeAfLocked = false
            touchHUD.locked = false
        } else {
            focusPosition = Float(min(1000, ctrl.focus_pos)) / 1000.0
        }
        applyManualCameraControls()

        if ctrl.zoom_x100 >= 50 {
            setDisplayZoom(CGFloat(ctrl.zoom_x100) / 100.0, animated: true, showOverlay: true)
        }
    }

    private func handleLvspCameraCtrlOnMain(cmd: LV_UllcCameraCtrlCmd) {
        isApplyingRemoteSync = true
        defer { isApplyingRemoteSync = false }

        if (cmd.flags & UInt8(LV_ULLC_CAM_FLAG_RESET_AUTO)) != 0 {
            if lens != .wide { selectLens(.wide) }
            setDisplayZoom(1.0, animated: true, showOverlay: false)
            resetTouchFocusAndExposure()
            return
        }

        if cmd.lens <= 3 {
            let targetLens: CineLens = {
                switch cmd.lens {
                case 1: return .ultraWide
                case 2: return .tele
                case 3: return .front
                default: return .wide
                }
            }()
            if targetLens != lens {
                let prevKey = configuredLensKey
                selectLens(targetLens)
                if configuredLensKey == prevKey && codec == .ullc {
                    var bumped: UInt8 = 0
                    ullcTxLock.lock()
                    if let utx = ullcTxHandle, lv_ios_ullc_tx_is_running(utx) != 0 {
                        bumped = lv_ios_ullc_tx_bump_epoch_lens(utx, 0.0, 0.0, 0.0, 0.0, targetLens == .front ? 1 : 0)
                    }
                    ullcTxLock.unlock()
                    if bumped > 0 {
                        telemetry.ullcEpochId = bumped
                        broadcastCurrentUllcEpochInfo()
                    }
                }
            }
        }

        if cmd.zoom_x100 >= 50 && cmd.zoom_x100 <= 1000 {
            setDisplayZoom(CGFloat(cmd.zoom_x100) / 100.0, animated: true, showOverlay: true)
        }

        if cmd.ev_x10 >= -30 && cmd.ev_x10 <= 30 {
            setExposureBias(Float(cmd.ev_x10) / 10.0, activeDrag: false)
        }

        // AE lock/unlock from the PC: keep UI state in sync and never override a manual ISO/shutter with auto AE.
        if cmd.ae_lock == 1 || (cmd.ae_lock == 0 && autoExposure) {
            let lockAe = (cmd.ae_lock == 1)
            if !lockAe {
                aeAfLocked = false
                touchHUD.locked = false
            }
            sessionQueue.async { [weak self] in
                guard let dev = self?.primaryDevice else { return }
                do {
                    try dev.lockForConfiguration()
                    if lockAe, dev.isExposureModeSupported(.locked) {
                        dev.exposureMode = .locked
                    } else if !lockAe, dev.isExposureModeSupported(.continuousAutoExposure) {
                        dev.exposureMode = .continuousAutoExposure
                    }
                    dev.unlockForConfiguration()
                } catch {}
            }
        }

        switch cmd.af_mode {
        case 1:
            autoFocus = true
            aeAfLocked = false
            touchHUD.locked = false
            if cmd.ae_lock != 1 { applyManualCameraControls() }
        case 2:
            lockFocusAndExposure(atDevicePoint: CGPoint(x: 0.5, y: 0.5), viewNormalizedPoint: CGPoint(x: 0.5, y: 0.5))
        case 3:
            let pos = Float(min(1000, cmd.focus_permil)) / 1000.0
            setTouchManualFocus(pos, activeDrag: false)
        default:
            break
        }
    }

    private nonisolated func updateServerPhysColorTelemetry(
        srv: OpaquePointer,
        devOverride: AVCaptureDevice? = nil,
        roleOverride: Int? = nil,
        seq: UInt32,
        broadcastNow: Bool
    ) {
        var phys = LV_UllcPhysColorTelemetry()
        lv_ullc_phys_color_telemetry_init(&phys)
        var caps: UInt8 = UInt8(LV_CAM_PHYS_CAP_REPORTED)
        var lims: UInt8 = 0

        if let dev = devOverride {
            let minB = dev.minExposureTargetBias
            let maxB = dev.maxExposureTargetBias
            if maxB > minB {
                caps |= UInt8(LV_CAM_PHYS_CAP_EV)
            }
            if dev.isExposureModeSupported(.locked) {
                caps |= UInt8(LV_CAM_PHYS_CAP_AE_LOCK)
            }
            if dev.isLockingWhiteBalanceWithCustomDeviceGainsSupported {
                caps |= UInt8(LV_CAM_PHYS_CAP_WB_KELVIN)
            }
            if dev.isWhiteBalanceModeSupported(.locked) {
                caps |= UInt8(LV_CAM_PHYS_CAP_WB_LOCK)
            }
            phys.min_ev_x100 = Int16(clamping: Int((minB * 100.0).rounded()))
            phys.max_ev_x100 = Int16(clamping: Int((maxB * 100.0).rounded()))
            let curB = dev.exposureTargetBias
            phys.applied_ev_x100 = Int16(clamping: Int((curB * 100.0).rounded()))
            if maxB > minB && (curB <= minB + 0.02 || curB >= maxB - 0.02) && abs(curB) > 0.2 {
                lims |= UInt8(LV_CAM_PHYS_LIM_EV_CLAMPED)
            }
            if dev.exposureMode == .locked {
                lims |= UInt8(LV_CAM_PHYS_LIM_AE_LOCKED)
            }
            if dev.whiteBalanceMode == .locked {
                lims |= UInt8(LV_CAM_PHYS_LIM_WB_LOCKED)
            }
            let gains = dev.deviceWhiteBalanceGains
            let safeGains = AVCaptureDevice.WhiteBalanceGains(
                redGain: max(1.0, min(dev.maxWhiteBalanceGain, gains.redGain)),
                greenGain: max(1.0, min(dev.maxWhiteBalanceGain, gains.greenGain)),
                blueGain: max(1.0, min(dev.maxWhiteBalanceGain, gains.blueGain))
            )
            let tt = dev.temperatureAndTintValues(for: safeGains)
            phys.applied_wb_kelvin = UInt16(clamping: max(2000, min(10000, Int(tt.temperature.rounded()))))
            phys.applied_wb_tint = Int16(clamping: max(-150, min(150, Int(tt.tint.rounded()))))
        } else {
            caps |= UInt8(LV_CAM_PHYS_CAP_EV | LV_CAM_PHYS_CAP_AE_LOCK | LV_CAM_PHYS_CAP_WB_KELVIN | LV_CAM_PHYS_CAP_WB_LOCK)
        }
        phys.phys_caps_mask = caps
        phys.limit_flags = lims
        if let r = roleOverride {
            phys.studio_match_role = UInt8(clamping: max(0, min(2, r)))
        }
        phys.antibanding_50hz = 1
        phys.applied_ctrl_seq = seq
        _ = lv_ullc_cam_server_update_phys_color_state(srv, &phys, broadcastNow ? 1 : 0)
    }

    private func handleLvspColorCtrlOnMain(cmd: LV_UllcCameraColorCtrlCmd) {
        isApplyingRemoteSync = true
        defer { isApplyingRemoteSync = false }

        if cmd.studio_match_role <= 2 {
            studioMatchRole = Int(cmd.studio_match_role)
        } else if (cmd.flags & UInt8(LV_ULLC_COLOR_FLAG_RESET_AUTO)) != 0 {
            studioMatchRole = 0
        }
        lastAppliedColorCtrlSeq = cmd.ctrl_seq
        let snapRole = studioMatchRole
        let snapSeq = cmd.ctrl_seq

        if (cmd.flags & UInt8(LV_ULLC_COLOR_FLAG_RESET_AUTO)) != 0 {
            autoExposure = true
            exposureBias = 0.0
            autoWhiteBalance = true
            wbKelvin = 5600
            wbTint = 0
            aeAfLocked = false
            touchHUD.locked = false
            sessionQueue.async { [weak self] in
                guard let self else { return }
                if let dev = self.primaryDevice {
                    do {
                        try dev.lockForConfiguration()
                        if dev.isExposureModeSupported(.continuousAutoExposure) {
                            dev.exposureMode = .continuousAutoExposure
                        }
                        dev.setExposureTargetBias(0.0, completionHandler: nil)
                        if dev.isWhiteBalanceModeSupported(.continuousAutoWhiteBalance) {
                            dev.whiteBalanceMode = .continuousAutoWhiteBalance
                        }
                        dev.unlockForConfiguration()
                    } catch {}
                }
                self.ullcTxLock.lock()
                let srv = self.ullcCamServerHandle
                self.ullcTxLock.unlock()
                if let srv {
                    self.updateServerPhysColorTelemetry(srv: srv, devOverride: self.primaryDevice, roleOverride: snapRole, seq: snapSeq, broadcastNow: true)
                }
            }
            return
        }

        let wantEvBias: Float? = (cmd.ev_x100 >= -400 && cmd.ev_x100 <= 400) ? (Float(cmd.ev_x100) / 100.0) : nil
        if let ev = wantEvBias {
            autoExposure = true
            exposureBias = ev
        }
        let wantAeLock: Bool? = (cmd.ae_lock == 1) ? true : ((cmd.ae_lock == 0) ? false : nil)
        let wantWbMode = cmd.wb_mode
        if wantWbMode == 0 {
            autoWhiteBalance = true
        } else if wantWbMode == 2 {
            autoWhiteBalance = false
            if cmd.wb_kelvin >= 2200 && cmd.wb_kelvin <= 9500 {
                wbKelvin = Float(cmd.wb_kelvin)
            }
            if cmd.wb_tint >= -150 && cmd.wb_tint <= 150 {
                wbTint = Float(cmd.wb_tint)
            }
        }
        let snapKelvin = wbKelvin
        let snapTint = wbTint

        sessionQueue.async { [weak self] in
            guard let self else { return }
            if let dev = self.primaryDevice {
                do {
                    try dev.lockForConfiguration()
                    if let ev = wantEvBias {
                        if wantAeLock != true && dev.isExposureModeSupported(.continuousAutoExposure) {
                            dev.exposureMode = .continuousAutoExposure
                        }
                        let clamped = max(dev.minExposureTargetBias, min(dev.maxExposureTargetBias, ev))
                        dev.setExposureTargetBias(clamped, completionHandler: nil)
                    }
                    if let lockAe = wantAeLock {
                        if lockAe, dev.isExposureModeSupported(.locked) {
                            dev.exposureMode = .locked
                        } else if !lockAe, dev.isExposureModeSupported(.continuousAutoExposure) {
                            dev.exposureMode = .continuousAutoExposure
                        }
                    }
                    switch wantWbMode {
                    case 0:
                        if dev.isWhiteBalanceModeSupported(.continuousAutoWhiteBalance) {
                            dev.whiteBalanceMode = .continuousAutoWhiteBalance
                        }
                    case 1:
                        if dev.isWhiteBalanceModeSupported(.locked) {
                            dev.whiteBalanceMode = .locked
                        }
                    case 2:
                        if dev.isLockingWhiteBalanceWithCustomDeviceGainsSupported {
                            let tt = AVCaptureDevice.WhiteBalanceTemperatureAndTintValues(temperature: snapKelvin, tint: snapTint)
                            let gains = dev.deviceWhiteBalanceGains(for: tt)
                            let clamped = AVCaptureDevice.WhiteBalanceGains(
                                redGain: max(1.0, min(dev.maxWhiteBalanceGain, gains.redGain)),
                                greenGain: max(1.0, min(dev.maxWhiteBalanceGain, gains.greenGain)),
                                blueGain: max(1.0, min(dev.maxWhiteBalanceGain, gains.blueGain))
                            )
                            dev.setWhiteBalanceModeLocked(with: clamped, completionHandler: nil)
                        } else if dev.isWhiteBalanceModeSupported(.locked) {
                            dev.whiteBalanceMode = .locked
                        }
                    default:
                        break
                    }
                    dev.unlockForConfiguration()
                } catch {}
            }
            self.ullcTxLock.lock()
            let srv = self.ullcCamServerHandle
            self.ullcTxLock.unlock()
            if let srv {
                self.updateServerPhysColorTelemetry(srv: srv, devOverride: self.primaryDevice, roleOverride: snapRole, seq: snapSeq, broadcastNow: true)
            }
        }
    }

    private func applyRemoteVideoConfigSync(_ cfg: LV_VideoConfigSync, fromIntercomDesk: Bool = false) {
        // Pure IDR keyframe request (kVideoConfigFlagRequestIdr = 0x01):
        // Trigger an immediate hardware IDR and RETURN so we NEVER overwrite local camera/encoder settings!
        if (cfg.flags & 0x01) != 0 {
            senderLock.lock()
            let s = senderHandle
            if let s { lv_sender_force_keyframe(s) }
            senderLock.unlock()
            return
        }

        // Echo guard: ignore camera-originated packets
        if (cfg.flags & 0x02) != 0 { return }

        // Deduplicate 3x UDP redundancy & out-of-order stale config packets (TallyIntercomEngine
        // already deduplicates per-handle in C++; only gate OBS revisions against lastRemoteConfigSyncRev
        // so standalone Intercom Desk badge syncs never collide with OBS's revision space!)
        if !fromIntercomDesk && cfg.config_revision != 0 {
            if cfg.config_revision <= lastRemoteConfigSyncRev { return }
            lastRemoteConfigSyncRev = cfg.config_revision
        }
        if fromIntercomDesk {
            intercomDeskConfirmed = true
        }

        isApplyingRemoteSync = true
        defer { isApplyingRemoteSync = false }

        if cfg.assigned_cam_number > 0 { assignedCamNumber = Int(cfg.assigned_cam_number) }
        let remoteTag = withUnsafePointer(to: cfg.assigned_cam_tag) {
            $0.withMemoryRebound(to: CChar.self, capacity: 16) { String(cString: $0) }
        }
        if !remoteTag.isEmpty {
            assignedCamTag = remoteTag
            cameraLabel = remoteTag
        } else if cfg.assigned_cam_number > 0 {
            assignedCamTag = "CAM \(cfg.assigned_cam_number)"
            cameraLabel = assignedCamTag
        }

        if cfg.video_delay_ms >= 5 {
            syncedDelayMs = min(500, Int(cfg.video_delay_ms))
            syncedFixedDelay = (cfg.fixed_delay_mode != 0)
            UserDefaults.standard.set(syncedDelayMs, forKey: "cam_playout_delay_ms")
            UserDefaults.standard.set(syncedFixedDelay, forKey: "cam_playout_fixed")
        }
        configSynced = true

        // Only apply video encoder/lens fields when Studio sent a full config (target_fps >= 15 && bitrate_kbps >= 1000)
        guard cfg.target_fps >= 15 && cfg.bitrate_kbps >= 1000 else { return }

        let targetRes: CineResolution = {
            switch cfg.resolution_preset {
            case 0, 1: return .hd720
            case 3: return .uhd4k
            default: return .fhd1080
            }
        }()
        let targetCodec: CineCodec = {
            switch cfg.codec {
            case 0: return .dct
            case 1: return .h264
            case 3: return .ullc
            default: return .hevc
            }
        }()
        let targetLens: CineLens = {
            switch cfg.camera_lens {
            case 1: return .ultraWide
            case 2: return .tele
            case 3: return .front
            default: return .wide
            }
        }()
        let targetFps = Int(cfg.target_fps)
        let targetMbps = min(100.0, max(5.0, Double(cfg.bitrate_kbps) / 1000.0))

        let needCaptureRestart = (targetRes != resolution || targetFps != fps)
        let needCodecUpdate = (targetCodec != codec)
        let needFpsUpdate = (targetFps != fps)
        let needLensSwitch = (targetLens != lens)

        resolution = targetRes
        codec = targetCodec
        fps = targetFps
        bitrateMbps = targetMbps

        if needLensSwitch { selectLens(targetLens) }
        if isStreaming && !isDemoMode {
            let kbps = UInt32(max(2000, Int(bitrateMbps * 1000.0)))
            senderLock.lock()
            if let s = senderHandle { lv_sender_set_bitrate(s, kbps) }
            senderLock.unlock()
            if needCaptureRestart || needCodecUpdate || needFpsUpdate {
                applyLiveEncoderChange(
                    updateCapture: needCaptureRestart,
                    updateCodec: needCodecUpdate,
                    updateFps: needFpsUpdate,
                    forceKeyframe: true
                )
            }
        }
    }

    private func scheduleDebouncedConfigSync() {
        configSyncDebounceTask?.cancel()
        configSyncDebounceTask = Task { [weak self] in
            try? await Task.sleep(nanoseconds: 150_000_000)
            guard !Task.isCancelled else { return }
            self?.sendLocalConfigSyncToStudio()
        }
    }

    /// Zero-disconnect live settings switch: keeps the EXACT SAME UDP socket, local port, frame_id sequence,
    /// OBS/Monitor slot binding, clock sync, and Tally association — NEVER drops or migrates the stream!
    private func applyLiveEncoderChange(
        updateCapture: Bool,
        updateCodec: Bool = false,
        updateFps: Bool = false,
        forceKeyframe: Bool = true
    ) {
        let snapCodec = codec.lvCodecValue
        let snapFps = Double(fps)
        senderLock.lock()
        if let s = senderHandle {
            if updateCodec { lv_sender_set_codec(s, snapCodec) }
            if updateFps { lv_sender_set_fps(s, snapFps) }
            if forceKeyframe { lv_sender_force_keyframe(s) }
        }
        senderLock.unlock()

        if codec == .ullc {
            ullcTxLock.lock()
            if let utx = ullcTxHandle, lv_ios_ullc_tx_is_running(utx) != 0 {
                let w = UInt32(resolution == .hd720 ? 1280 : 1920)
                let h = UInt32(resolution == .hd720 ? 720 : 1080)
                _ = lv_ios_ullc_tx_reconfigure_ex(
                    utx,
                    ullcBitrateProfile.onAirKbps,
                    ullcBitrateProfile.previewKbps,
                    ullcBitrateProfile == .autoTally ? 1 : 0,
                    w,
                    h,
                    UInt32(max(15, min(60, fps)))
                )
            }
            ullcTxLock.unlock()
            broadcastCurrentUllcEpochInfo()
        }

        if updateCapture && duoMode != .duoCompanion {
            configureAndStartCapture(reuseIfMatching: true)
        }
        statusText = "\(resolution.rawValue) \(fps)p \(codec.shortName) → \(destIp):\(videoPort)"
    }

    func setStaticPlayoutDelay(ms: Int, fixed: Bool? = nil) {
        let clamped = max(5, min(500, ms))
        // Suppress per-property didSet sync triggers so changing both delay + mode sends ONE ConfigSync.
        let prevApplying = isApplyingRemoteSync
        isApplyingRemoteSync = true
        if let fixed { syncedFixedDelay = fixed }
        syncedDelayMs = clamped
        isApplyingRemoteSync = prevApplying
        configSyncDebounceTask?.cancel()
        sendLocalConfigSyncToStudio()
        selectionFeedback.selectionChanged()
        showTouchToast(
            syncedFixedDelay
                ? "\(tr("Статична затримка", "Fixed Delay")): \(clamped) \(tr("мс", "ms"))"
                : "\(tr("Авто буфер", "Auto Buffer")): \(clamped) \(tr("мс", "ms"))",
            icon: "clock"
        )
    }

    func sendLocalConfigSyncToStudio() {
        localConfigSyncRev &+= 1
        var cfg = LV_VideoConfigSync()
        cfg.config_revision = localConfigSyncRev
        cfg.camera_id = cameraId
        cfg.assigned_cam_number = UInt8(clamping: max(0, min(16, assignedCamNumber)))
        cfg.resolution_preset = {
            switch resolution {
            case .hd720: return 1
            case .fhd1080: return 2
            case .uhd4k: return 3
            }
        }()
        cfg.target_fps = UInt8(clamping: fps)
        cfg.codec = UInt8(clamping: codec.lvCodecValue)
        cfg.bitrate_kbps = UInt32(max(2000, Int(bitrateMbps * 1000.0)))
        cfg.video_delay_ms = UInt16(clamping: max(5, min(500, syncedDelayMs)))
        cfg.fixed_delay_mode = syncedFixedDelay ? 1 : 0
        cfg.camera_lens = {
            switch lens {
            case .ultraWide: return 1
            case .tele, .tele3x: return 2
            case .front: return 3
            case .wide: return 0
            }
        }()
        cfg.flags = 0x02
        let tagBytes = Array(displayBadgeTag.utf8.prefix(15))
        withUnsafeMutableBytes(of: &cfg.assigned_cam_tag) { raw in
            raw.initializeMemory(as: UInt8.self, repeating: 0)
            for (i, b) in tagBytes.enumerated() { raw[i] = b }
        }
        tallyLock.lock()
        if let th = tallyHandle {
            _ = lv_tally_intercom_send_video_config_sync(th, &cfg)
        }
        tallyLock.unlock()
    }

    private func syncIntercomState() {
        let talkOpen = isIntercomActive && (pttActive || latchActive)
        let listenOpen = isIntercomActive && ifbEnabled
        let vol: Float = listenOpen ? ifbVolume : 0.0
        tallyLock.lock()
        isMicTalkOpen = talkOpen
        isIfbListenOpen = listenOpen
        if let ih = intercomHandle {
            lv_intercom_set_state(ih, talkOpen ? 1 : 0, listenOpen ? 0 : 1, vol, 0.0)
            // Keep Tally/Control socket silent for voice when using a dedicated Intercom desk!
            if let th = tallyHandle {
                lv_intercom_set_state(th, 0, 1, 0.0, 0.0)
            }
        } else if let th = tallyHandle {
            lv_intercom_set_state(th, talkOpen ? 1 : 0, listenOpen ? 0 : 1, vol, 0.0)
        }
        tallyLock.unlock()
        if isIntercomActive && !isDemoMode {
            intercomAudio.ensureStarted()
        }
    }

    // MARK: - AVFoundation Capture Setup (Dedicated sessionQueue + videoOutputQueue)

    private func currentVideoOrientation() -> AVCaptureVideoOrientation {
        let scene = UIApplication.shared.connectedScenes
            .compactMap { $0 as? UIWindowScene }
            .first(where: { $0.activationState == .foregroundActive })
            ?? UIApplication.shared.connectedScenes.compactMap({ $0 as? UIWindowScene }).first
        switch scene?.interfaceOrientation {
        case .landscapeLeft: return .landscapeLeft
        case .landscapeRight: return .landscapeRight
        case .portraitUpsideDown: return .portraitUpsideDown
        default: return .portrait
        }
    }

    func syncCaptureConnectionOrientation() {
        let orient = currentVideoOrientation()
        sessionQueue.async { [weak self] in
            guard let self, !self.ullcLabOrientationLocked else { return }
            let effOrient: AVCaptureVideoOrientation
            if self.configuredUllcMode {
                effOrient = (orient == .landscapeLeft || orient == .landscapeRight) ? orient : .landscapeRight
            } else {
                effOrient = orient
            }
            for out in self.singleSession.outputs {
                if let conn = out.connection(with: .video), conn.isVideoOrientationSupported, conn.videoOrientation != effOrient {
                    conn.videoOrientation = effOrient
                }
            }
            if let mc = self.multiCamSession {
                for out in mc.outputs {
                    if let conn = out.connection(with: .video), conn.isVideoOrientationSupported, conn.videoOrientation != orient {
                        conn.videoOrientation = orient
                    }
                }
            }
        }
    }

    /// Picks an exact-resolution 8-bit `420v`/`420f` AVCaptureDevice.Format that genuinely supports `targetFps` (e.g. 60 fps)
    /// without falling into Apple's 30 fps sessionPreset trap or slow-mo 240 fps narrow-FOV formats.
    private nonisolated static func selectOptimalFormat(
        for dev: AVCaptureDevice,
        targetRes: CineResolution,
        targetFps: Int,
        targetStab: StabilizationLevel,
        preferFullRange420f: Bool = false
    ) -> (format: AVCaptureDevice.Format, effectiveFps: Int)? {
        let reqW = targetRes.width
        let reqH = targetRes.height
        let desiredFps = Double(max(15, targetFps))

        func scoreFormat(_ fmt: AVCaptureDevice.Format) -> (tier: Int, score: Int, maxFps: Double)? {
            let desc = fmt.formatDescription
            guard CMFormatDescriptionGetMediaType(desc) == kCMMediaType_Video else { return nil }
            let dims = CMVideoFormatDescriptionGetDimensions(desc)
            let subType = CMFormatDescriptionGetMediaSubType(desc)
            let is420v = (subType == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
            let is420f = (subType == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)
            // Skip 10-bit / ProRes / exotic pixel formats that force expensive conversion or HDR lookahead
            guard is420v || is420f else { return nil }

            let ranges = fmt.videoSupportedFrameRateRanges
            guard let maxFps = ranges.map(\.maxFrameRate).max(), maxFps >= 24.0 else { return nil }
            let supportsDesired = ranges.contains { $0.minFrameRate <= desiredFps + 0.01 && desiredFps <= $0.maxFrameRate + 0.01 }

            let exactMatch = (dims.width == reqW && dims.height == reqH)
            let tier: Int
            if exactMatch && supportsDesired {
                tier = 0
            } else if exactMatch {
                tier = 1
            } else if dims.width <= reqW && dims.height <= reqH && dims.width * 9 == dims.height * 16 && supportsDesired {
                tier = 2
            } else {
                return nil
            }

            var score = 0
            // Strongly prefer native 420f for ULLC v12.2 Metal zero-copy or 420v for VideoToolbox
            if preferFullRange420f {
                if is420f { score += 1100 } else if is420v { score += 1000 }
            } else {
                if is420v { score += 1000 }
            }
            // Prefer exact-or-closest maxFrameRate (pick 60fps normal wide-FOV format over 240fps slow-mo crop!)
            if supportsDesired {
                let excessFps = max(0, Int(round(maxFps - desiredFps)))
                score -= excessFps * 6
            } else {
                score += Int(maxFps) * 10
            }
            // Prefer binned formats for 720p/1080p (faster sensor readout, lower rolling shutter & heat)
            if reqW <= 1920 && fmt.isVideoBinned { score += 120 }
            // Prefer SDR (non-HDR) to eliminate multi-frame HDR exposure fusion buffering
            if !fmt.isVideoHDRSupported { score += 60 }
            // Always prefer EIS-capable video formats over non-stabilized photo/raw formats
            if fmt.isVideoStabilizationModeSupported(.standard) { score += 90 }
            if fmt.isVideoStabilizationModeSupported(.cinematic) { score += 40 }
            // Strongly prioritize formats supporting the operator's requested stabilization mode
            if targetStab != .off {
                let res = resolveAVStabilizationMode(for: targetStab, format: fmt)
                if res.resolvedLevel == targetStab {
                    score += 500
                } else if res.mode != .off {
                    score += 350
                }
            }
            // For fallback tier 2, prefer larger resolution closer to requested
            if tier == 2 { score += Int(dims.width) }
            return (tier, score, maxFps)
        }

        var best: (fmt: AVCaptureDevice.Format, tier: Int, score: Int, maxFps: Double)?
        for fmt in dev.formats {
            guard let cand = scoreFormat(fmt) else { continue }
            if let cur = best {
                if cand.tier < cur.tier || (cand.tier == cur.tier && cand.score > cur.score) {
                    best = (fmt, cand.tier, cand.score, cand.maxFps)
                }
            } else {
                best = (fmt, cand.tier, cand.score, cand.maxFps)
            }
        }
        guard let best else { return nil }
        let clampedFps = min(targetFps, max(24, Int(floor(best.maxFps))))
        return (best.fmt, clampedFps)
    }

    private nonisolated static func applyFormatAndFrameRate(
        to dev: AVCaptureDevice,
        format: AVCaptureDevice.Format?,
        targetFps: Int,
        hwZoom: CGFloat? = nil,
        allowLowLight30Shutter: Bool = true
    ) {
        do {
            try dev.lockForConfiguration()
            if let fmt = format, dev.activeFormat != fmt {
                dev.activeFormat = fmt
            }
            // Disable iOS 18+ auto-variable frame rate BEFORE setting min/max frame duration
            // (Apple throws NSInvalidArgumentException if autoVideoFrameRateEnabled is true!).
            if #available(iOS 18.0, *) {
                if dev.activeFormat.isAutoVideoFrameRateSupported && dev.isAutoVideoFrameRateEnabled {
                    dev.isAutoVideoFrameRateEnabled = false
                }
            }
            // Force SDR sRGB/Rec.709 color space so HLG BT2020 never keeps multi-frame HDR active behind our back.
            if dev.activeFormat.supportedColorSpaces.contains(.sRGB) && dev.activeColorSpace != .sRGB {
                dev.activeColorSpace = .sRGB
            }
            // Disable multi-frame Video HDR, Low-Light FPS drop, Geometric Distortion Correction warp,
            // Global Tone Mapping, and Smooth AF to match single-sensor ultra-low-latency capture!
            dev.automaticallyAdjustsVideoHDREnabled = false
            if dev.activeFormat.isVideoHDRSupported && dev.isVideoHDREnabled {
                dev.isVideoHDREnabled = false
            }
            if dev.isLowLightBoostSupported {
                dev.automaticallyEnablesLowLightBoostWhenAvailable = allowLowLight30Shutter
            }
            if dev.isGeometricDistortionCorrectionSupported && dev.isGeometricDistortionCorrectionEnabled {
                dev.isGeometricDistortionCorrectionEnabled = false
            }
            if dev.activeFormat.isGlobalToneMappingSupported && dev.isGlobalToneMappingEnabled {
                dev.isGlobalToneMappingEnabled = false
            }
            if dev.isSmoothAutoFocusSupported && dev.isSmoothAutoFocusEnabled {
                dev.isSmoothAutoFocusEnabled = false
            }

            let desired = Double(max(15, targetFps))
            if dev.activeFormat.videoSupportedFrameRateRanges.contains(where: {
                $0.minFrameRate <= desired + 0.01 && desired <= $0.maxFrameRate + 0.01
            }) {
                // ARCH-03: Lock activeVideoMinFrameDuration == activeVideoMaxFrameDuration == 1/targetFps
                // during active stream so AVFoundation never stretches exposure and drops below 30/60 fps.
                let _ = allowLowLight30Shutter
                let lockedDur = CMTime(value: 1, timescale: Int32(targetFps))
                dev.activeVideoMinFrameDuration = lockedDur
                dev.activeVideoMaxFrameDuration = lockedDur
            }
            if let hwZoom {
                let clamped = max(dev.minAvailableVideoZoomFactor, min(dev.activeFormat.videoMaxZoomFactor, hwZoom))
                dev.videoZoomFactor = clamped
            }
            dev.unlockForConfiguration()
        } catch {}
    }

    private nonisolated static func applyFrameRate(_ targetFps: Int, to dev: AVCaptureDevice) {
        applyFormatAndFrameRate(to: dev, format: nil, targetFps: targetFps)
    }

    /// Selects a DIRECT SINGLE PHYSICAL camera sensor for ultra-low-latency capture!
    /// Deliberately avoids virtual multi-camera fusion devices (.builtInTripleCamera / .builtInDualWideCamera)
    /// which keep 2–3 physical sensors synchronized in hardware, add 30–100+ ms of multi-cam ISP lookahead/warp
    /// latency, increase thermal throttling 2–3x, and disable custom manual focus lensPosition.
    /// Lowest zoom reachable from the current lens family: 0.5× whenever a rear ultra-wide exists (zoom-out switches lenses).
    private nonisolated static func minimumDisplayZoom(for targetLens: CineLens) -> CGFloat {
        if targetLens == .front { return 1.0 }
        return AVCaptureDevice.default(.builtInUltraWideCamera, for: .video, position: .back) != nil ? 0.5 : 1.0
    }

    private nonisolated static func selectPhysicalDevice(
        for targetLens: CineLens
    ) -> (device: AVCaptureDevice?, lensKey: String, baseZoom: CGFloat) {
        switch targetLens {
        case .front:
            let front = AVCaptureDevice.default(.builtInWideAngleCamera, for: .video, position: .front)
            return (front, "front", 1.0)
        case .ultraWide:
            if let uw = AVCaptureDevice.default(.builtInUltraWideCamera, for: .video, position: .back) {
                return (uw, "uw", 0.5)
            }
            return (AVCaptureDevice.default(.builtInWideAngleCamera, for: .video, position: .back), "wide", 1.0)
        case .tele, .tele3x:
            if let tele = AVCaptureDevice.default(.builtInTelephotoCamera, for: .video, position: .back) {
                // Determine native optical magnification of the physical telephoto sensor (2x on 11/12 Pro, 3x on 13/14 Pro)
                let teleOptical: CGFloat = {
                    if let triple = AVCaptureDevice.default(.builtInTripleCamera, for: .video, position: .back),
                       triple.virtualDeviceSwitchOverVideoZoomFactors.count >= 2 {
                        let sw0 = CGFloat(triple.virtualDeviceSwitchOverVideoZoomFactors[0].doubleValue)
                        let sw1 = CGFloat(triple.virtualDeviceSwitchOverVideoZoomFactors[1].doubleValue)
                        if sw0 > 0.1 { return max(2.0, round(sw1 / sw0)) }
                    }
                    return 2.0
                }()
                if targetLens == .tele && teleOptical >= 2.8 {
                    // On 3x/5x telephoto iPhones, 2x is cleaner on the primary Wide sensor (no digital zoom-out impossible)
                    return (AVCaptureDevice.default(.builtInWideAngleCamera, for: .video, position: .back), "wide", 1.0)
                }
                return (tele, "tele", teleOptical)
            }
            return (AVCaptureDevice.default(.builtInWideAngleCamera, for: .video, position: .back), "wide", 1.0)
        case .wide:
            return (AVCaptureDevice.default(.builtInWideAngleCamera, for: .video, position: .back), "wide", 1.0)
        }
    }

    private func configureAndStartCapture(reuseIfMatching: Bool = false) {
        let wantUllc = (codec == .ullc)
        let wantMultiCam = !wantUllc && duoMode.isMultiCam && multiCamSession != nil
        let targetRes: CineResolution = (wantUllc && resolution == .uhd4k) ? .fhd1080 : resolution
        let targetLens = lens
        let targetFps: Int = max(15, min(60, fps))
        let targetZoom = zoomFactor
        let targetStab: StabilizationLevel = stabilizationLevel
        let rawOrient = currentVideoOrientation()
        let targetOrientation: AVCaptureVideoOrientation = wantUllc
            ? ((rawOrient == .landscapeLeft || rawOrient == .landscapeRight) ? rawOrient : .landscapeRight)
            : rawOrient
        let desiredPixFmt: OSType = wantUllc
            ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
            : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange

        sessionQueue.async { [weak self] in
            guard let self else { return }
            let physicalPick = Self.selectPhysicalDevice(for: targetLens)
            let wantLensKey = physicalPick.lensKey

            // Avoid tearing down & flashing a running capture session if configuration already matches!
            if reuseIfMatching &&
                wantUllc == self.configuredUllcMode &&
                wantMultiCam == self.configuredMultiCam &&
                wantLensKey == self.configuredLensKey &&
                targetRes == self.configuredResolution &&
                targetFps == self.configuredFps {
                if wantMultiCam, let mc = self.multiCamSession, mc.isRunning {
                    Task { @MainActor [weak self] in self?.isPreviewActive = true }
                    return
                }
                if !wantMultiCam && self.singleSession.isRunning {
                    Task { @MainActor [weak self] in self?.isPreviewActive = true }
                    return
                }
            }

            if wantMultiCam, let mc = self.multiCamSession {
                if self.singleSession.isRunning { self.singleSession.stopRunning() }
                mc.beginConfiguration()
                for i in mc.inputs { mc.removeInput(i) }
                for o in mc.outputs { mc.removeOutput(o) }

                let backCam = AVCaptureDevice.default(.builtInWideAngleCamera, for: .video, position: .back)
                let frontCam = AVCaptureDevice.default(.builtInWideAngleCamera, for: .video, position: .front)
                var videoConn: AVCaptureConnection?
                if let backCam, let bIn = try? AVCaptureDeviceInput(device: backCam), mc.canAddInput(bIn) {
                    mc.addInputWithNoConnections(bIn)
                    let out = AVCaptureVideoDataOutput()
                    out.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange]
                    out.alwaysDiscardsLateVideoFrames = true
                    out.setSampleBufferDelegate(self, queue: self.videoOutputQueue)
                    if mc.canAddOutput(out) {
                        mc.addOutputWithNoConnections(out)
                        if let port = bIn.ports(for: .video, sourceDeviceType: backCam.deviceType, sourceDevicePosition: .back).first {
                            let conn = AVCaptureConnection(inputPorts: [port], output: out)
                            if conn.isVideoOrientationSupported { conn.videoOrientation = targetOrientation }
                            if mc.canAddConnection(conn) {
                                mc.addConnection(conn)
                                videoConn = conn
                            }
                        }
                    }
                }
                if let frontCam, let fIn = try? AVCaptureDeviceInput(device: frontCam), mc.canAddInput(fIn) {
                    mc.addInputWithNoConnections(fIn)
                }
                mc.commitConfiguration()

                var appliedStab: StabilizationLevel = .off
                if let backCam {
                    Self.applyFrameRate(min(targetFps, 30), to: backCam)
                    if let conn = videoConn, conn.isVideoStabilizationSupported {
                        let res = Self.resolveAVStabilizationMode(for: targetStab, format: backCam.activeFormat)
                        Self.applyOutputConnectionStabilization(conn, mode: res.mode, wantIntrinsicMatrixWhenOff: false)
                        let act = conn.activeVideoStabilizationMode
                        appliedStab = (act != .off || res.mode == .off)
                            ? Self.level(from: act, fallback: res.resolvedLevel)
                            : res.resolvedLevel
                    }
                    for conn in mc.connections where conn.videoPreviewLayer != nil {
                        Self.applyPreviewConnectionStabilization(conn, level: targetStab, format: backCam.activeFormat)
                    }
                }
                mc.startRunning()

                self.primaryDevice = backCam
                self.secondaryDevice = frontCam
                self.activePhysicalBaseZoom = 1.0
                self.configuredMultiCam = true
                self.configuredUllcMode = false
                self.configuredLensKey = "wide"
                self.configuredResolution = targetRes
                self.configuredFps = targetFps

                let supportedStab = backCam.map { Self.querySupportedStabilizationLevels(format: $0.activeFormat) } ?? StabilizationLevel.allCases
                Task { @MainActor [weak self] in
                    guard let self else { return }
                    self.isPreviewActive = true
                    self.minDisplayZoom = 1.0
                    self.maxDisplayZoom = 6.0
                    self.activeHardwareStabilization = appliedStab
                    self.supportedStabilizationLevels = supportedStab
                    self.applyManualCameraControls()
                }
            } else {
                if let mc = self.multiCamSession, mc.isRunning { mc.stopRunning() }

                // Fast atomic in-place format/FPS switch when the exact same physical sensor is already running
                // (wrapped in beginConfiguration/commitConfiguration so AVFoundation flushes cleanly with 0 lag!)
                if !self.configuredMultiCam &&
                    self.configuredLensKey == wantLensKey &&
                    self.singleSession.isRunning,
                   let cam = self.primaryDevice,
                   let picked = Self.selectOptimalFormat(for: cam, targetRes: targetRes, targetFps: targetFps, targetStab: targetStab, preferFullRange420f: wantUllc) {
                    let base = max(0.5, self.activePhysicalBaseZoom)
                    let desiredHwZoom = max(1.0, targetZoom / base)
                    let clampedHwZoom = max(cam.minAvailableVideoZoomFactor, min(min(picked.format.videoMaxZoomFactor, 10.0 / base), desiredHwZoom))
                    let resolvedStab = Self.resolveAVStabilizationMode(for: targetStab, format: picked.format)

                    self.singleSession.beginConfiguration()
                    if self.singleSession.sessionPreset != .inputPriority {
                        self.singleSession.sessionPreset = .inputPriority
                    }
                    Self.applyFormatAndFrameRate(to: cam, format: picked.format, targetFps: picked.effectiveFps, hwZoom: clampedHwZoom)
                    for out in self.singleSession.outputs {
                        if let vOut = out as? AVCaptureVideoDataOutput {
                            let curPf = vOut.videoSettings[kCVPixelBufferPixelFormatTypeKey as String] as? OSType
                            if curPf != desiredPixFmt {
                                vOut.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String: desiredPixFmt]
                            }
                        }
                        if let conn = out.connection(with: .video) {
                            if conn.isVideoOrientationSupported && conn.videoOrientation != targetOrientation {
                                conn.videoOrientation = targetOrientation
                            }
                            Self.applyOutputConnectionStabilization(
                                conn,
                                mode: resolvedStab.mode,
                                wantIntrinsicMatrixWhenOff: wantUllc
                            )
                        }
                    }
                    for conn in self.singleSession.connections where conn.videoPreviewLayer != nil {
                        Self.applyPreviewConnectionStabilization(conn, level: targetStab, format: picked.format)
                    }
                    self.singleSession.commitConfiguration()

                    var appliedStab: StabilizationLevel = resolvedStab.resolvedLevel
                    for out in self.singleSession.outputs {
                        if let conn = out.connection(with: .video), conn.isVideoStabilizationSupported {
                            let act = conn.activeVideoStabilizationMode
                            appliedStab = (act != .off || resolvedStab.mode == .off)
                                ? Self.level(from: act, fallback: resolvedStab.resolvedLevel)
                                : resolvedStab.resolvedLevel
                        }
                    }
                    self.configuredUllcMode = wantUllc
                    self.configuredResolution = targetRes
                    self.configuredFps = targetFps
                    let supportedStab = Self.querySupportedStabilizationLevels(format: cam.activeFormat)
                    let maxDisp = min(10.0, max(base * 2.0, cam.activeFormat.videoMaxZoomFactor * base))
                    let minDisp = Self.minimumDisplayZoom(for: targetLens)
                    Task { @MainActor [weak self] in
                        guard let self else { return }
                        self.isPreviewActive = true
                        self.lensSwitchInFlightKey = ""
                        self.minDisplayZoom = minDisp
                        self.maxDisplayZoom = maxDisp
                        self.activeHardwareStabilization = appliedStab
                        self.supportedStabilizationLevels = supportedStab
                        self.applyManualCameraControls()
                    }
                    return
                }

                let cam = physicalPick.device
                let baseZoom = physicalPick.baseZoom

                self.singleSession.beginConfiguration()
                for i in self.singleSession.inputs { self.singleSession.removeInput(i) }

                let pickedFmt = cam.flatMap { Self.selectOptimalFormat(for: $0, targetRes: targetRes, targetFps: targetFps, targetStab: targetStab, preferFullRange420f: wantUllc) }
                // Set .inputPriority BEFORE adding input & locking activeFormat so Apple never resets frame duration!
                if pickedFmt != nil {
                    self.singleSession.sessionPreset = .inputPriority
                } else {
                    let desiredPreset: AVCaptureSession.Preset = {
                        switch targetRes {
                        case .uhd4k: return .hd4K3840x2160
                        case .fhd1080: return .hd1920x1080
                        case .hd720: return .hd1280x720
                        }
                    }()
                    if self.singleSession.canSetSessionPreset(desiredPreset) {
                        self.singleSession.sessionPreset = desiredPreset
                    } else if self.singleSession.canSetSessionPreset(.hd1920x1080) {
                        self.singleSession.sessionPreset = .hd1920x1080
                    } else if self.singleSession.canSetSessionPreset(.hd1280x720) {
                        self.singleSession.sessionPreset = .hd1280x720
                    }
                }

                if let cam, let input = try? AVCaptureDeviceInput(device: cam), self.singleSession.canAddInput(input) {
                    self.singleSession.addInput(input)
                }

                if self.singleSession.outputs.isEmpty {
                    let out = AVCaptureVideoDataOutput()
                    out.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String: desiredPixFmt]
                    out.alwaysDiscardsLateVideoFrames = true
                    out.setSampleBufferDelegate(self, queue: self.videoOutputQueue)
                    if self.singleSession.canAddOutput(out) { self.singleSession.addOutput(out) }
                } else {
                    for out in self.singleSession.outputs {
                        if let vOut = out as? AVCaptureVideoDataOutput {
                            let curPf = vOut.videoSettings[kCVPixelBufferPixelFormatTypeKey as String] as? OSType
                            if curPf != desiredPixFmt {
                                vOut.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String: desiredPixFmt]
                            }
                        }
                    }
                }
                for out in self.singleSession.outputs {
                    if let conn = out.connection(with: .video) {
                        if conn.isVideoOrientationSupported {
                            conn.videoOrientation = targetOrientation
                        }
                    }
                }
                var appliedStab: StabilizationLevel = .off
                let effFps = pickedFmt?.effectiveFps ?? targetFps
                var clampedHwZoom: CGFloat = 1.0
                if let cam {
                    let maxFmtZoom = pickedFmt?.format.videoMaxZoomFactor ?? cam.activeFormat.videoMaxZoomFactor
                    let desiredHwZoom = max(1.0, targetZoom / max(0.5, baseZoom))
                    clampedHwZoom = max(cam.minAvailableVideoZoomFactor, min(min(maxFmtZoom, 10.0 / max(0.5, baseZoom)), desiredHwZoom))
                    Self.applyFormatAndFrameRate(
                        to: cam,
                        format: pickedFmt?.format,
                        targetFps: effFps,
                        hwZoom: clampedHwZoom
                    )

                    let resolvedStab = Self.resolveAVStabilizationMode(for: targetStab, format: cam.activeFormat)
                    for out in self.singleSession.outputs {
                        if let conn = out.connection(with: .video) {
                            Self.applyOutputConnectionStabilization(
                                conn,
                                mode: resolvedStab.mode,
                                wantIntrinsicMatrixWhenOff: wantUllc
                            )
                        }
                    }
                    for conn in self.singleSession.connections where conn.videoPreviewLayer != nil {
                        Self.applyPreviewConnectionStabilization(conn, level: targetStab, format: cam.activeFormat)
                    }
                    appliedStab = resolvedStab.resolvedLevel
                }
                self.singleSession.commitConfiguration()

                if !self.singleSession.isRunning {
                    self.singleSession.startRunning()
                }
                // Re-assert exact frame duration + stabilization AFTER startRunning() because iOS
                // can reset activeVideoMinFrameDuration when an input is newly attached to a starting session.
                if let cam {
                    Self.applyFormatAndFrameRate(to: cam, format: nil, targetFps: effFps, hwZoom: clampedHwZoom)
                    let resolvedStab = Self.resolveAVStabilizationMode(for: targetStab, format: cam.activeFormat)
                    for out in self.singleSession.outputs {
                        if let conn = out.connection(with: .video) {
                            Self.applyOutputConnectionStabilization(
                                conn,
                                mode: resolvedStab.mode,
                                wantIntrinsicMatrixWhenOff: wantUllc
                            )
                            if conn.isVideoStabilizationSupported {
                                let act = conn.activeVideoStabilizationMode
                                appliedStab = (act != .off || resolvedStab.mode == .off)
                                    ? Self.level(from: act, fallback: resolvedStab.resolvedLevel)
                                    : resolvedStab.resolvedLevel
                            }
                        }
                    }
                    for conn in self.singleSession.connections where conn.videoPreviewLayer != nil {
                        Self.applyPreviewConnectionStabilization(conn, level: targetStab, format: cam.activeFormat)
                    }
                }

                self.primaryDevice = cam
                self.secondaryDevice = nil
                self.activePhysicalBaseZoom = baseZoom
                self.configuredMultiCam = false
                self.configuredUllcMode = wantUllc
                self.configuredLensKey = wantLensKey
                self.configuredResolution = targetRes
                self.configuredFps = targetFps
                self.captureLagLock.lock()
                self._smoothedCaptureLagMs = 0.0
                self.captureLagLock.unlock()

                let supportedStab = cam.map { Self.querySupportedStabilizationLevels(format: $0.activeFormat) } ?? StabilizationLevel.allCases
                let maxDisp = cam.map { min(10.0, max(baseZoom * 2.0, $0.activeFormat.videoMaxZoomFactor * baseZoom)) } ?? 10.0
                let minDisp = Self.minimumDisplayZoom(for: targetLens)
                Task { @MainActor [weak self] in
                    guard let self else { return }
                    self.isPreviewActive = true
                    self.lensSwitchInFlightKey = ""
                    self.minDisplayZoom = minDisp
                    self.maxDisplayZoom = maxDisp
                    self.activeHardwareStabilization = appliedStab
                    self.supportedStabilizationLevels = supportedStab
                    self.applyManualCameraControls()
                }
            }
        }
    }

    private func updateThermalTemperature() {
        let thState = ProcessInfo.processInfo.thermalState
        let nextTemp: Int
        let rawLevel: Int32
        switch thState {
        case .nominal:
            nextTemp = 34
            rawLevel = 0
        case .fair:
            nextTemp = 40
            rawLevel = 1
        case .serious:
            nextTemp = 46
            rawLevel = 2
        case .critical:
            nextTemp = 52
            rawLevel = 3
        @unknown default:
            nextTemp = 36
            rawLevel = 0
        }
        if telemetry.tempC != nextTemp {
            telemetry.tempC = nextTemp
        }
        let isSevere = (rawLevel >= 2)
        if telemetry.ullcThermalSevere != isSevere {
            telemetry.ullcThermalSevere = isSevere
        }
        ullcTxLock.lock()
        if let utx = ullcTxHandle {
            lv_ios_ullc_tx_set_thermal_state(utx, rawLevel)
        }
        ullcTxLock.unlock()
    }

    // MARK: - Telemetry Timer (Single Batched Struct Assignment at 4 Hz!)

    private func startTelemetryTimer() {
        tickTimer?.invalidate()
        tickTimer = Timer.scheduledTimer(withTimeInterval: 0.25, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.onTelemetryTick() }
        }
    }

    private func onTelemetryTick() {
        var next = telemetry

        let elapsed = max(0.0, CACurrentMediaTime() - streamStartWallTime)
        let wholeSecs = Int(elapsed) + 3600
        let hh = (wholeSecs / 3600) % 24
        let mm = (wholeSecs / 60) % 60
        let ss = wholeSecs % 60
        let frac = elapsed - floor(elapsed)
        let ff = min(max(0, fps - 1), Int(frac * Double(max(1, fps))))
        next.timecode = String(format: "%02d:%02d:%02d:%02d", hh, mm, ss, ff)

        let rawBat = UIDevice.current.batteryLevel
        next.batteryPct = rawBat >= 0 ? Int(rawBat * 100) : 92
        switch ProcessInfo.processInfo.thermalState {
        case .nominal: next.tempC = 34
        case .fair: next.tempC = 40
        case .serious: next.tempC = 46
        case .critical: next.tempC = 52
        @unknown default: next.tempC = 36
        }

        if isDemoMode {
            demoPhaseCounter += 1
            let phase = Double(demoPhaseCounter) * 0.24
            next.bitrateMbps = max(2.0, bitrateMbps + sin(phase) * 0.9)
            let stabAdded = Double(stabilizationLevel.latencyHintMs) * 0.15
            next.latencyMs = 7.4 + stabAdded + cos(phase * 0.7) * 0.5
            next.jitterMs = 0.28 + abs(sin(phase * 0.5)) * 0.12
            next.lossPct = 0.0
            next.bufferPct = 98
            next.actualFps = Double(fps)
            next.micPeakDbfs = (isIntercomActive && (pttActive || latchActive)) ? Float(-10.0 + sin(phase * 2.2) * 7.0) : (isIntercomActive ? Float(-44.0 + sin(phase) * 4.0) : -60.0)
            next.ifbPeakDbfs = (isIntercomActive && ifbEnabled && directorSpeaking) ? Float(-12.0 + cos(phase * 1.9) * 6.0) : (isIntercomActive ? Float(-48.0 + cos(phase) * 3.0) : -60.0)
            next.histogram = (0..<24).map { i in
                let x = Double(i) / 23.0
                let shift = Double(exposureBias) * 0.09
                let bell = exp(-pow((x - (0.48 + shift)) * 3.1, 2.0)) * 0.82
                let ripple = sin(phase + Double(i) * 0.45) * 0.06
                return Float(max(0.05, min(0.98, bell + ripple)))
            }
            next.history.append(TelemetrySample(bitrateMbps: next.bitrateMbps, latencyMs: next.latencyMs, dropout: false))
            if next.history.count > 42 { next.history.removeFirst(next.history.count - 42) }
            telemetry = next
            return
        }

        // Read live Intercom V2 stats, Voice DSP NR attenuation, and audio peaks without blocking
        var icStats = LV_IntercomStats()
        var icMetrics = LV_IntercomVoiceMetrics()
        var nrDb: Float = 0.0
        var isChimeNow = false
        var hasIcHandle = false

        let bat = next.batteryPct
        let tmp = next.tempC
        tallyLock.lock()
        if let th = tallyHandle {
            lv_tally_intercom_update_camera_telemetry(th, UInt8(clamping: bat), Int8(clamping: tmp))
        }
        if let ih = intercomHandle {
            lv_tally_intercom_update_camera_telemetry(ih, UInt8(clamping: bat), Int8(clamping: tmp))
        }
        if let vh = intercomHandle ?? tallyHandle {
            hasIcHandle = true
            _ = lv_tally_intercom_get_stats(vh, &icStats)
            _ = lv_intercom_get_voice_metrics(vh, &icMetrics)
            nrDb = lv_intercom_get_nr_reduction_db(vh)
            isChimeNow = (lv_intercom_is_chime_active(vh) != 0)
        }
        tallyLock.unlock()

        if hasIcHandle && isIntercomActive {
            let nowWall = CACurrentMediaTime()
            let dt = max(0.05, nowWall - prevIntercomRateTime)
            let dtx = icMetrics.tx_bytes >= prevIntercomTxBytes ? (icMetrics.tx_bytes - prevIntercomTxBytes) : 0
            let drx = icMetrics.rx_bytes >= prevIntercomRxBytes ? (icMetrics.rx_bytes - prevIntercomRxBytes) : 0
            prevIntercomTxBytes = icMetrics.tx_bytes
            prevIntercomRxBytes = icMetrics.rx_bytes
            prevIntercomRateTime = nowWall

            next.micPeakDbfs = max(-60.0, icStats.tx_peak_dbfs)
            next.ifbPeakDbfs = intercomAudio.ifbPeakDbfs
            if chimeActive != isChimeNow { chimeActive = isChimeNow }
            intercomStats = IntercomVoiceStats(
                txKbps: Double(dtx) * 8.0 / (dt * 1000.0),
                rxKbps: Double(drx) * 8.0 / (dt * 1000.0),
                txPackets: icStats.tx_packets,
                rxPackets: icStats.rx_packets,
                fecRecovered: icMetrics.fec_recovered,
                plcConcealed: icMetrics.plc_concealed,
                duplicatesDropped: icStats.duplicates_dropped,
                bitrateKbps: Int(icMetrics.bitrate_bps / 1000),
                frameMs: Int(icMetrics.frame_ms),
                nrReductionDb: nrDb
            )
        } else {
            next.micPeakDbfs = intercomAudio.micPeakDbfs
            next.ifbPeakDbfs = intercomAudio.ifbPeakDbfs
            if chimeActive { chimeActive = false }
        }

        var ust = LV_IosUllcTxStats()
        var gotUllcStats = false
        if codec == .ullc && ullcTxLock.try() {
            if let utx = ullcTxHandle, lv_ios_ullc_tx_is_running(utx) != 0 {
                gotUllcStats = (lv_ios_ullc_tx_get_stats(utx, &ust) == LV_OK.rawValue)
            }
            ullcTxLock.unlock()
        }

        var st = LV_StreamStats()
        var gotStats = false
        if !gotUllcStats && senderLock.try() {
            if let s = senderHandle {
                gotStats = (lv_sender_get_stream_stats(s, &st) == LV_OK.rawValue)
            }
            senderLock.unlock()
        }

        if gotUllcStats {
            let newTally: ProTallyState = (ust.last_tally_on_air != 0) ? .program : .preview
            let nowNs = DispatchTime.now().uptimeNanoseconds
            tallySrcUllc = TallySourceReg(state: newTally, lastRxMonoNs: nowNs)
            let arbitrated = resolveArbitratedTally(nowNs: nowNs)
            if isStreaming && tallyState != arbitrated {
                tallyState = arbitrated
            }
            let localMs = ust.t_hal_p50_ms + ust.avg_b0_ready_ms
            next.bitrateMbps = ust.inst_bitrate_mbps
            next.latencyMs = localMs
            next.lossPct = 0.0
            next.actualFps = ust.sensor_fps > 1.0 ? ust.sensor_fps : 60.0
            next.codecBackend = ust.thermal_state >= 2 ? "Apple Metal ULLC v12.2 (1/8 Thermal)" : "Apple Metal ULLC v12.2"
            next.ullcEpochId = ust.active_epoch_id
            next.ullcCleanSlots = Int(ust.clean_slot_count)
            next.ullcHalP50Ms = ust.t_hal_p50_ms
            next.ullcMetalMs = ust.avg_metal_gpu_ms
            next.ullcQueueMs = ust.t_queue_p50_ms
            next.ullcRttMs = ust.rtt_p50_ms
            next.ullcAwdlSurvived = ust.awdl_excursions_observed
            next.ullcWarmStandby = (ust.warm_standby != 0)
            next.ullcThermalSevere = (ust.thermal_state >= 2)
            next.history.append(TelemetrySample(bitrateMbps: ust.inst_bitrate_mbps, latencyMs: localMs, dropout: false))
            if next.history.count > 42 { next.history.removeFirst(next.history.count - 42) }

            ullcEpochTickCounter += 1
            if ullcEpochTickCounter >= 4 {
                ullcEpochTickCounter = 0
                broadcastCurrentUllcEpochInfo()
            }
        } else if gotStats {
            captureLagLock.lock()
            let capLag = _smoothedCaptureLagMs
            captureLagLock.unlock()
            let totalLocalMs = st.encode_ms + ((capLag > 0.0 && capLag < 5000.0) ? capLag : 0.0)
            next.bitrateMbps = st.bitrate_mbps
            next.latencyMs = totalLocalMs
            next.lossPct = st.packet_loss_pct
            next.actualFps = st.fps
            next.codecBackend = withUnsafePointer(to: st.codec_backend) {
                $0.withMemoryRebound(to: CChar.self, capacity: 64) { String(cString: $0) }
            }
            next.history.append(TelemetrySample(bitrateMbps: st.bitrate_mbps, latencyMs: totalLocalMs, dropout: st.fps < Double(fps) * 0.85))
            if next.history.count > 42 { next.history.removeFirst(next.history.count - 42) }
        } else if !isStreaming {
            next.bitrateMbps = 0.0
            next.latencyMs = 0.0
            next.actualFps = 0.0
        }

        // Single atomic SwiftUI @Published update per tick!
        telemetry = next
    }

    // MARK: - ULLC Lab (Gate M1) 420f Raw Capture & Intrinsic Matrix Configuration

    private nonisolated(unsafe) var ullcLabOrientationLocked: Bool = false

    func prepareForUllcLabCapture(
        enable: Bool,
        lock10msShutter: Bool,
        isoOverride: Float,
        completion: @escaping @Sendable (Bool, Bool, Int, Int, Int, Int64, Float, Float, Float) -> Void
    ) {
        let fallbackFps = max(30, fps)
        sessionQueue.async { [weak self] in
            guard let self else {
                completion(false, false, 0, 0, 60, 0, 0, 0, 0)
                return
            }
            guard !self.configuredMultiCam, let cam = self.primaryDevice else {
                completion(false, false, 0, 0, 60, 0, 0, 0, 0)
                return
            }

            self.ullcLabOrientationLocked = enable

            // Read converged AE exposure duration & ISO BEFORE switching format or locking custom 10ms shutter!
            let preAeSec = CMTimeGetSeconds(cam.exposureDuration)
            let preAeIso = cam.iso

            self.singleSession.beginConfiguration()
            // Guarantee exact 1920x1080 60fps wide-FOV SDR format even if user had 720p/4K/30fps active in UI
            let curDims = CMVideoFormatDescriptionGetDimensions(cam.activeFormat.formatDescription)
            let curSupports60 = cam.activeFormat.videoSupportedFrameRateRanges.contains {
                $0.minFrameRate <= 60.01 && $0.maxFrameRate >= 59.99
            }
            if enable && (curDims.width != 1920 || curDims.height != 1080 || !curSupports60) {
                if let picked = Self.selectOptimalFormat(for: cam, targetRes: .fhd1080, targetFps: 60, targetStab: .off) {
                    if self.singleSession.sessionPreset != .inputPriority {
                        self.singleSession.sessionPreset = .inputPriority
                    }
                    Self.applyFormatAndFrameRate(to: cam, format: picked.format, targetFps: 60, hwZoom: 1.0)
                }
            }

            for out in self.singleSession.outputs {
                if let vOut = out as? AVCaptureVideoDataOutput {
                    let pf = enable
                        ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                        : kCVPixelBufferPixelFormatTypeKey_Default420v
                    vOut.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String: pf]
                }
                if let conn = out.connection(with: .video) {
                    // Force unrotated native CMOS sensor orientation (.landscapeRight = 1920x1080, cx~960, cy~540)
                    // so rolling shutter runs strictly along horizontal rows y=0..1079 and fast whips never resize mid-take!
                    if enable && conn.isVideoOrientationSupported {
                        conn.videoOrientation = .landscapeRight
                    }
                    if conn.isVideoStabilizationSupported {
                        conn.preferredVideoStabilizationMode = .off
                    }
                    if conn.isCameraIntrinsicMatrixDeliverySupported {
                        conn.isCameraIntrinsicMatrixDeliveryEnabled = enable
                    }
                }
            }
            self.singleSession.commitConfiguration()

            if (try? cam.lockForConfiguration()) != nil {
                if #available(iOS 18.0, *) {
                    if cam.activeFormat.isAutoVideoFrameRateSupported && cam.isAutoVideoFrameRateEnabled {
                        cam.isAutoVideoFrameRateEnabled = false
                    }
                }
                if cam.isGeometricDistortionCorrectionSupported && cam.isGeometricDistortionCorrectionEnabled {
                    cam.isGeometricDistortionCorrectionEnabled = false
                }
                let frameDur = CMTimeMake(value: 1, timescale: 60)
                let supports60 = cam.activeFormat.videoSupportedFrameRateRanges.contains {
                    $0.minFrameRate <= 60.01 && $0.maxFrameRate >= 59.99
                }
                if supports60 {
                    cam.activeVideoMinFrameDuration = frameDur
                    cam.activeVideoMaxFrameDuration = frameDur
                }
                if lock10msShutter && cam.isExposureModeSupported(.custom) {
                    let minD = cam.activeFormat.minExposureDuration
                    let maxD = cam.activeFormat.maxExposureDuration
                    var targetDur = CMTimeMake(value: 1, timescale: 100) // 10.0 ms
                    if CMTimeCompare(targetDur, minD) < 0 { targetDur = minD }
                    if CMTimeCompare(targetDur, maxD) > 0 { targetDur = maxD }
                    // Photometric exposure invariant: ISO_locked = clamp(AE_ISO * (AE_exp / 10ms), minISO, maxISO)
                    let targetSec = CMTimeGetSeconds(targetDur)
                    let curSec = (preAeSec > 0.00001) ? preAeSec : CMTimeGetSeconds(cam.exposureDuration)
                    let curIso = (preAeIso > 1.0) ? preAeIso : cam.iso
                    let equivIso = (curSec > 0.0 && targetSec > 0.0)
                        ? (curIso * Float(curSec / targetSec))
                        : isoOverride
                    let clampedIso = min(max(equivIso, cam.activeFormat.minISO), cam.activeFormat.maxISO)
                    cam.setExposureModeCustom(duration: targetDur, iso: clampedIso, completionHandler: nil)
                } else if cam.isExposureModeSupported(.locked) {
                    // Scene 4 (Low-Light): lock converged AE so brightness neither crushes at 10ms nor drifts mid-take
                    cam.exposureMode = .locked
                } else if cam.isExposureModeSupported(.continuousAutoExposure) {
                    cam.exposureMode = .continuousAutoExposure
                }
                // Lock AF & AWB at currently converged values to prevent focus breathing (delta f_t)
                // and Cb/Cr white-balance drift into base layer L0 during 6s field takes.
                if cam.isFocusModeSupported(.locked) {
                    cam.setFocusModeLocked(lensPosition: AVCaptureDevice.currentLensPosition, completionHandler: nil)
                }
                if cam.isWhiteBalanceModeSupported(.locked) {
                    cam.whiteBalanceMode = .locked
                }
                cam.unlockForConfiguration()
            }

            // Read actual delivered pixel buffer dimensions (1920x1080 under .landscapeRight)
            var outW = 1920
            var outH = 1080
            let dims = CMVideoFormatDescriptionGetDimensions(cam.activeFormat.formatDescription)
            if dims.width > 0 && dims.height > 0 {
                var portrait = false
                for out in self.singleSession.outputs {
                    if let conn = out.connection(with: .video) {
                        portrait = (conn.videoOrientation == .portrait || conn.videoOrientation == .portraitUpsideDown)
                    }
                }
                outW = Int(portrait ? dims.height : dims.width)
                outH = Int(portrait ? dims.width : dims.height)
            }
            // Hardware Sensor-Shift OIS on iPhone wide lens is optical and remains physically active even with EIS .off
            let hasHwOis = cam.activeFormat.isVideoStabilizationModeSupported(.standard)
            let effFps = (cam.activeVideoMinFrameDuration.timescale > 0 && cam.activeVideoMinFrameDuration.value > 0)
                ? Int((Double(cam.activeVideoMinFrameDuration.timescale) / Double(cam.activeVideoMinFrameDuration.value)).rounded())
                : fallbackFps
            // Allow 220 ms (~13 frames) for AVFoundation 420f switch, custom 10ms/ISO_locked sensor integration,
            // and VCM focus lock to settle completely before frame 0 enters the raw capture ring!
            self.sessionQueue.asyncAfter(deadline: .now() + 0.22) {
                let settledExpNs = Int64((CMTimeGetSeconds(cam.exposureDuration) * 1e9).rounded())
                completion(true, hasHwOis, outW, outH, max(1, effFps), settledExpNs, cam.iso, cam.lensPosition, 5.1)
            }
        }
    }

    func restoreFromUllcLabCapture() {
        let targetStab = stabilizationLevel
        let restoreOrient = currentVideoOrientation()
        let restoreRes = resolution
        let restoreFps = fps
        sessionQueue.async { [weak self] in
            guard let self else { return }
            self.ullcLabOrientationLocked = false
            self.singleSession.beginConfiguration()
            if let cam = self.primaryDevice,
               let picked = Self.selectOptimalFormat(for: cam, targetRes: restoreRes, targetFps: restoreFps, targetStab: targetStab) {
                Self.applyFormatAndFrameRate(to: cam, format: picked.format, targetFps: picked.effectiveFps)
            }
            for out in self.singleSession.outputs {
                if let vOut = out as? AVCaptureVideoDataOutput {
                    let pf: OSType = self.configuredUllcMode
                        ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                        : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
                    vOut.videoSettings = [kCVPixelBufferPixelFormatTypeKey as String: pf]
                }
                if let conn = out.connection(with: .video) {
                    if conn.isVideoOrientationSupported {
                        conn.videoOrientation = restoreOrient
                    }
                    if let cam = self.primaryDevice {
                        let res = Self.resolveAVStabilizationMode(for: targetStab, format: cam.activeFormat)
                        Self.applyOutputConnectionStabilization(conn, mode: res.mode, wantIntrinsicMatrixWhenOff: self.configuredUllcMode)
                    }
                }
            }
            for conn in self.singleSession.connections where conn.videoPreviewLayer != nil {
                Self.applyPreviewConnectionStabilization(conn, level: targetStab, format: self.primaryDevice?.activeFormat)
            }
            self.singleSession.commitConfiguration()

            // Restore the operator's own AE/AF/AWB choices (manual ISO / MF / WB) instead of forcing continuous auto.
            Task { @MainActor [weak self] in
                self?.applyManualCameraControls()
            }
        }
        // Gate M6 CLI On-Device Certification & Live Radio Harness (`xcrun devicectl device process launch --console`)
    }

    func runCliM6SelfTest(exitAfter: Bool) {
        // Long GPU metrology runs: keep the screen awake so iOS auto-lock does not drop the devicectl tunnel (4016).
        UIApplication.shared.isIdleTimerDisabled = true
        statusText = "Running Gate M6 Silicon T30 + AWDL T31 Self-Test…"
        DispatchQueue.global(qos: .userInteractive).async { [weak self] in
            let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first
            let comboUrl = docs?.appendingPathComponent("pair_combo_a15.bin")
            let hasCombo = comboUrl.map { FileManager.default.fileExists(atPath: $0.path) } ?? false
            let comboPath = hasCombo ? comboUrl!.path : ""

            var buf = [CChar](repeating: 0, count: 16_384)
            let rc: Int32 = comboPath.withCString { cPath in
                lv_ios_ullc_run_m6_selftest(hasCombo ? cPath : nil, &buf, buf.count)
            }
            let report = String(cString: buf)
            print("=== GATE M6 ON-DEVICE SELFTEST REPORT (rc=\(rc)) ===")
            print(report)
            print("=== END GATE M6 ON-DEVICE SELFTEST REPORT ===")
            fflush(stdout)

            if let docs {
                let outUrl = docs.appendingPathComponent("m6_selftest_report.txt")
                try? "rc=\(rc)\n\(report)".write(to: outUrl, atomically: true, encoding: .utf8)
            }
            Task { @MainActor [weak self] in
                self?.statusText = (rc == 0) ? "PASS: Gate M6 T30 + T31" : "FAIL: Gate M6 T30/T31 (rc=\(rc))"
                if exitAfter {
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.35) {
                        Darwin.exit(rc == 0 ? 0 : 2)
                    }
                }
            }
        }
    }

    /// Live-exam telemetry for OBS/LVSP-driven ULLC (Gate M5.2): with `--ullc-telemetry-log` the app appends one
    /// line per second (wall clock + TX summary) to Documents/ullc_live_tx_log.txt while a ULLC TX runs.
    /// `--lens-cycle-at HH:mm:ss` switches 0.5x, Front and back to 1x at that local time (+0 / +5 / +10 s), so a
    /// scripted exam can check epoch_id without anyone touching the phone. Never active without the arguments.
    func startExamTelemetryIfRequested() {
        let args = CommandLine.arguments
        guard args.contains("--ullc-telemetry-log") else { return }
        var lensAt: Date?
        if let i = args.firstIndex(of: "--lens-cycle-at"), i + 1 < args.count {
            let f = DateFormatter()
            f.dateFormat = "HH:mm:ss"
            if let t = f.date(from: args[i + 1]) {
                let cal = Calendar.current
                let hms = cal.dateComponents([.hour, .minute, .second], from: t)
                lensAt = cal.date(bySettingHour: hms.hour ?? 0, minute: hms.minute ?? 0, second: hms.second ?? 0, of: Date())
            }
        }
        UIApplication.shared.isIdleTimerDisabled = true
        Task { @MainActor [weak self] in
            let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first
            let logUrl = docs?.appendingPathComponent("ullc_live_tx_log.txt")
            if let logUrl { try? Data().write(to: logUrl) }
            let tf = DateFormatter()
            tf.dateFormat = "HH:mm:ss.SSS"
            var lensStep = 0
            while true {
                try? await Task.sleep(nanoseconds: 1_000_000_000)
                guard let self else { return }
                if let lensAt {
                    let dt = Date().timeIntervalSince(lensAt)
                    if lensStep == 0 && dt >= 0 { self.selectLens(.ultraWide); lensStep = 1 }
                    else if lensStep == 1 && dt >= 5 { self.selectLens(.front); lensStep = 2 }
                    else if lensStep == 2 && dt >= 10 { self.selectLens(.wide); lensStep = 3 }
                }
                var sumBuf = [CChar](repeating: 0, count: 512)
                var ust = LV_IosUllcTxStats()
                var have = false
                self.ullcTxLock.lock()
                if let utx = self.ullcTxHandle, lv_ios_ullc_tx_is_running(utx) != 0 {
                    _ = lv_ios_ullc_tx_format_summary(utx, &sumBuf, sumBuf.count)
                    have = (lv_ios_ullc_tx_get_stats(utx, &ust) == LV_OK.rawValue)
                }
                self.ullcTxLock.unlock()
                guard have, let logUrl else { continue }
                let line = String(
                    format: "%@ %@ | ctrl_rx=%llu (dscp48=%llu) | idr=%llu | drop_busy=%llu | lens=%d\n",
                    tf.string(from: Date()),
                    String(cString: sumBuf),
                    ust.ctrl_cs6_rx,
                    ust.ctrl_dscp48_rx,
                    ust.idr_frames_sent,
                    ust.frames_dropped_busy,
                    lensStep
                )
                if let h = try? FileHandle(forWritingTo: logUrl) {
                    h.seekToEndOfFile()
                    h.write(Data(line.utf8))
                    try? h.close()
                }
            }
        }
    }

    func runCliM6LiveTx(
        dstIp: String,
        dstPort: Int,
        durationSec: Int,
        auditHash: Bool,
        lensCycle: Bool,
        exitAfter: Bool
    ) {
        UIApplication.shared.isIdleTimerDisabled = true
        ullcAuditSlotHash = auditHash
        destIp = dstIp
        userManuallyPickedIp = true
        videoPort = dstPort
        codec = .ullc
        resolution = .fhd1080
        fps = 60
        // `--fixed-35m`: plain 35 Mbps profile (no Auto-Tally 35/12 switching) for Gate M6.2 Mode C metrology.
        ullcBitrateProfile = CommandLine.arguments.contains("--fixed-35m") ? .mbps35 : .autoTally
        tallyState = .program
        ensureUllcCamServerStarted()
        startLiveStreaming()
        if ullcTxHandle == nil {
            print("[WARN] runCliM6LiveTx startLiveStreaming did not attach ullcTxHandle (status=\(statusText), dst=\(dstIp):\(dstPort))")
            fflush(stdout)
        }

        Task { @MainActor [weak self] in
            guard let self else { return }
            let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first
            var logLines: [String] = []
            let totalSecs = durationSec > 0 ? durationSec : 3600
            for sec in 1...totalSecs {
                try? await Task.sleep(nanoseconds: 1_000_000_000)
                if lensCycle {
                    if sec == 4 { self.selectLens(.ultraWide) }
                    else if sec == 8 { self.selectLens(.front) }
                    else if sec == 12 { self.selectLens(.wide) }
                }
                var sumBuf = [CChar](repeating: 0, count: 512)
                var ust = LV_IosUllcTxStats()
                self.ullcTxLock.lock()
                if let utx = self.ullcTxHandle {
                    _ = lv_ios_ullc_tx_format_summary(utx, &sumBuf, sumBuf.count)
                    _ = lv_ios_ullc_tx_get_stats(utx, &ust)
                }
                self.ullcTxLock.unlock()
                let line = String(
                    format: "[t=%02ds] %@ | ctrl_rx=%llu (dscp48=%llu) | idr=%llu | hash_err=%llu | drop_busy=%llu | q_p95=%.3f ms | hal_p95=%.2f ms",
                    sec,
                    String(cString: sumBuf),
                    ust.ctrl_cs6_rx,
                    ust.ctrl_dscp48_rx,
                    ust.idr_frames_sent,
                    ust.hash_mismatches,
                    ust.frames_dropped_busy,
                    ust.t_queue_p95_ms,
                    ust.t_hal_p95_ms
                )
                print(line)
                fflush(stdout)
                logLines.append(line)
                if let docs {
                    let logUrl = docs.appendingPathComponent("m6_live_tx_log.txt")
                    try? logLines.joined(separator: "\n").write(to: logUrl, atomically: true, encoding: .utf8)
                }
            }
            if durationSec > 0 {
                self.stopStreaming(keepPreview: false)
                if exitAfter {
                    try? await Task.sleep(nanoseconds: 300_000_000)
                    Darwin.exit(0)
                }
            }
        }
    }
}

private let kCVPixelBufferPixelFormatTypeKey_Default420v = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange

extension CameraEngine: AVCaptureVideoDataOutputSampleBufferDelegate {
    nonisolated func captureOutput(_ output: AVCaptureOutput, didOutput sampleBuffer: CMSampleBuffer, from connection: AVCaptureConnection) {
        let hostClk = CMClockGetHostTimeClock()
        let cbTime = CMClockGetTime(hostClk)
        let cbHostNs: Int64 = (CMTIME_IS_VALID(cbTime) && cbTime.timescale > 0)
            ? Int64((Double(cbTime.value) * 1_000_000_000.0) / Double(cbTime.timescale))
            : 0
        guard let pb = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }

        // Measure true AVFoundation capture-to-delegate pipeline delay (exposes Apple EIS lookahead buffer!)
        let syncClk = configuredMultiCam ? multiCamSession?.synchronizationClock : singleSession.synchronizationClock
        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        if CMTIME_IS_NUMERIC(pts) {
            let clk = syncClk ?? hostClk
            let lagMs = CMTimeGetSeconds(CMTimeSubtract(CMClockGetTime(clk), pts)) * 1000.0
            if lagMs.isFinite && lagMs >= 0.0 && lagMs < 5000.0 && captureLagLock.try() {
                _smoothedCaptureLagMs = (_smoothedCaptureLagMs <= 0.1) ? lagMs : (_smoothedCaptureLagMs * 0.82 + lagMs * 0.18)
                captureLagLock.unlock()
            }
        }

        // ULLC Lab (Gate M1) raw 420f + intrinsic matrix tap (works offline even when not streaming)
        if UllcLabFastSink.shared.isActive {
            if let cam = primaryDevice {
                let expNs = Int64((CMTimeGetSeconds(cam.exposureDuration) * 1e9).rounded())
                UllcLabFastSink.shared.updateLiveLensTelemetry(
                    exposureNs: expNs,
                    iso: cam.iso,
                    lensPos: cam.lensPosition
                )
            }
            UllcLabFastSink.shared.handleSampleBuffer(sampleBuffer, syncClock: syncClk)
        } else {
            UllcLabFastSink.shared.samplePreviewPhotometry(pb: pb, device: primaryDevice)
        }

        // Gate M6 Zero-Copy `'420f'` `CMSampleBufferRef` -> Apple Metal ULLC v12.2 Fast Path (1-slot drop-oldest mailbox!)
        ullcTxLock.lock()
        let activeUllc = ullcTxHandle
        if let utx = activeUllc {
            let cam = primaryDevice
            let expNs: Int64 = cam.map { Int64((CMTimeGetSeconds($0.exposureDuration) * 1e9).rounded()) } ?? 8_333_333
            let isoVal: Float = cam?.iso ?? 100.0
            let isFront: Int32 = (configuredLensKey == "front") ? 1 : 0
            let sbPtr = Unmanaged.passUnretained(sampleBuffer).toOpaque()
            let clkPtr = syncClk.map { Unmanaged.passUnretained($0).toOpaque() }
            _ = lv_ios_ullc_tx_push_sample_buffer(
                utx,
                sbPtr,
                clkPtr,
                cbHostNs,
                expNs,
                isoVal,
                0.0, 0.0, 0.0, 0.0,
                isFront
            )
            ullcTxLock.unlock()
            return
        }
        ullcTxLock.unlock()

        let w = Int32(CVPixelBufferGetWidth(pb))
        let h = Int32(CVPixelBufferGetHeight(pb))
        let cbHostU64: UInt64 = cbHostNs > 0 ? UInt64(cbHostNs) : DispatchTime.now().uptimeNanoseconds
        // Convert hardware CMSampleBuffer PTS (or host monotonic clock) to monotonic microseconds.
        let ptsMonoUs: UInt64 = {
            if CMTIME_IS_NUMERIC(pts) {
                let sec = CMTimeGetSeconds(pts)
                if sec.isFinite && sec > 0.0 {
                    return UInt64(sec * 1_000_000.0)
                }
            }
            return cbHostU64 / 1000
        }()
        let tsUs = UInt32(truncatingIfNeeded: ptsMonoUs)

        senderLock.lock()
        defer { senderLock.unlock() }
        guard let s = senderHandle else { return }

        // Forward live color range (420v Limited vs 420f Full), ISO, exposure-derived actual FPS, and image profile (~4 Hz)
        if cbHostU64 >= lastCaptureTelemetryNs + 250_000_000 {
            lastCaptureTelemetryNs = cbHostU64
            let pixFmt = CVPixelBufferGetPixelFormatType(pb)
            let isLimited: UInt8 = (pixFmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
                ? UInt8(LV_COLOR_RANGE_LIMITED)
                : UInt8(LV_COLOR_RANGE_FULL)
            let isoU32: UInt32 = primaryDevice.map { UInt32(max(0, Int($0.iso.rounded()))) } ?? 0
            let expSec: Double = primaryDevice.map { CMTimeGetSeconds($0.exposureDuration) } ?? 0.0
            let targetFps: Double = Double(configuredFps > 0 ? configuredFps : 30)
            let actualFps: Double = (expSec.isFinite && expSec > 0.004)
                ? min(targetFps, max(15.0, 1.0 / expSec))
                : targetFps
            _ = lv_sender_set_capture_telemetry(s, imageProfileRaw, isLimited, isoU32, actualFps)

            // Symmetric Return 3-State Tally polled from media TX socket (zero :5022 dependency)
            var symTally: UInt8 = 0
            var symAgeMs: UInt64 = 0
            if lv_sender_get_tally_state(s, &symTally, &symAgeMs) == 1 && symAgeMs < 3000 {
                let mapped = ProTallyState(rawValue: Int(symTally)) ?? .standby
                Task { @MainActor [weak self] in
                    if let self, self.tallyState != mapped {
                        self.tallyState = mapped
                    }
                }
            }
        }

        let nativeRc = lv_sender_push_cvpixelbuffer(s, Unmanaged.passUnretained(pb).toOpaque(), w, h, tsUs)
        if nativeRc == LV_ERR_UNSUPPORTED.rawValue {
            CVPixelBufferLockBaseAddress(pb, .readOnly)
            defer { CVPixelBufferUnlockBaseAddress(pb, .readOnly) }
            guard let p0 = CVPixelBufferGetBaseAddressOfPlane(pb, 0)?.assumingMemoryBound(to: UInt8.self),
                  let p1 = CVPixelBufferGetBaseAddressOfPlane(pb, 1)?.assumingMemoryBound(to: UInt8.self) else { return }
            let s0 = Int32(CVPixelBufferGetBytesPerRowOfPlane(pb, 0))
            let s1 = Int32(CVPixelBufferGetBytesPerRowOfPlane(pb, 1))
            _ = lv_sender_push_cvpixelbuffer_planes(s, p0, s0, p1, s1, w, h, Int32(LV_PIXEL_FORMAT_NV12.rawValue), tsUs)
        }
    }
}
