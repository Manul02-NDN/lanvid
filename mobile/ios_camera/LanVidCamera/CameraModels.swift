import Foundation
import SwiftUI

enum ProTallyState: Int, CaseIterable, Codable {
    case standby = 0
    case preview = 1
    case program = 2

    var badgeText: String {
        switch self {
        case .program: return tr("В ефірі", "ON AIR")
        case .preview: return tr("Прев'ю", "PREVIEW")
        case .standby: return tr("Очікування", "STANDBY")
        }
    }

    var shortCode: String {
        switch self {
        case .program: return "PGM"
        case .preview: return "PVW"
        case .standby: return "STBY"
        }
    }

    var accentColor: Color {
        switch self {
        case .program: return CineTheme.tallyRed
        case .preview: return CineTheme.tallyGreen
        case .standby: return CineTheme.slate
        }
    }
}

enum PipelineProfileMode: Int, CaseIterable, Identifiable, Codable {
    case stageUll = 0
    case broadcastHq = 1

    var id: Int { rawValue }

    var title: String {
        switch self {
        case .stageUll:
            return tr("Сцена / Ультранизька (<= 20 мс)", "Stage / Ultra-Low (<= 20 ms)")
        case .broadcastHq:
            return tr("Ефір HQ / Макс. якість (<= 100 мс)", "Broadcast HQ / Max Quality (<= 100 ms)")
        }
    }
}

enum ImageProfileMode: Int, CaseIterable, Identifiable, Codable {
    case lowLightClean = 0
    case studioSharp = 1
    case hardwareHevc = 2

    var id: Int { rawValue }

    var title: String {
        switch self {
        case .lowLightClean:
            return tr("Чиста картинка / Слабке світло (Auto 3DNR)", "Low-Light Clean (Auto 3DNR)")
        case .studioSharp:
            return tr("Студія / Макс. різкість", "Studio / Max Sharpness")
        case .hardwareHevc:
            return tr("Апаратний HEVC", "Hardware HEVC")
        }
    }
}

enum CineLens: String, CaseIterable, Identifiable, Codable {
    case ultraWide = "0.5x"
    case wide = "1x"
    case tele = "2x"
    case tele3x = "3x"
    case front = "Front"
    var id: String { rawValue }

    var displayLabel: String {
        switch self {
        case .front: return tr("Фронт", "Front")
        default: return rawValue
        }
    }

    var targetDisplayZoom: CGFloat {
        switch self {
        case .ultraWide: return 0.5
        case .wide: return 1.0
        case .tele: return 2.0
        case .tele3x: return 3.0
        case .front: return 1.0
        }
    }
}

/// Multi-level hardware video stabilization (AVFoundation AVCaptureVideoStabilizationMode).
enum StabilizationLevel: String, CaseIterable, Identifiable, Codable {
    case off = "off"
    case standard = "standard"
    case cinematic = "cinematic"
    case active = "active"
    case ultra = "ultra"

    var id: String { rawValue }

    var title: String {
        switch self {
        case .off: return tr("Вимк.", "Off")
        case .standard: return tr("Лайт", "Low-Lat")
        case .cinematic: return tr("Станд.", "Standard")
        case .active: return tr("Кіно", "Cinema")
        case .ultra: return tr("Макс", "Ultra")
        }
    }

    var shortBadge: String {
        switch self {
        case .off: return tr("OIS 0 мс", "OIS 0 ms")
        case .standard: return tr("EIS ~30 мс", "EIS ~30 ms")
        case .cinematic: return tr("EIS ~90 мс", "EIS ~90 ms")
        case .active: return tr("Кіно ~0.5 с", "Cine ~0.5 s")
        case .ultra: return tr("Макс ~1.8 с!", "Max ~1.8 s!")
        }
    }

    var subtitle: String {
        switch self {
        case .off:
            return tr("Апаратна OIS · 0 мс буфера · найкраще для Live", "Hardware OIS · 0 ms buffer · best for Live")
        case .standard:
            return tr("Низька затримка EIS · ~5% кроп · +20–35 мс (Live)", "Low-latency EIS · ~5% crop · +20–35 ms (Live)")
        case .cinematic:
            return tr("Стандартна EIS · ~10% кроп · +70–100 мс (Live)", "Standard EIS · ~10% crop · +70–100 ms (Live)")
        case .active:
            return tr("Кіно-буфер Apple · ~12% кроп · +0.4–0.6 с затримки", "Apple Cinema buffer · ~12% crop · +0.4–0.6 s delay")
        case .ultra:
            return tr("Максимальний буфер Apple · +1.5–2.0 с затримки (не для Live!)", "Apple Max lookahead · +1.5–2.0 s delay (not for Live!)")
        }
    }

    var systemIcon: String {
        switch self {
        case .off: return "bolt.horizontal"
        case .standard: return "gyroscope"
        case .cinematic: return "video.badge.checkmark"
        case .active: return "film"
        case .ultra: return "exclamationmark.triangle"
        }
    }

    var cropPercent: Int {
        switch self {
        case .off: return 0
        case .standard: return 5
        case .cinematic: return 10
        case .active: return 12
        case .ultra: return 20
        }
    }

    var latencyHintMs: Int {
        switch self {
        case .off: return 0
        case .standard: return 30
        case .cinematic: return 90
        case .active: return 500
        case .ultra: return 1800
        }
    }

    var levelProgress: Double {
        switch self {
        case .off: return 0.0
        case .standard: return 0.28
        case .cinematic: return 0.54
        case .active: return 0.78
        case .ultra: return 1.0
        }
    }
}

/// Active drawer panel in the LanVid Studio bottom dock.
enum StudioDrawerTab: String, CaseIterable, Identifiable {
    case camera
    case quality
    case monitor
    case devices

    var id: String { rawValue }

    var title: String {
        switch self {
        case .camera: return tr("Камера", "Camera")
        case .quality: return tr("Якість", "Quality")
        case .monitor: return tr("Монітор", "Monitor")
        case .devices: return tr("Мережа", "Devices")
        }
    }

    var icon: String {
        switch self {
        case .camera: return "camera.aperture"
        case .quality: return "slider.horizontal.3"
        case .monitor: return "waveform.path.ecg"
        case .devices: return "desktopcomputer"
        }
    }
}

enum CineResolution: String, CaseIterable, Identifiable, Codable {
    case hd720 = "720p"
    case fhd1080 = "1080p"
    case uhd4k = "4K"
    var id: String { rawValue }

    var width: Int32 {
        switch self {
        case .uhd4k: return 3840
        case .fhd1080: return 1920
        case .hd720: return 1280
        }
    }

    var height: Int32 {
        switch self {
        case .uhd4k: return 2160
        case .fhd1080: return 1080
        case .hd720: return 720
        }
    }
}

enum CineCodec: String, CaseIterable, Identifiable, Codable {
    case ullc = "ULLC v12.2 (Ultra-Low Latency)"
    case hevc = "H.265 (HEVC)"
    case h264 = "H.264 (AVC)"
    case dct  = "LanVid DCT"
    var id: String { rawValue }

    var shortName: String {
        switch self {
        case .ullc: return "ULLC"
        case .hevc: return "HEVC"
        case .h264: return "H.264"
        case .dct:  return "DCT"
        }
    }

    var lvCodecValue: Int32 {
        switch self {
        case .dct:  return 0
        case .h264: return 1
        case .hevc: return 2
        case .ullc: return 3
        }
    }
}

enum UllcBitrateProfile: String, CaseIterable, Identifiable, Codable {
    case autoTally = "auto_tally_35_12"
    case mbps6     = "6m"
    case mbps10    = "10m"
    case mbps15    = "15m"
    case mbps25    = "25m"
    case mbps35    = "35m"
    case mbps50    = "50m"
    case mbps65    = "65m"
    var id: String { rawValue }

    var displayTitle: String {
        switch self {
        case .autoTally: return tr("Авто Tally (40 / 12 Мбіт/с)", "Auto Tally (40 / 12 Mbps)")
        case .mbps6:     return tr("6 Мбіт/с (Економ Wi-Fi)", "6 Mbps (Eco Wi-Fi)")
        case .mbps10:    return tr("10 Мбіт/с (Легкий Wi-Fi)", "10 Mbps (Light Wi-Fi)")
        case .mbps15:    return tr("15 Мбіт/с (Стандарт Wi-Fi)", "15 Mbps (Standard Wi-Fi)")
        case .mbps25:    return tr("25 Мбіт/с", "25 Mbps")
        case .mbps35:    return tr("40 Мбіт/с (Студія HQ)", "40 Mbps (Studio HQ)")
        case .mbps50:    return tr("55 Мбіт/с", "55 Mbps")
        case .mbps65:    return tr("65 Мбіт/с (Максимум)", "65 Mbps (Max)")
        }
    }

    var onAirKbps: UInt32 {
        switch self {
        case .autoTally, .mbps35: return 40_000
        case .mbps6:              return 6_000
        case .mbps10:             return 10_000
        case .mbps15:             return 15_000
        case .mbps25:             return 25_000
        case .mbps50:             return 55_000
        case .mbps65:             return 65_000
        }
    }

    var previewKbps: UInt32 {
        self == .autoTally ? 12_000 : onAirKbps
    }

    static func closest(toKbps kbps: UInt32, autoTally: Bool) -> UllcBitrateProfile {
        if autoTally { return .autoTally }
        let fixed: [UllcBitrateProfile] = [.mbps6, .mbps10, .mbps15, .mbps25, .mbps35, .mbps50, .mbps65]
        return fixed.min(by: { abs(Int($0.onAirKbps) - Int(kbps)) < abs(Int($1.onAirKbps) - Int(kbps)) }) ?? .mbps35
    }
}

/// Three adaptive iPhone Duo working modes required for single-phone, multi-cam, and paired dual-iPhone workflows.
enum DuoMode: String, CaseIterable, Identifiable, Codable {
    case singleHUD = "single"
    case dualCamPIP = "dual_pip"
    case dualCamSplit = "dual_split"
    case duoCompanion = "duo_companion"

    var id: String { rawValue }

    var title: String {
        switch self {
        case .singleHUD: return tr("Стандартний HUD", "Single Cine HUD")
        case .dualCamPIP: return tr("Dual-Cam PIP", "Dual-Cam PIP")
        case .dualCamSplit: return tr("Dual-Cam 50/50", "Dual-Cam 50/50 Split")
        case .duoCompanion: return tr("iPhone Duo Пульт", "iPhone Duo Companion")
        }
    }

    var subtitle: String {
        switch self {
        case .singleHUD:
            return tr("Адаптивний кіновидошукач для будь-якого iPhone", "Adaptive cinema HUD for compact & Pro Max iPhones")
        case .dualCamPIP:
            return tr("Основна + фронтальна камера у віконці (MultiCam)", "Back + Front cameras Picture-in-Picture (MultiCam)")
        case .dualCamSplit:
            return tr("Розділений екран 50/50 з окремою експозицією", "50/50 split dual-camera capture with independent exposure")
        case .duoCompanion:
            return tr("Другий iPhone як пульт фокусу, Tally та інтеркому", "Second iPhone as wireless focus, Tally & intercom desk")
        }
    }

    var isMultiCam: Bool {
        self == .dualCamPIP || self == .dualCamSplit
    }
}

enum DuoRole: String, CaseIterable, Identifiable, Codable {
    case camA = "CAM A"
    case camB = "CAM B"
    case companion = "COMPANION"

    var id: String { rawValue }

    var displayName: String {
        switch self {
        case .camA: return "CAM A"
        case .camB: return "CAM B"
        case .companion: return tr("Режисер / Пульт", "Director Companion")
        }
    }
}

struct DiscoveredStudio: Identifiable, Equatable {
    var id: String { "\(host):\(videoPort)" }
    let name: String
    let host: String
    let videoPort: UInt16
    let tallyPort: UInt16
}

struct VideoDestination: Identifiable, Equatable, Codable {
    var id: String { "\(host):\(port)" }
    var host: String
    var port: UInt16
    var name: String
}

struct DiscoveredIntercomDesk: Identifiable, Equatable {
    var id: String { "\(host):\(port)" }
    let name: String
    let host: String
    let port: UInt16
    let isDedicated: Bool
}

struct IsolatedIntercomGroup: Identifiable, Equatable, Hashable {
    let id: UInt8
    let colorIdx: UInt8
    let memberCount: UInt8
    let speakingCount: UInt8
    let name: String

    var accentColor: Color {
        switch colorIdx % 8 {
        case 0: return Color(red: 0.39, green: 0.56, blue: 0.89) // Blue
        case 1: return Color(red: 0.41, green: 0.81, blue: 0.40) // Green
        case 2: return Color(red: 0.64, green: 0.42, blue: 0.96) // Purple
        case 3: return Color(red: 0.90, green: 0.63, blue: 0.26) // Amber
        case 4: return Color(red: 0.95, green: 0.37, blue: 0.36) // Red
        case 5: return Color(red: 0.18, green: 0.78, blue: 0.78) // Teal
        case 6: return Color(red: 0.92, green: 0.42, blue: 0.68) // Pink
        default: return Color(red: 0.48, green: 0.56, blue: 0.96) // Indigo
        }
    }
}

struct IntercomVoiceStats: Equatable {
    var txKbps: Double = 0.0
    var rxKbps: Double = 0.0
    var txPackets: UInt64 = 0
    var rxPackets: UInt64 = 0
    var fecRecovered: UInt64 = 0
    var plcConcealed: UInt64 = 0
    var duplicatesDropped: UInt64 = 0
    var bitrateKbps: Int = 16
    var frameMs: Int = 20
    var nrReductionDb: Float = 0.0
}

struct DuoPeerCamera: Identifiable, Equatable {
    var id: String { host }
    let host: String
    var name: String
    var role: DuoRole
    var tally: ProTallyState
    var timecode: String
    var focusPosition: Float
    var isoValue: Float
    var shutterAngle: Int
    var wbKelvin: Float
    var lastSeen: Date
}

struct TelemetrySample: Identifiable {
    let id = UUID()
    let bitrateMbps: Double
    let latencyMs: Double
    let dropout: Bool
}

struct TouchReticleState {
    var normalizedPoint: CGPoint = CGPoint(x: 0.5, y: 0.5)
    var visible: Bool = false
    var locked: Bool = false
    var adjustingExposure: Bool = false
    var adjustingFocus: Bool = false
    var adjustingZoom: Bool = false
    var toastText: String? = nil
    var toastIcon: String = "viewfinder"
}

struct CameraTelemetry {
    var timecode: String = "01:00:00:00"
    var bitrateMbps: Double = 35.0
    var latencyMs: Double = 8.4
    var jitterMs: Double = 0.35
    var lossPct: Double = 0.0
    var bufferPct: Int = 98
    var actualFps: Double = 60.0
    var codecBackend: String = "VideoToolbox HW"
    var micPeakDbfs: Float = -24.0
    var ifbPeakDbfs: Float = -32.0
    var batteryPct: Int = 92
    var tempC: Int = 34
    var ullcEpochId: UInt8 = 1
    var ullcCleanSlots: Int = 5
    var ullcHalP50Ms: Double = 11.4
    var ullcMetalMs: Double = 2.4
    var ullcQueueMs: Double = 0.22
    var ullcGpuFreqMhz: Double = 850.0
    var ullcRttMs: Double = 3.1
    var ullcAwdlSurvived: UInt64 = 0
    var ullcWarmStandby: Bool = false
    var ullcThermalSevere: Bool = false
    var history: [TelemetrySample] = (0..<36).map { i in
        TelemetrySample(
            bitrateMbps: 34.5 + sin(Double(i) * 0.22) * 0.8,
            latencyMs: 8.2 + cos(Double(i) * 0.18) * 0.4,
            dropout: false
        )
    }
    var histogram: [Float] = [
        0.12, 0.22, 0.35, 0.48, 0.62, 0.74, 0.85, 0.78,
        0.65, 0.58, 0.68, 0.82, 0.90, 0.72, 0.50, 0.34,
        0.26, 0.31, 0.44, 0.38, 0.22, 0.14, 0.08, 0.05
    ]
}
