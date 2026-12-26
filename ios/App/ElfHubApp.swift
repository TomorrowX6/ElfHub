import SwiftUI
import UIKit

final class LandscapeHostingController<Content: View>: UIHostingController<Content> {
    override var supportedInterfaceOrientations: UIInterfaceOrientationMask { .landscape }
}

final class AppDelegate: NSObject, UIApplicationDelegate {
    private var memoryWarningObserver: NSObjectProtocol?

    func application(
        _ application: UIApplication,
        didFinishLaunchingWithOptions launchOptions: [UIApplication.LaunchOptionsKey: Any]? = nil
    ) -> Bool {
        HubPaths.ensureBaseDirectories()
        HubPaths.cleanupOrphanStagingDirs()
        HubTheme.applyNavigationBarAppearance()
        memoryWarningObserver = NotificationCenter.default.addObserver(
            forName: UIApplication.didReceiveMemoryWarningNotification,
            object: nil,
            queue: .main
        ) { _ in
            ElfCatalog.clearCoverCache()
        }
        return true
    }

    deinit {
        if let obs = memoryWarningObserver {
            NotificationCenter.default.removeObserver(obs)
        }
    }
}

private enum SelftestMode: String {
    case ai5 = "ai5-selftest"
    case ai6 = "ai6-selftest"

    static var current: SelftestMode? {
        let args = ProcessInfo.processInfo.arguments
        if args.contains("--ai5-selftest") { return .ai5 }
        if args.contains("--ai6-selftest") { return .ai6 }
        return nil
    }
}

@main
struct ElfHubApp: App {
    @UIApplicationDelegateAdaptor(AppDelegate.self) private var appDelegate
    @AppStorage(HubLanguage.storageKey) private var languageRaw = HubLanguage.system.rawValue
    @StateObject private var library = GameLibrary()
    @StateObject private var onlineCatalog = OnlineCatalogStore()
    @State private var pendingExternalImportURL: URL?
    @State private var selftestStarted = false

    var body: some Scene {
        WindowGroup {
            if let mode = SelftestMode.current {
                VStack(spacing: 12) {
                    ProgressView()
                    Text("Running \(mode.rawValue)...")
                        .font(.headline)
                }
                .task {
                    await runSimulatorSelftest(mode: mode)
                }
            } else {
                LauncherView(
                    library: library,
                    onlineCatalog: onlineCatalog,
                    pendingExternalImportURL: $pendingExternalImportURL
                )
                .environment(\.locale, (HubLanguage(rawValue: languageRaw) ?? .system).locale)
                .modifier(HubAppearanceModifier())
                .onOpenURL { url in
                    pendingExternalImportURL = url
                }
            }
        }
    }

    @MainActor
    private func runSimulatorSelftest(mode: SelftestMode) async {
        guard !selftestStarted else { return }
        selftestStarted = true

        // Wait until the foreground scene has an active key window before SDL attaches its UIWindow.
        for _ in 0..<100 {
            let ready = UIApplication.shared.connectedScenes.contains { scene in
                scene.activationState == .foregroundActive &&
                    ((scene as? UIWindowScene)?.windows.contains(where: { $0.isKeyWindow }) == true)
            }
            if ready { break }
            try? await Task.sleep(nanoseconds: 100_000_000)
        }

        // SDL pumps CFRunLoop during self-test; run directly from a RunLoop timer outside
        // the main dispatch queue (matching real gameplay) and verify main-queue + overlay health.
        let timer = Timer(timeInterval: 0.05, repeats: false) { _ in
            MainActor.assumeIsolated {
                let fm = FileManager.default
                let docs = HubPaths.documents
                let pending = docs.appendingPathComponent(".\(mode.rawValue).bmp")
                let finalShot = docs.appendingPathComponent("\(mode.rawValue).bmp")
                try? fm.removeItem(at: pending)
                try? fm.removeItem(at: finalShot)

                guard let bundledFontPath = HubPaths.bundledDefaultFontPath else {
                    NSLog("ElfHub %@ failed: bundled NotoSansCJK-Regular.ttc missing", mode.rawValue)
                    return
                }

                let args = [
                    "ElfHub",
                    "--selftest",
                    "--font", bundledFontPath,
                    "--shot", pending.path,
                    "--max-frames", "15"
                ]

                var mainQueueDrainedDuringEngine = false
                var overlayAttachedTopmost = false
                weak var probeWindow: UIWindow?
                var probeOverlay: UIView?

                elfhub_ios_begin_game()
                elfhub_ios_set_runtime_callbacks(
                    { window in
                        guard let hostView = window.rootViewController?.view else { return }
                        let probe = UIView(frame: hostView.bounds)
                        probe.isUserInteractionEnabled = false
                        hostView.addSubview(probe)
                        probeWindow = window
                        probeOverlay = probe
                        overlayAttachedTopmost = (hostView.subviews.last === probe)
                    },
                    {
                        if let hostView = probeWindow?.rootViewController?.view, let probe = probeOverlay {
                            overlayAttachedTopmost = (hostView.subviews.last === probe)
                        }
                    },
                    nil,
                    {
                        probeOverlay?.removeFromSuperview()
                        probeOverlay = nil
                        probeWindow = nil
                    }
                )
                DispatchQueue.main.async {
                    mainQueueDrainedDuringEngine = true
                }

                let rc: Int32
                switch mode {
                case .ai5:
                    rc = elfhub_ios_run_ai5(args)
                case .ai6:
                    rc = elfhub_ios_run_ai6(args)
                }
                elfhub_ios_end_game()

                if rc == 0, mainQueueDrainedDuringEngine, overlayAttachedTopmost, fm.fileExists(atPath: pending.path) {
                    do {
                        try fm.moveItem(at: pending, to: finalShot)
                    } catch {
                        NSLog("ElfHub selftest failed to publish %@: %@", finalShot.path, error.localizedDescription)
                    }
                } else {
                    try? fm.removeItem(at: pending)
                    NSLog(
                        "ElfHub %@ failed: rc=%d mainQueueDrained=%@ overlayTopmost=%@",
                        mode.rawValue,
                        rc,
                        mainQueueDrainedDuringEngine ? "yes" : "no",
                        overlayAttachedTopmost ? "yes" : "no"
                    )
                }
            }
        }
        RunLoop.main.add(timer, forMode: .common)
    }
}
