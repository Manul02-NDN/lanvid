import Foundation

/// Quiet background Suite Auto-Updater for LanVid Camera (iOS).
///   - Offline LAN -> silent IDLE (0 popups)
///   - Quiet Show Mode: hides banner when PGM/PVW Tally or Touch Lock is active
@MainActor
final class SuiteAutoUpdater: ObservableObject {
    static let currentVersion = "3.6.0"
    static let manifestURL = URL(string: "https://github.com/Manul02-NDN/lanvid/releases/latest/download/suite_release.manifest")!

    @Published var updateAvailable: Bool = false
    @Published var latestVersion: String = currentVersion
    @Published var sessionDismissed: Bool = false

    private let skipKey = "lanvid.updater.skipped_version"

    func promptVisible(tallyActive: Bool, touchLocked: Bool) -> Bool {
        if tallyActive || touchLocked { return false }
        if !updateAvailable || sessionDismissed { return false }
        return UserDefaults.standard.string(forKey: skipKey) != latestVersion
    }

    func dismissLater() { sessionDismissed = true }
    func skipCurrentVersion() { UserDefaults.standard.set(latestVersion, forKey: skipKey) }

    func checkSilent() async {
        var req = URLRequest(url: Self.manifestURL)
        req.timeoutInterval = 5.0
        do {
            let (data, resp) = try await URLSession.shared.data(for: req)
            guard (resp as? HTTPURLResponse)?.statusCode == 200 else { return }
            if let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any],
               let ver = obj["suite_version"] as? String,
               Self.compareSemver(ver, Self.currentVersion) > 0 {
                latestVersion = ver
                updateAvailable = true
            }
        } catch {
            // Quiet offline LAN -> IDLE
        }
    }

    private static func compareSemver(_ a: String, _ b: String) -> Int {
        let pa = a.replacingOccurrences(of: "v", with: "").split(separator: ".").compactMap { Int($0) }
        let pb = b.replacingOccurrences(of: "v", with: "").split(separator: ".").compactMap { Int($0) }
        for i in 0..<3 {
            let va = i < pa.count ? pa[i] : 0
            let vb = i < pb.count ? pb[i] : 0
            if va != vb { return va - vb }
        }
        return 0
    }
}
