import Foundation
import SwiftUI
import UIKit

enum HubGameFilter: String, CaseIterable, Identifiable {
    case all, favorites, installed, ai5win, ai6win

    var id: String { rawValue }

    var titleKey: String {
        switch self {
        case .all: return "filter.all"
        case .favorites: return "filter.favorites"
        case .installed: return "filter.installed"
        case .ai5win: return "filter.ai5win"
        case .ai6win: return "filter.ai6win"
        }
    }
}

enum HubGameSort: String, CaseIterable, Identifiable {
    case catalog, name, releaseDate

    var id: String { rawValue }

    var titleKey: String {
        switch self {
        case .catalog: return "sort.catalog"
        case .name: return "sort.name"
        case .releaseDate: return "sort.release_date"
        }
    }
}

struct InstalledGameRecord: Identifiable, Hashable {
    let entry: ElfCatalogEntry
    let containerDir: URL?
    let gameRoot: URL?
    let detectedEngine: ElfEngine?
    let hasExplicitDetectedEngine: Bool
    let hasChinesePatch: Bool
    let ai5GameID: String?
    let isCustom: Bool

    var id: String { entry.id }
    var isInstalled: Bool { gameRoot != nil && detectedEngine != nil }

    func effectiveEngine() -> ElfEngine {
        if let override = GameSettingsStore.engineOverride(for: entry.id) {
            return override
        }
        if !isCustom, let detectedEngine, detectedEngine != entry.engine, !hasExplicitDetectedEngine {
            return entry.engine
        }
        return detectedEngine ?? entry.engine
    }

    func effectiveEncoding() -> ElfTextEncoding {
        GameSettingsStore.encodingOverride(for: entry.id) ?? GameSettingsStore.defaultEncoding()
    }

    func effectiveSpeed() -> Int {
        GameSettingsStore.ai6Speed(for: entry.id)
    }

    func effectiveFontPath() -> String? {
        GameSettingsStore.fontPath(for: entry.id) ?? GameSettingsStore.defaultFontPath()
    }
}

enum GameSettingsStore {
    static let defaultEncodingKey = "hub.defaultEncoding"
    static let defaultFontKey = "hub.defaultFont"
    static let favoritesKey = "hub.favorites"
    static let saveScreenshotToPhotosKey = "hub.saveScreenshotToPhotos"

    private static func key(_ prefix: String, _ gameID: String) -> String {
        "\(prefix).\(gameID)"
    }

    static func engineOverride(for gameID: String) -> ElfEngine? {
        UserDefaults.standard.string(forKey: key("game.engine", gameID)).flatMap(ElfEngine.init(rawValue:))
    }

    static func setEngineOverride(_ engine: ElfEngine?, for gameID: String) {
        if let engine {
            UserDefaults.standard.set(engine.rawValue, forKey: key("game.engine", gameID))
        } else {
            UserDefaults.standard.removeObject(forKey: key("game.engine", gameID))
        }
    }

    static func defaultEncoding() -> ElfTextEncoding {
        ElfTextEncoding(rawValue: UserDefaults.standard.string(forKey: defaultEncodingKey) ?? "") ?? .auto
    }

    static func setDefaultEncoding(_ encoding: ElfTextEncoding) {
        UserDefaults.standard.set(encoding.rawValue, forKey: defaultEncodingKey)
    }

    static func encodingOverride(for gameID: String) -> ElfTextEncoding? {
        UserDefaults.standard.string(forKey: key("game.encoding", gameID)).flatMap(ElfTextEncoding.init(rawValue:))
    }

    static func setEncodingOverride(_ encoding: ElfTextEncoding?, for gameID: String) {
        if let encoding {
            UserDefaults.standard.set(encoding.rawValue, forKey: key("game.encoding", gameID))
        } else {
            UserDefaults.standard.removeObject(forKey: key("game.encoding", gameID))
        }
    }

    static func ai6Speed(for gameID: String) -> Int {
        let v = UserDefaults.standard.integer(forKey: key("game.ai6speed", gameID))
        return (1...4).contains(v) ? v : 1
    }

    static func setAi6Speed(_ speed: Int, for gameID: String) {
        UserDefaults.standard.set(max(1, min(4, speed)), forKey: key("game.ai6speed", gameID))
    }

    static func defaultFontPath() -> String? {
        let path = UserDefaults.standard.string(forKey: defaultFontKey) ?? ""
        return path.isEmpty || !FileManager.default.fileExists(atPath: path) ? nil : path
    }

    static func setDefaultFontPath(_ path: String?) {
        if let path, !path.isEmpty {
            UserDefaults.standard.set(path, forKey: defaultFontKey)
        } else {
            UserDefaults.standard.removeObject(forKey: defaultFontKey)
        }
    }

    static func fontPath(for gameID: String) -> String? {
        let path = UserDefaults.standard.string(forKey: key("game.font", gameID)) ?? ""
        return path.isEmpty || !FileManager.default.fileExists(atPath: path) ? nil : path
    }

    static func setFontPath(_ path: String?, for gameID: String) {
        if let path, !path.isEmpty {
            UserDefaults.standard.set(path, forKey: key("game.font", gameID))
        } else {
            UserDefaults.standard.removeObject(forKey: key("game.font", gameID))
        }
    }

    static func favorites() -> Set<String> {
        Set(UserDefaults.standard.stringArray(forKey: favoritesKey) ?? [])
    }

    static func isFavorite(_ gameID: String) -> Bool {
        favorites().contains(gameID)
    }

    @discardableResult
    static func toggleFavorite(_ gameID: String) -> Bool {
        var set = favorites()
        let nowFav: Bool
        if set.contains(gameID) {
            set.remove(gameID)
            nowFav = false
        } else {
            set.insert(gameID)
            nowFav = true
        }
        UserDefaults.standard.set(Array(set).sorted(), forKey: favoritesKey)
        return nowFav
    }
}

enum HubPaths {
    static var documents: URL {
        FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
    }

    static var gamesDir: URL { documents.appendingPathComponent("Games", isDirectory: true) }
    static var savesDir: URL { documents.appendingPathComponent("Saves", isDirectory: true) }
    static var fontsDir: URL { documents.appendingPathComponent("Fonts", isDirectory: true) }
    static var logsDir: URL { documents.appendingPathComponent("Logs", isDirectory: true) }
    static var screenshotsDir: URL { documents.appendingPathComponent("Screenshots", isDirectory: true) }
    static var tempDir: URL {
        FileManager.default.temporaryDirectory.appendingPathComponent("ElfHubWork", isDirectory: true)
    }

    static var engineLogFile: URL { logsDir.appendingPathComponent("engine.log") }
    static var crashLogFile: URL { logsDir.appendingPathComponent("crash.log") }

    static func saveDir(for gameID: String) -> URL {
        savesDir.appendingPathComponent(sanitizeSlug(gameID), isDirectory: true)
    }

    static func gameContainerDir(for gameID: String) -> URL {
        gamesDir.appendingPathComponent(sanitizeSlug(gameID), isDirectory: true)
    }

    static func ensureBaseDirectories() {
        let fm = FileManager.default
        for dir in [gamesDir, savesDir, fontsDir, logsDir, screenshotsDir] {
            try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        }
    }

    static func sanitizeSlug(_ raw: String) -> String {
        let lower = raw.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        var out = ""
        var prevUnderscore = false
        for ch in lower {
            if (ch >= "a" && ch <= "z") || (ch >= "0" && ch <= "9") || ch == "-" {
                out.append(ch)
                prevUnderscore = false
            } else if !prevUnderscore && !out.isEmpty {
                out.append("_")
                prevUnderscore = true
            }
        }
        while out.hasSuffix("_") { out.removeLast() }
        return out.isEmpty ? "custom_game" : out
    }

    static func availableFonts() -> [URL] {
        ensureBaseDirectories()
        let exts: Set<String> = ["ttf", "otf", "ttc"]
        guard let items = try? FileManager.default.contentsOfDirectory(
            at: fontsDir,
            includingPropertiesForKeys: [.isRegularFileKey],
            options: [.skipsHiddenFiles]
        ) else { return [] }
        return items
            .filter { exts.contains($0.pathExtension.lowercased()) }
            .sorted { $0.lastPathComponent.localizedCaseInsensitiveCompare($1.lastPathComponent) == .orderedAscending }
    }

    static func directorySize(at url: URL) -> Int64 {
        let fm = FileManager.default
        guard let enumerator = fm.enumerator(
            at: url,
            includingPropertiesForKeys: [.isRegularFileKey, .fileSizeKey],
            options: []
        ) else { return 0 }
        var total: Int64 = 0
        for case let fileURL as URL in enumerator {
            guard let vals = try? fileURL.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey]),
                  vals.isRegularFile == true else { continue }
            total += Int64(vals.fileSize ?? 0)
        }
        return total
    }

    static func freeDiskBytes(at url: URL = documents) -> Int64 {
        let vals = try? url.resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey, .volumeAvailableCapacityKey])
        if let important = vals?.volumeAvailableCapacityForImportantUsage, important > 0 {
            return important
        }
        return Int64(vals?.volumeAvailableCapacity ?? 0)
    }

    static func formatBytes(_ bytes: Int64) -> String {
        ByteCountFormatter.string(fromByteCount: max(0, bytes), countStyle: .file)
    }
}

@MainActor
final class GameLibrary: ObservableObject {
    @Published var records: [InstalledGameRecord] = []
    @Published var favorites: Set<String> = GameSettingsStore.favorites()
    @Published var isScanning = false
    @Published var isRunningGame = false
    @Published var launchError: String?

    private var activeRuntimeSession: RuntimeGameSession?

    init() {
        HubPaths.ensureBaseDirectories()
        reload()
    }

    func reload() {
        isScanning = true
        favorites = GameSettingsStore.favorites()
        DispatchQueue.global(qos: .userInitiated).async {
            let scanned = Self.scanDisk()
            DispatchQueue.main.async {
                self.records = scanned
                self.isScanning = false
            }
        }
    }

    func toggleFavorite(_ gameID: String) {
        GameSettingsStore.toggleFavorite(gameID)
        favorites = GameSettingsStore.favorites()
    }

    func uninstall(_ record: InstalledGameRecord) throws {
        guard let dir = record.containerDir else { return }
        try FileManager.default.removeItem(at: dir)
        reload()
    }

    func installedRecord(for gameID: String) -> InstalledGameRecord? {
        records.first { $0.id == gameID && $0.isInstalled }
    }

    func record(for gameID: String) -> InstalledGameRecord? {
        records.first { $0.id == gameID }
    }

    nonisolated private static func scanDisk() -> [InstalledGameRecord] {
        HubPaths.ensureBaseDirectories()
        let fm = FileManager.default
        let dirItems = (try? fm.contentsOfDirectory(
            at: HubPaths.gamesDir,
            includingPropertiesForKeys: [.isDirectoryKey],
            options: [.skipsHiddenFiles]
        )) ?? []

        var matchedByID: [String: InstalledGameRecord] = [:]
        var customRecords: [InstalledGameRecord] = []

        for folder in dirItems.sorted(by: { $0.lastPathComponent < $1.lastPathComponent }) {
            let vals = try? folder.resourceValues(forKeys: [.isDirectoryKey])
            guard vals?.isDirectory == true else { continue }
            guard let found = ElfCatalog.findGameRoot(in: folder, maxDepth: 3) else { continue }

            let folderName = folder.lastPathComponent
            let catalogEntry = ElfCatalog.byID[folderName.lowercased()]
                ?? ElfCatalog.matchDirectory(found.root, detectedEngine: found.engine, hints: [folderName])

            let hasCN = ElfCatalog.hasChinesePatch(in: found.root)
            if let entry = catalogEntry {
                let ai5ID = (found.engine == .ai5win || entry.engine == .ai5win)
                    ? ElfCatalog.detectAi5GameID(in: found.root, knownEntry: entry, sourceHints: [folderName])
                    : nil
                let rec = InstalledGameRecord(
                    entry: entry,
                    containerDir: folder,
                    gameRoot: found.root,
                    detectedEngine: found.engine,
                    hasExplicitDetectedEngine: found.hasExplicit,
                    hasChinesePatch: hasCN,
                    ai5GameID: ai5ID,
                    isCustom: false
                )
                if matchedByID[entry.id] == nil {
                    matchedByID[entry.id] = rec
                }
            } else {
                let customID = "custom_" + HubPaths.sanitizeSlug(folderName)
                let entry = ElfCatalog.customEntry(id: customID, name: folderName, engine: found.engine)
                let ai5ID = found.engine == .ai5win
                    ? ElfCatalog.detectAi5GameID(in: found.root, knownEntry: nil, sourceHints: [folderName])
                    : nil
                customRecords.append(InstalledGameRecord(
                    entry: entry,
                    containerDir: folder,
                    gameRoot: found.root,
                    detectedEngine: found.engine,
                    hasExplicitDetectedEngine: found.hasExplicit,
                    hasChinesePatch: hasCN,
                    ai5GameID: ai5ID,
                    isCustom: true
                ))
            }
        }

        var result: [InstalledGameRecord] = []
        result.reserveCapacity(ElfCatalog.entries.count + customRecords.count)
        for entry in ElfCatalog.entries {
            if let installed = matchedByID[entry.id] {
                result.append(installed)
            } else {
                result.append(InstalledGameRecord(
                    entry: entry,
                    containerDir: nil,
                    gameRoot: nil,
                    detectedEngine: nil,
                    hasExplicitDetectedEngine: false,
                    hasChinesePatch: false,
                    ai5GameID: entry.ai5GameId,
                    isCustom: false
                ))
            }
        }
        result.append(contentsOf: customRecords)
        return result
    }

    func launch(_ record: InstalledGameRecord) {
        guard !isRunningGame, let gameRoot = record.gameRoot else { return }
        HubPaths.ensureBaseDirectories()
        let engine = record.effectiveEngine()
        let encoding = record.effectiveEncoding()
        let saveDir = HubPaths.saveDir(for: record.id)
        try? FileManager.default.createDirectory(at: saveDir, withIntermediateDirectories: true)

        let fontPath = record.effectiveFontPath()
        let ai5ID = record.ai5GameID ?? record.entry.ai5GameId
        let speed = record.effectiveSpeed()

        var args: [String] = ["ElfHub"]
        switch engine {
        case .ai6win:
            args.append(contentsOf: ["--game-dir", gameRoot.path])
            args.append(contentsOf: ["--save-dir", saveDir.path])
            args.append(contentsOf: ["--encoding", encoding.rawValue])
            args.append(contentsOf: ["--game-id", record.id])
            args.append(contentsOf: ["--game-name", record.entry.localizedTitle()])
            if record.entry.width > 0 && record.entry.height > 0 {
                args.append(contentsOf: ["--width", "\(record.entry.width)", "--height", "\(record.entry.height)"])
            }
            if speed > 1 {
                args.append(contentsOf: ["--speed", "\(speed)"])
            }
            if let fontPath {
                args.append(contentsOf: ["--font", fontPath])
            }
        case .ai5win:
            args.append(contentsOf: ["--game-dir", gameRoot.path])
            args.append(contentsOf: ["--save-dir", saveDir.path])
            args.append(contentsOf: ["--encoding", encoding.rawValue])
            if let ai5ID, !ai5ID.isEmpty {
                args.append(contentsOf: ["--game-id", ai5ID])
            }
            if let fontPath {
                args.append(contentsOf: ["--font", fontPath])
            }
        }

        isRunningGame = true
        launchError = nil

        // Launch inside a short timer tick so SwiftUI finishes tap animation before SDL takes over the RunLoop.
        Timer.scheduledTimer(withTimeInterval: 0.05, repeats: false) { [weak self] _ in
            Task { @MainActor in
                self?.executeEngineLoop(record: record, engine: engine, args: args)
            }
        }
    }

    private func executeEngineLoop(record: InstalledGameRecord, engine: ElfEngine, args: [String]) {
        setenv("ELFHUB_CRASH_LOG_PATH", HubPaths.crashLogFile.path, 1)

        // Trim engine.log if it grew above 2 MB
        if let attrs = try? FileManager.default.attributesOfItem(atPath: HubPaths.engineLogFile.path),
           let sz = attrs[.size] as? NSNumber, sz.int64Value > 2 * 1024 * 1024 {
            try? FileManager.default.removeItem(at: HubPaths.engineLogFile)
        }
        let header = "\n=== ElfHub Launch [\(Date())] engine=\(engine.rawValue) id=\(record.id) ===\n"
        if let data = header.data(using: .utf8) {
            if FileManager.default.fileExists(atPath: HubPaths.engineLogFile.path),
               let fh = try? FileHandle(forWritingTo: HubPaths.engineLogFile) {
                _ = try? fh.seekToEnd()
                try? fh.write(contentsOf: data)
                try? fh.close()
            } else {
                try? data.write(to: HubPaths.engineLogFile)
            }
        }

        var savedOut: Int32 = -1
        var savedErr: Int32 = -1
        let redirected = elfhub_ios_redirect_stdio(HubPaths.engineLogFile.path, &savedOut, &savedErr) == 0

        let session = RuntimeGameSession(record: record, engine: engine)
        activeRuntimeSession = session

        elfhub_ios_begin_game()
        elfhub_ios_set_runtime_callbacks(
            { window in
                session.attach(to: window)
            },
            {
                session.tick()
            },
            { skipActive, autoActive, speed, moviePlaying in
                session.updateState(
                    skipActive: skipActive != 0,
                    autoActive: autoActive != 0,
                    speed: Int(speed),
                    moviePlaying: moviePlaying != 0
                )
            },
            {
                session.detach()
            }
        )

        let rc: Int32
        switch engine {
        case .ai5win:
            rc = elfhub_ios_run_ai5(args)
        case .ai6win:
            rc = elfhub_ios_run_ai6(args)
        }

        elfhub_ios_end_game()
        session.detach()
        activeRuntimeSession = nil

        if redirected {
            elfhub_ios_restore_stdio(savedOut, savedErr)
        }

        isRunningGame = false
        if rc != 0 {
            launchError = hubText("error.engine_exit", rc)
        }
        reload()
    }
}
