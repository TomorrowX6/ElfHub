import CryptoKit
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
        GameSettingsStore.fontPath(for: entry.id)
            ?? GameSettingsStore.defaultFontPath()
            ?? HubPaths.bundledDefaultFontPath
    }
}

enum GameSettingsStore {
    static let defaultEncodingKey = "hub.defaultEncoding"
    static let defaultFontKey = "hub.defaultFont"
    static let favoritesKey = "hub.favorites"
    static let saveScreenshotToPhotosKey = "hub.saveScreenshotToPhotos"
    static let floatingScreenshotEnabledKey = "hub.floatingScreenshotEnabled"
    static let floatingScreenshotXKey = "hub.floatingScreenshotX"
    static let floatingScreenshotYKey = "hub.floatingScreenshotY"

    static func isFloatingScreenshotEnabled() -> Bool {
        UserDefaults.standard.bool(forKey: floatingScreenshotEnabledKey)
    }

    static func setFloatingScreenshotEnabled(_ enabled: Bool) {
        UserDefaults.standard.set(enabled, forKey: floatingScreenshotEnabledKey)
    }

    static func floatingScreenshotPosition() -> (x: Double, y: Double)? {
        guard let rawX = UserDefaults.standard.object(forKey: floatingScreenshotXKey) as? NSNumber,
              let rawY = UserDefaults.standard.object(forKey: floatingScreenshotYKey) as? NSNumber else {
            return nil
        }
        let x = rawX.doubleValue
        let y = rawY.doubleValue
        guard x.isFinite, y.isFinite else { return nil }
        return (min(max(x, 0.0), 1.0), min(max(y, 0.0), 1.0))
    }

    static func setFloatingScreenshotPosition(x: Double, y: Double) {
        guard x.isFinite, y.isFinite else { return }
        UserDefaults.standard.set(min(max(x, 0.0), 1.0), forKey: floatingScreenshotXKey)
        UserDefaults.standard.set(min(max(y, 0.0), 1.0), forKey: floatingScreenshotYKey)
    }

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

    private static func resolveStoredFontName(forKey storageKey: String) -> String? {
        guard let raw = UserDefaults.standard.string(forKey: storageKey), !raw.isEmpty else {
            return nil
        }
        let fileName = (raw as NSString).lastPathComponent
        guard !fileName.isEmpty else { return nil }
        if raw != fileName {
            // Migrate legacy absolute container path to a container-independent filename.
            UserDefaults.standard.set(fileName, forKey: storageKey)
        }
        let resolved = HubPaths.fontsDir.appendingPathComponent(fileName).path
        return FileManager.default.fileExists(atPath: resolved) ? fileName : nil
    }

    private static func storeFont(_ pathOrName: String?, forKey storageKey: String) {
        if let pathOrName, !pathOrName.isEmpty {
            let fileName = (pathOrName as NSString).lastPathComponent
            if !fileName.isEmpty {
                UserDefaults.standard.set(fileName, forKey: storageKey)
                return
            }
        }
        UserDefaults.standard.removeObject(forKey: storageKey)
    }

    static func defaultFontName() -> String? {
        resolveStoredFontName(forKey: defaultFontKey)
    }

    static func defaultFontPath() -> String? {
        guard let name = defaultFontName() else { return nil }
        return HubPaths.fontsDir.appendingPathComponent(name).path
    }

    static func setDefaultFontPath(_ path: String?) {
        storeFont(path, forKey: defaultFontKey)
    }

    static func fontName(for gameID: String) -> String? {
        resolveStoredFontName(forKey: key("game.font", gameID))
    }

    static func fontPath(for gameID: String) -> String? {
        guard let name = fontName(for: gameID) else { return nil }
        return HubPaths.fontsDir.appendingPathComponent(name).path
    }

    static func setFontPath(_ path: String?, for gameID: String) {
        storeFont(path, forKey: key("game.font", gameID))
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

struct AudioMixerSettings: Codable, Equatable, Sendable {
    var master: Int = 100
    var bgm: Int = 100
    var se: Int = 100
    var voice: Int = 100
    var masterMuted: Bool = false
    var bgmMuted: Bool = false
    var seMuted: Bool = false
    var voiceMuted: Bool = false

    static let `default` = AudioMixerSettings()

    mutating func clamp() {
        master = max(0, min(100, master))
        bgm = max(0, min(100, bgm))
        se = max(0, min(100, se))
        voice = max(0, min(100, voice))
    }
}

enum AudioMixerStore {
    private static func storageKey(for gameID: String?) -> String {
        if let gameID, !gameID.isEmpty {
            return "game.audioMixer." + HubPaths.sanitizeSlug(gameID)
        }
        return "hub.audioMixer"
    }

    static func load(for gameID: String?) -> AudioMixerSettings {
        if let data = UserDefaults.standard.data(forKey: storageKey(for: gameID)),
           var decoded = try? JSONDecoder().decode(AudioMixerSettings.self, from: data) {
            decoded.clamp()
            return decoded
        }
        if gameID != nil {
            return load(for: nil)
        }
        return .default
    }

    static func save(_ settings: AudioMixerSettings, for gameID: String?) {
        var clean = settings
        clean.clamp()
        if let data = try? JSONEncoder().encode(clean) {
            UserDefaults.standard.set(data, forKey: storageKey(for: gameID))
            if gameID != nil {
                UserDefaults.standard.set(data, forKey: storageKey(for: nil))
            }
        }
    }

    static func apply(_ settings: AudioMixerSettings) {
        let buses: [(Int32, Int, Bool)] = [
            (0, settings.master, settings.masterMuted),
            (1, settings.bgm, settings.bgmMuted),
            (2, settings.se, settings.seMuted),
            (3, settings.voice, settings.voiceMuted)
        ]
        for (bus, pct, muted) in buses {
            let gain = Float(max(0, min(100, pct))) / 100.0
            let m: Int32 = muted ? 1 : 0
            ai6_audio_set_user_bus(bus, gain, m)
            mixer_set_user_bus(bus, gain, m)
        }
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

    static var bundledDefaultFontURL: URL? {
        if let url = Bundle.main.url(
            forResource: "NotoSansCJK-Regular",
            withExtension: "ttc",
            subdirectory: "Fonts"
        ), FileManager.default.fileExists(atPath: url.path) {
            return url
        }
        if let direct = Bundle.main.resourceURL?
            .appendingPathComponent("Fonts", isDirectory: true)
            .appendingPathComponent("NotoSansCJK-Regular.ttc"),
           FileManager.default.fileExists(atPath: direct.path) {
            return direct
        }
        return nil
    }

    static var bundledDefaultFontPath: String? {
        bundledDefaultFontURL?.path
    }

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

    private struct CustomGameMetadata: Codable {
        let title: String
    }

    static let customMetaFileName = ".elfhub_meta.json"

    static func customGameSlug(for rawTitle: String) -> String {
        let trimmed = rawTitle.trimmingCharacters(in: .whitespacesAndNewlines)
        var body = trimmed
        if body.lowercased().hasPrefix("custom_") {
            body = String(body.dropFirst("custom_".count))
        }
        let lower = body.lowercased()
        var ascii = ""
        var prevUnderscore = false
        var hasNonAscii = false
        for scalar in lower.unicodeScalars {
            if scalar.value >= 128 {
                hasNonAscii = true
            }
            if (scalar.value >= 97 && scalar.value <= 122) ||
                (scalar.value >= 48 && scalar.value <= 57) ||
                scalar.value == 45 {
                ascii.unicodeScalars.append(scalar)
                prevUnderscore = false
            } else if !prevUnderscore && !ascii.isEmpty {
                ascii.append("_")
                prevUnderscore = true
            }
        }
        while ascii.hasSuffix("_") { ascii.removeLast() }
        let digest = SHA256.hash(data: Data(trimmed.utf8))
        let hash8 = digest.prefix(4).map { String(format: "%02x", $0) }.joined()
        if ascii.isEmpty {
            return "custom_\(hash8)"
        }
        if hasNonAscii {
            return "custom_\(ascii)_\(hash8)"
        }
        return "custom_\(ascii)"
    }

    static func writeCustomGameMetadata(title: String, in directory: URL) {
        let trimmed = title.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return }
        let metaURL = directory.appendingPathComponent(customMetaFileName)
        if let data = try? JSONEncoder().encode(CustomGameMetadata(title: trimmed)) {
            try? data.write(to: metaURL, options: .atomic)
        }
    }

    static func readCustomGameTitle(in directory: URL) -> String? {
        let metaURL = directory.appendingPathComponent(customMetaFileName)
        guard let data = try? Data(contentsOf: metaURL),
              let meta = try? JSONDecoder().decode(CustomGameMetadata.self, from: data) else {
            return nil
        }
        let trimmed = meta.title.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? nil : trimmed
    }

    static func cleanupOrphanStagingDirs() {
        let fm = FileManager.default
        guard let items = try? fm.contentsOfDirectory(
            at: gamesDir,
            includingPropertiesForKeys: nil,
            options: []
        ) else { return }
        for item in items {
            let name = item.lastPathComponent
            if name.hasPrefix(".import_") || name.hasPrefix(".replace_") {
                try? fm.removeItem(at: item)
            }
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
    private var reloadGeneration: UInt64 = 0
    private var pendingPostExitSyncs: [String: (token: UUID, task: Task<Void, Never>)] = [:]

    init() {
        HubPaths.ensureBaseDirectories()
        reload()
    }

    func reload() {
        reloadGeneration &+= 1
        let generation = reloadGeneration
        isScanning = true
        favorites = GameSettingsStore.favorites()
        DispatchQueue.global(qos: .userInitiated).async {
            let scanned = Self.scanDisk()
            DispatchQueue.main.async {
                guard self.reloadGeneration == generation else { return }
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
                let customID: String
                if folderName.lowercased().hasPrefix("custom_") {
                    customID = HubPaths.sanitizeSlug(folderName)
                } else {
                    customID = HubPaths.customGameSlug(for: folderName)
                }
                let displayName = HubPaths.readCustomGameTitle(in: found.root)
                    ?? HubPaths.readCustomGameTitle(in: folder)
                    ?? folderName
                let entry = ElfCatalog.customEntry(id: customID, name: displayName, engine: found.engine)
                let ai5ID = found.engine == .ai5win
                    ? ElfCatalog.detectAi5GameID(in: found.root, knownEntry: nil, sourceHints: [displayName, folderName])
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
            args.append("--controller-disable")
            if let ai5ID, !ai5ID.isEmpty {
                args.append(contentsOf: ["--game-id", ai5ID])
            }
            if let fontPath {
                args.append(contentsOf: ["--font", fontPath])
            }
        }

        isRunningGame = true
        launchError = nil
        ElfCatalog.clearCoverCache()

        let webdavConfig = WebDavSync.loadConfig()
        let shouldAutoSync = webdavConfig.isActive && webdavConfig.autoSync
        let gameID = record.id
        let slug = HubPaths.sanitizeSlug(gameID)
        let pendingExitTask = pendingPostExitSyncs[slug]?.task

        // Launch after awaiting any in-flight post-exit sync, optional non-fatal pre-launch WebDAV sync,
        // and a short tick so SwiftUI finishes tap animation.
        Task { @MainActor [weak self] in
            if let pendingExitTask {
                await pendingExitTask.value
            }
            if shouldAutoSync {
                _ = try? await WebDavSync.syncGame(gameID: gameID, config: webdavConfig, requestTimeout: 8)
            } else {
                await WebDavSync.waitForPendingSync(gameID: gameID)
            }
            try? await Task.sleep(nanoseconds: 50_000_000)
            // SDL pumps CFRunLoop during gameplay; launch from a RunLoop timer outside the
            // main dispatch queue so UIKit touch delivery and DispatchQueue.main never deadlock.
            let timer = Timer(timeInterval: 0.01, repeats: false) { [weak self] _ in
                MainActor.assumeIsolated {
                    self?.executeEngineLoop(record: record, engine: engine, args: args)
                }
            }
            RunLoop.main.add(timer, forMode: .common)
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

        AudioMixerStore.apply(AudioMixerStore.load(for: record.id))
        HubScreenAwake.beginGame()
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
        HubScreenAwake.endGame()
        session.detach()
        activeRuntimeSession = nil

        if redirected {
            elfhub_ios_restore_stdio(savedOut, savedErr)
        }

        let postSyncConfig = WebDavSync.loadConfig()
        if postSyncConfig.isActive && postSyncConfig.autoSync {
            let gameID = record.id
            let slug = HubPaths.sanitizeSlug(gameID)
            let prevTask = pendingPostExitSyncs[slug]?.task
            let token = UUID()
            let syncTask = Task.detached(priority: .utility) { [weak self] in
                if let prevTask {
                    await prevTask.value
                }
                _ = try? await WebDavSync.syncGame(gameID: gameID, config: postSyncConfig)
                await self?.clearPendingPostExitSync(slug: slug, token: token)
            }
            pendingPostExitSyncs[slug] = (token, syncTask)
        }

        isRunningGame = false
        if rc != 0 {
            launchError = hubText("error.engine_exit", rc)
        }
        reload()
    }

    private func clearPendingPostExitSync(slug: String, token: UUID) {
        if pendingPostExitSyncs[slug]?.token == token {
            pendingPostExitSyncs.removeValue(forKey: slug)
        }
    }
}
