import SwiftUI

@main
struct LanVidCameraApp: App {
    @StateObject private var engine = CameraEngine()

    var body: some Scene {
        WindowGroup {
            ProCineHUDView()
                .environmentObject(engine)
                .environment(\.studio, engine.themeMode == .dark ? .dark : .light)
                .preferredColorScheme(engine.themeMode == .dark ? .dark : .light)
                .onAppear {
                    let args = CommandLine.arguments
                    if args.contains("--ullc-m6-selftest") {
                        engine.runCliM6SelfTest(exitAfter: args.contains("--exit-after-selftest"))
                        return
                    }
                    if let idx = args.firstIndex(of: "--ullc-live-tx"), idx + 2 < args.count {
                        let dstIp = args[idx + 1]
                        let dstPort = Int(args[idx + 2]) ?? 51220
                        var durSec = 0
                        if idx + 3 < args.count, let parsedDur = Int(args[idx + 3]) {
                            durSec = parsedDur
                        }
                        engine.runCliM6LiveTx(
                            dstIp: dstIp,
                            dstPort: dstPort,
                            durationSec: durSec,
                            auditHash: args.contains("--audit-hash"),
                            lensCycle: args.contains("--lens-cycle"),
                            exitAfter: args.contains("--exit-after")
                        )
                        return
                    }
                    if !args.contains("-LVDemo") && !args.contains("-LVShot") {
                        engine.startDiscovery()
                        engine.startLocalPreviewIfAuthorized()
                        engine.startExamTelemetryIfRequested()
                    }
                }
                .onOpenURL { url in
                    engine.handlePairingURL(url)
                }
        }
    }
}
