import CryptoKit
import Foundation
import SwiftUI

struct OnlineTerms: Codable {
    let title: String
    let msg: String
    let agree: String

    static func load(for language: HubLanguage = HubLanguage.current) -> OnlineTerms {
        if let url = Bundle.main.url(forResource: "online-terms", withExtension: "json", subdirectory: "Catalog"),
           let data = try? Data(contentsOf: url),
           let map = try? JSONDecoder().decode([String: OnlineTerms].self, from: data) {
            let key = language.resolved().rawValue
            if let hit = map[key] ?? map["en"] ?? map.values.first {
                return hit
            }
        }
        return OnlineTerms(
            title: hubText("online.disclaimer_title"),
            msg: hubText("online.disclaimer_fallback"),
            agree: hubText("online.disclaimer_agree")
        )
    }
}

struct OnlineCatalogItem: Identifiable, Hashable {
    let gameId: String
    let gameName: String
    let totalBytes: Int64
    let baseBytes: Int64
    let fileCount: Int
    let manifestUrl: String
    let hasCnPatch: Bool
    let updatedAt: String

    var id: String { gameId }
}

struct OnlineManifestEntry: Codable, Hashable {
    let path: String
    let key: String
    let size: Int64
    let sha256: String
    let extract: Bool

    var isCnPatch: Bool {
        guard extract else { return false }
        let name = (path as NSString).lastPathComponent.lowercased()
        return name == "patch_cn.zip" || name == "cn_patch.zip" || name.contains("cn_patch")
    }
}

struct OnlineManifest: Codable {
    let gameName: String
    let baseName: String
    let totalBytes: Int64
    let files: [OnlineManifestEntry]

    var baseEntries: [OnlineManifestEntry] {
        files.filter { !$0.isCnPatch }
    }

    var cnPatchEntries: [OnlineManifestEntry] {
        files.filter { $0.isCnPatch }
    }
}

enum OnlineInstallPhase: Equatable {
    case idle
    case fetchingManifest
    case downloading(fileIndex: Int, fileCount: Int, currentFile: String, doneBytes: Int64, totalBytes: Int64, speedBps: Int64)
    case verifying(currentFile: String)
    case extracting(currentFile: String, doneBytes: Int64, totalBytes: Int64)
    case paused(doneBytes: Int64, totalBytes: Int64)
    case completed
    case failed(String)
}

enum OnlineInstallerError: LocalizedError {
    case paused
    case cancelled
    case invalidManifest
    case checksumMismatch(String)
    case httpError(Int)
    case insufficientSpace
    case noCnPatchAvailable

    var errorDescription: String? {
        switch self {
        case .paused: return hubText("online.paused")
        case .cancelled: return hubText("online.cancelled")
        case .invalidManifest: return hubText("online.error_manifest")
        case .checksumMismatch(let file): return hubText("online.error_sha256", file)
        case .httpError(let code): return "HTTP \(code)"
        case .insufficientSpace: return hubText("error.insufficient_storage")
        case .noCnPatchAvailable: return hubText("mod.online_not_found")
        }
    }
}

@MainActor
final class OnlineCatalogStore: ObservableObject {
    nonisolated static let cdnRoot = "https://elf.000.moe"
    static let enabledStorageKey = "hub.onlineInstallEnabled"

    @Published var items: [String: OnlineCatalogItem] = [:]
    @Published var isRefreshing = false
    @Published var lastError: String?
    @Published var activeGameID: String?
    @Published var phase: OnlineInstallPhase = .idle

    private var activeTask: Task<Void, Never>?
    private var pauseRequested = false
    private var cancelRequested = false

    init() {
        seedFromBuiltInCatalog()
    }

    var isEnabled: Bool {
        UserDefaults.standard.bool(forKey: Self.enabledStorageKey)
    }

    func setEnabled(_ enabled: Bool) {
        UserDefaults.standard.set(enabled, forKey: Self.enabledStorageKey)
        if enabled {
            refreshCatalog()
        }
    }

    private func seedFromBuiltInCatalog() {
        var seeded: [String: OnlineCatalogItem] = [:]
        for entry in ElfCatalog.entries {
            if let sz = entry.defaultOnlineBytes, sz > 0 {
                seeded[entry.id] = OnlineCatalogItem(
                    gameId: entry.id,
                    gameName: entry.titleZh,
                    totalBytes: sz,
                    baseBytes: sz,
                    fileCount: 0,
                    manifestUrl: "\(Self.cdnRoot)/\(entry.id)/manifest.json",
                    hasCnPatch: false,
                    updatedAt: ""
                )
            }
        }
        items = seeded
    }

    func item(for gameID: String) -> OnlineCatalogItem? {
        items[gameID.lowercased()]
    }

    func hasOnlineBase(for gameID: String) -> Bool {
        item(for: gameID) != nil
    }

    func hasOnlineCnPatch(for gameID: String) -> Bool {
        item(for: gameID)?.hasCnPatch == true
    }

    func refreshCatalog() {
        guard !isRefreshing else { return }
        isRefreshing = true
        lastError = nil
        Task {
            do {
                let fetched = try await Self.fetchLiveCatalog()
                var merged = self.items
                for (k, v) in fetched { merged[k] = v }
                self.items = merged
                self.isRefreshing = false
            } catch {
                self.lastError = error.localizedDescription
                self.isRefreshing = false
            }
        }
    }

    func startInstall(gameID: String, onCompleted: @escaping () -> Void) {
        guard activeTask == nil else { return }
        let slug = gameID.lowercased()
        activeGameID = slug
        pauseRequested = false
        cancelRequested = false
        phase = .fetchingManifest

        activeTask = Task {
            do {
                let manifest = try await Self.fetchManifest(for: slug)
                let entries = manifest.baseEntries
                guard !entries.isEmpty else { throw OnlineInstallerError.invalidManifest }
                let totalBytes = entries.reduce(Int64(0)) { $0 + max(0, $1.size) }

                let free = HubPaths.freeDiskBytes(at: HubPaths.gamesDir)
                if free > 0 && totalBytes + 64 * 1024 * 1024 > free {
                    throw OnlineInstallerError.insufficientSpace
                }

                let stagingDir = HubPaths.gamesDir.appendingPathComponent(".staging_\(slug)", isDirectory: true)
                let fm = FileManager.default
                try fm.createDirectory(at: stagingDir, withIntermediateDirectories: true)

                var doneBeforeCurrent: Int64 = 0
                let startTime = Date()
                var downloadedZips: [URL] = []

                for (idx, entry) in entries.enumerated() {
                    try checkControl()
                    guard Self.isSafeRelPath(entry.path) else { throw OnlineInstallerError.invalidManifest }
                    let finalURL = stagingDir.appendingPathComponent(entry.path)
                    try fm.createDirectory(at: finalURL.deletingLastPathComponent(), withIntermediateDirectories: true)

                    if fm.fileExists(atPath: finalURL.path),
                       let existingSha = try? Self.sha256File(finalURL),
                       existingSha.caseInsensitiveCompare(entry.sha256) == .orderedSame {
                        doneBeforeCurrent += entry.size
                        if entry.extract { downloadedZips.append(finalURL) }
                        continue
                    }

                    let partURL = finalURL.appendingPathExtension("part")
                    try await Self.downloadWithResume(
                        cdnRoot: "\(Self.cdnRoot)/\(slug)",
                        entry: entry,
                        partURL: partURL,
                        checkControl: { [weak self] in
                            guard let self else { throw OnlineInstallerError.cancelled }
                            try await self.checkControlAsync()
                        },
                        onProgress: { [weak self] fileDone in
                            let overall = doneBeforeCurrent + fileDone
                            let elapsed = max(0.2, Date().timeIntervalSince(startTime))
                            let speed = Int64(Double(overall) / elapsed)
                            Task { @MainActor in
                                self?.phase = .downloading(
                                    fileIndex: idx + 1,
                                    fileCount: entries.count,
                                    currentFile: (entry.path as NSString).lastPathComponent,
                                    doneBytes: min(overall, totalBytes),
                                    totalBytes: totalBytes,
                                    speedBps: speed
                                )
                            }
                        }
                    )

                    try checkControl()
                    phase = .verifying(currentFile: (entry.path as NSString).lastPathComponent)
                    let actualSha = try await Task.detached(priority: .userInitiated) {
                        try Self.sha256File(partURL)
                    }.value
                    guard actualSha.caseInsensitiveCompare(entry.sha256) == .orderedSame else {
                        try? fm.removeItem(at: partURL)
                        throw OnlineInstallerError.checksumMismatch(entry.path)
                    }
                    if fm.fileExists(atPath: finalURL.path) { try fm.removeItem(at: finalURL) }
                    try fm.moveItem(at: partURL, to: finalURL)
                    doneBeforeCurrent += entry.size
                    if entry.extract { downloadedZips.append(finalURL) }
                }

                for zipURL in downloadedZips {
                    try checkControl()
                    let zipName = zipURL.lastPathComponent
                    phase = .extracting(currentFile: zipName, doneBytes: 0, totalBytes: totalBytes)
                    try await Task.detached(priority: .userInitiated) { [weak self] in
                        _ = try LocalGameImporter.extractArchive(zipURL, to: stagingDir) { done, file in
                            Task { @MainActor in
                                self?.phase = .extracting(currentFile: file, doneBytes: done, totalBytes: totalBytes)
                            }
                        }
                    }.value
                    try? fm.removeItem(at: zipURL)
                }

                try checkControl()
                let detectedRoot = ElfCatalog.findGameRoot(in: stagingDir, maxDepth: 3)?.root ?? stagingDir
                let targetDir = HubPaths.gameContainerDir(for: slug)
                let oldBackup = HubPaths.gamesDir.appendingPathComponent(".replace_\(UUID().uuidString)", isDirectory: true)
                let hadOld = fm.fileExists(atPath: targetDir.path)
                if hadOld { try fm.moveItem(at: targetDir, to: oldBackup) }
                do {
                    try fm.moveItem(at: detectedRoot, to: targetDir)
                    if hadOld { try? fm.removeItem(at: oldBackup) }
                    try? fm.removeItem(at: stagingDir)
                } catch {
                    if hadOld && !fm.fileExists(atPath: targetDir.path) {
                        try? fm.moveItem(at: oldBackup, to: targetDir)
                    }
                    throw error
                }

                phase = .completed
                activeTask = nil
                onCompleted()
            } catch OnlineInstallerError.paused {
                if case .downloading(_, _, _, let done, let total, _) = phase {
                    phase = .paused(doneBytes: done, totalBytes: total)
                } else {
                    phase = .paused(doneBytes: 0, totalBytes: 0)
                }
                activeTask = nil
            } catch OnlineInstallerError.cancelled {
                let stagingDir = HubPaths.gamesDir.appendingPathComponent(".staging_\(slug)", isDirectory: true)
                try? FileManager.default.removeItem(at: stagingDir)
                phase = .idle
                activeGameID = nil
                activeTask = nil
            } catch {
                phase = .failed(error.localizedDescription)
                activeTask = nil
            }
        }
    }

    func pauseInstall() {
        pauseRequested = true
    }

    func cancelInstall() {
        cancelRequested = true
        activeTask?.cancel()
        if let slug = activeGameID, activeTask == nil {
            let stagingDir = HubPaths.gamesDir.appendingPathComponent(".staging_\(slug)", isDirectory: true)
            try? FileManager.default.removeItem(at: stagingDir)
            phase = .idle
            activeGameID = nil
        }
    }

    private func checkControl() throws {
        if cancelRequested || Task.isCancelled { throw OnlineInstallerError.cancelled }
        if pauseRequested { throw OnlineInstallerError.paused }
    }

    private func checkControlAsync() async throws {
        try checkControl()
    }

    // MARK: - Online CN Patch Download

    static func downloadAndApplyOnlineCnPatch(
        gameID: String,
        gameRoot: URL,
        onStatus: @escaping (String) -> Void
    ) async throws -> Int {
        let slug = gameID.lowercased()
        onStatus(hubText("mod.online_fetching"))
        let manifest = try await fetchManifest(for: slug)
        guard let patchEntry = manifest.cnPatchEntries.first else {
            throw OnlineInstallerError.noCnPatchAvailable
        }
        let tempDir = HubPaths.tempDir.appendingPathComponent("cnpatch_\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: tempDir) }

        let partURL = tempDir.appendingPathComponent("patch.zip.part")
        let zipURL = tempDir.appendingPathComponent("patch.zip")
        try await downloadWithResume(
            cdnRoot: "\(cdnRoot)/\(slug)",
            entry: patchEntry,
            partURL: partURL,
            checkControl: {},
            onProgress: { done in
                onStatus(hubText("mod.online_downloading", HubPaths.formatBytes(done), HubPaths.formatBytes(patchEntry.size)))
            }
        )
        onStatus(hubText("mod.online_verifying"))
        let actualSha = try sha256File(partURL)
        guard actualSha.caseInsensitiveCompare(patchEntry.sha256) == .orderedSame else {
            throw OnlineInstallerError.checksumMismatch(patchEntry.path)
        }
        try FileManager.default.moveItem(at: partURL, to: zipURL)
        onStatus(hubText("mod.online_applying"))
        return try ModManager.applyPatchArchive(zipURL, to: gameRoot)
    }

    // MARK: - Network Helpers

    private static func isSafeRelPath(_ p: String) -> Bool {
        guard !p.isEmpty, !p.hasPrefix("/"), !p.hasSuffix("/"), !p.contains("\\"), !p.contains("\0") else {
            return false
        }
        return !p.split(separator: "/").contains { $0.isEmpty || $0 == "." || $0 == ".." }
    }

    nonisolated static func fetchLiveCatalog() async throws -> [String: OnlineCatalogItem] {
        guard let url = URL(string: "\(cdnRoot)/catalog.json") else {
            throw OnlineInstallerError.invalidManifest
        }
        var req = URLRequest(url: url, timeoutInterval: 15)
        req.setValue("ElfHub/1.1 (iOS)", forHTTPHeaderField: "User-Agent")
        let (data, resp) = try await URLSession.shared.data(for: req)
        let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
        guard code == 200 else { throw OnlineInstallerError.httpError(code) }

        guard let root = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw OnlineInstallerError.invalidManifest
        }
        var out: [String: OnlineCatalogItem] = [:]
        func parseItem(hint: String?, obj: [String: Any]) {
            let slug = ((obj["gameId"] as? String) ?? (obj["id"] as? String) ?? hint ?? "")
                .trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
            guard !slug.isEmpty else { return }
            let total = (obj["totalBytes"] as? NSNumber)?.int64Value ?? -1
            let baseRaw = (obj["baseBytes"] as? NSNumber)?.int64Value ?? total
            let base = baseRaw > 0 ? baseRaw : total
            let hasCn = (obj["hasCnPatch"] as? Bool) ?? (obj["hasOnlineCnPatch"] as? Bool) ?? false
            out[slug] = OnlineCatalogItem(
                gameId: slug,
                gameName: (obj["gameName"] as? String) ?? (obj["title"] as? String) ?? slug,
                totalBytes: total,
                baseBytes: base,
                fileCount: (obj["fileCount"] as? NSNumber)?.intValue ?? 0,
                manifestUrl: (obj["manifestUrl"] as? String) ?? "\(cdnRoot)/\(slug)/manifest.json",
                hasCnPatch: hasCn,
                updatedAt: (obj["updatedAt"] as? String) ?? ""
            )
        }
        if let dict = root["games"] as? [String: Any] {
            for (k, v) in dict {
                if let obj = v as? [String: Any] { parseItem(hint: k, obj: obj) }
            }
        } else if let arr = root["games"] as? [[String: Any]] {
            for obj in arr { parseItem(hint: nil, obj: obj) }
        }
        return out
    }

    nonisolated static func fetchManifest(for slug: String) async throws -> OnlineManifest {
        guard let url = URL(string: "\(cdnRoot)/\(slug)/manifest.json") else {
            throw OnlineInstallerError.invalidManifest
        }
        var req = URLRequest(url: url, timeoutInterval: 20)
        req.setValue("ElfHub/1.1 (iOS)", forHTTPHeaderField: "User-Agent")
        let (data, resp) = try await URLSession.shared.data(for: req)
        let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
        guard code == 200 else { throw OnlineInstallerError.httpError(code) }

        guard let root = try JSONSerialization.jsonObject(with: data) as? [String: Any],
              let rawFiles = root["files"] as? [[String: Any]] else {
            throw OnlineInstallerError.invalidManifest
        }
        let files: [OnlineManifestEntry] = rawFiles.compactMap { obj in
            guard let path = obj["path"] as? String,
                  let sha = obj["sha256"] as? String else { return nil }
            let key = (obj["key"] as? String) ?? path
            let size = (obj["size"] as? NSNumber)?.int64Value ?? 0
            let extract = (obj["extract"] as? Bool) ?? false
            return OnlineManifestEntry(path: path, key: key, size: size, sha256: sha, extract: extract)
        }
        return OnlineManifest(
            gameName: (root["gameName"] as? String) ?? slug,
            baseName: (root["baseName"] as? String) ?? slug,
            totalBytes: (root["totalBytes"] as? NSNumber)?.int64Value ?? files.reduce(0) { $0 + $1.size },
            files: files
        )
    }

    nonisolated static func downloadWithResume(
        cdnRoot: String,
        entry: OnlineManifestEntry,
        partURL: URL,
        checkControl: @escaping () async throws -> Void,
        onProgress: @escaping (Int64) -> Void
    ) async throws {
        let encodedKey = entry.key
            .split(separator: "/")
            .map { $0.addingPercentEncoding(withAllowedCharacters: .urlPathAllowed) ?? String($0) }
            .joined(separator: "/")
        guard let url = URL(string: "\(cdnRoot)/files/\(encodedKey)") else {
            throw OnlineInstallerError.invalidManifest
        }

        let fm = FileManager.default
        var existingSize: Int64 = 0
        if fm.fileExists(atPath: partURL.path),
           let attrs = try? fm.attributesOfItem(atPath: partURL.path),
           let sz = attrs[.size] as? NSNumber {
            existingSize = sz.int64Value
        }
        if existingSize > entry.size && entry.size > 0 {
            try? fm.removeItem(at: partURL)
            existingSize = 0
        }
        if entry.size > 0 && existingSize == entry.size {
            onProgress(existingSize)
            return
        }

        var req = URLRequest(url: url, timeoutInterval: 60)
        req.setValue("ElfHub/1.1 (iOS)", forHTTPHeaderField: "User-Agent")
        if existingSize > 0 {
            req.setValue("bytes=\(existingSize)-", forHTTPHeaderField: "Range")
        }

        let (bytesStream, resp) = try await URLSession.shared.bytes(for: req)
        let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
        if existingSize > 0 && code == 200 {
            // Server ignored Range header; restart cleanly.
            try? fm.removeItem(at: partURL)
            existingSize = 0
        } else if code != 200 && code != 206 {
            throw OnlineInstallerError.httpError(code)
        }

        if !fm.fileExists(atPath: partURL.path) {
            fm.createFile(atPath: partURL.path, contents: nil)
        }
        let fh = try FileHandle(forWritingTo: partURL)
        defer { try? fh.close() }
        _ = try fh.seekToEnd()

        var buffer = Data()
        buffer.reserveCapacity(256 * 1024)
        var written = existingSize
        var lastReported = existingSize

        for try await byte in bytesStream {
            buffer.append(byte)
            if buffer.count >= 65536 {
                try await checkControl()
                try fh.write(contentsOf: buffer)
                written += Int64(buffer.count)
                buffer.removeAll(keepingCapacity: true)
                if written - lastReported >= 256 * 1024 {
                    lastReported = written
                    onProgress(written)
                }
            }
        }
        if !buffer.isEmpty {
            try fh.write(contentsOf: buffer)
            written += Int64(buffer.count)
        }
        onProgress(written)
    }

    nonisolated static func sha256File(_ url: URL) throws -> String {
        let fh = try FileHandle(forReadingFrom: url)
        defer { try? fh.close() }
        var hasher = SHA256()
        while true {
            let chunk = try fh.read(upToCount: 512 * 1024) ?? Data()
            if chunk.isEmpty { break }
            hasher.update(data: chunk)
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }
}
