import CryptoKit
import Darwin
import Foundation
import SwiftUI

struct OnlineTerms: Codable {
    let title: String
    let msg: String
    let agree: String

    private static let cachedMap: [String: OnlineTerms] = {
        guard let url = Bundle.main.url(forResource: "online-terms", withExtension: "json", subdirectory: "Catalog"),
              let data = try? Data(contentsOf: url),
              let map = try? JSONDecoder().decode([String: OnlineTerms].self, from: data) else {
            return [:]
        }
        return map
    }()

    static func load(for language: HubLanguage = HubLanguage.current) -> OnlineTerms {
        let key = language.resolved().rawValue
        if let hit = cachedMap[key] ?? cachedMap["en"] ?? cachedMap.values.first {
            return hit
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

    @Published var isEnabled: Bool
    @Published var items: [String: OnlineCatalogItem] = [:]
    @Published var isRefreshing = false
    @Published var lastError: String?
    @Published var activeGameID: String?
    @Published var phase: OnlineInstallPhase = .idle

    var isInstallInFlight: Bool {
        activeTask != nil
    }

    private var activeTask: Task<Void, Never>?
    private var activeDownloadHandle: ActiveDownloadHandle?
    private var pauseRequested = false
    private var cancelRequested = false

    init() {
        self.isEnabled = UserDefaults.standard.bool(forKey: Self.enabledStorageKey)
        seedFromBuiltInCatalog()
    }

    func setEnabled(_ enabled: Bool) {
        UserDefaults.standard.set(enabled, forKey: Self.enabledStorageKey)
        isEnabled = enabled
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
        let manifestURLString = item(for: slug)?.manifestUrl
        activeGameID = slug
        pauseRequested = false
        cancelRequested = false
        phase = .fetchingManifest

        activeTask = Task {
            defer {
                self.activeDownloadHandle = nil
            }
            do {
                let manifest = try await Self.fetchManifest(for: slug, manifestURL: manifestURLString)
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

                let baseCdnRoot = Self.downloadBaseURL(for: slug, manifestURL: manifestURLString)
                var doneBeforeCurrent: Int64 = 0
                var sessionBytesPriorFiles: Int64 = 0
                let startTime = Date()
                var downloadedZips: [URL] = []

                for (idx, entry) in entries.enumerated() {
                    try checkControl()
                    guard Self.isSafeRelPath(entry.path) else { throw OnlineInstallerError.invalidManifest }
                    let finalURL = stagingDir.appendingPathComponent(entry.path)
                    try fm.createDirectory(at: finalURL.deletingLastPathComponent(), withIntermediateDirectories: true)

                    if fm.fileExists(atPath: finalURL.path) {
                        let existingSha = try? await Task.detached(priority: .userInitiated) {
                            try Self.sha256File(finalURL)
                        }.value
                        if let existingSha, existingSha.caseInsensitiveCompare(entry.sha256) == .orderedSame {
                            doneBeforeCurrent += entry.size
                            if entry.extract { downloadedZips.append(finalURL) }
                            continue
                        }
                    }

                    let partURL = finalURL.appendingPathExtension("part")
                    let handle = ActiveDownloadHandle()
                    self.activeDownloadHandle = handle
                    if pauseRequested { handle.stop(reason: .paused) }
                    if cancelRequested { handle.stop(reason: .cancelled) }

                    let baseDone = doneBeforeCurrent
                    let baseSessionDone = sessionBytesPriorFiles
                    let fileSessionBytes = try await Self.downloadWithResume(
                        cdnRoot: baseCdnRoot,
                        entry: entry,
                        partURL: partURL,
                        handle: handle,
                        onProgress: { [weak self] fileTotalDone, fileSessionDone in
                            let overall = baseDone + fileTotalDone
                            let sessionTotal = baseSessionDone + fileSessionDone
                            let elapsed = max(0.2, Date().timeIntervalSince(startTime))
                            let speed = Int64(Double(sessionTotal) / elapsed)
                            Task { @MainActor in
                                guard let self, !self.pauseRequested, !self.cancelRequested else { return }
                                self.phase = .downloading(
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
                    self.activeDownloadHandle = nil
                    sessionBytesPriorFiles += fileSessionBytes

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
                activeGameID = nil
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
        activeDownloadHandle?.stop(reason: .paused)
    }

    func cancelInstall() {
        cancelRequested = true
        activeDownloadHandle?.stop(reason: .cancelled)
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

    // MARK: - Online CN Patch Download

    nonisolated static func downloadAndApplyOnlineCnPatch(
        gameID: String,
        manifestURL: String? = nil,
        gameRoot: URL,
        onStatus: @escaping (String) -> Void
    ) async throws -> Int {
        let slug = gameID.lowercased()
        onStatus(hubText("mod.online_fetching"))
        let manifest = try await fetchManifest(for: slug, manifestURL: manifestURL)
        guard let patchEntry = manifest.cnPatchEntries.first else {
            throw OnlineInstallerError.noCnPatchAvailable
        }
        let tempDir = HubPaths.tempDir.appendingPathComponent("cnpatch_\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: tempDir) }

        let partURL = tempDir.appendingPathComponent("patch.zip.part")
        let zipURL = tempDir.appendingPathComponent("patch.zip")
        let baseCdnRoot = downloadBaseURL(for: slug, manifestURL: manifestURL)
        _ = try await downloadWithResume(
            cdnRoot: baseCdnRoot,
            entry: patchEntry,
            partURL: partURL,
            handle: nil,
            onProgress: { done, _ in
                onStatus(hubText("mod.online_downloading", HubPaths.formatBytes(done), HubPaths.formatBytes(patchEntry.size)))
            }
        )
        onStatus(hubText("mod.online_verifying"))
        let actualSha = try await Task.detached(priority: .userInitiated) {
            try Self.sha256File(partURL)
        }.value
        guard actualSha.caseInsensitiveCompare(patchEntry.sha256) == .orderedSame else {
            throw OnlineInstallerError.checksumMismatch(patchEntry.path)
        }
        try FileManager.default.moveItem(at: partURL, to: zipURL)
        onStatus(hubText("mod.online_applying"))
        return try await Task.detached(priority: .userInitiated) {
            try ModManager.applyPatchArchive(zipURL, to: gameRoot)
        }.value
    }

    // MARK: - Network Helpers

    nonisolated static let rfc3986Unreserved = CharacterSet(
        charactersIn: "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~"
    )

    nonisolated static func encodePathSegments(_ path: String) -> String {
        path.split(separator: "/", omittingEmptySubsequences: false)
            .map { String($0).addingPercentEncoding(withAllowedCharacters: rfc3986Unreserved) ?? String($0) }
            .joined(separator: "/")
    }

    nonisolated private static func isValidSha256(_ value: String) -> Bool {
        guard value.count == 64 else { return false }
        return value.utf8.allSatisfy {
            ($0 >= 48 && $0 <= 57) || ($0 >= 65 && $0 <= 70) || ($0 >= 97 && $0 <= 102)
        }
    }

    nonisolated private static func downloadBaseURL(for slug: String, manifestURL: String?) -> String {
        if let manifestURL, !manifestURL.isEmpty, let parsed = URL(string: manifestURL) {
            let base = parsed.deletingLastPathComponent().absoluteString
            return base.hasSuffix("/") ? String(base.dropLast()) : base
        }
        return "\(cdnRoot)/\(encodePathSegments(slug))"
    }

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

    nonisolated static func fetchManifest(for slug: String, manifestURL: String? = nil) async throws -> OnlineManifest {
        let resolvedURL: URL?
        if let manifestURL, !manifestURL.isEmpty {
            resolvedURL = URL(string: manifestURL)
        } else {
            resolvedURL = URL(string: "\(cdnRoot)/\(encodePathSegments(slug))/manifest.json")
        }
        guard let url = resolvedURL else {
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
        var files: [OnlineManifestEntry] = []
        files.reserveCapacity(rawFiles.count)
        for obj in rawFiles {
            guard let path = obj["path"] as? String,
                  let sha = obj["sha256"] as? String,
                  isValidSha256(sha) else {
                throw OnlineInstallerError.invalidManifest
            }
            let key = (obj["key"] as? String) ?? path
            let size = (obj["size"] as? NSNumber)?.int64Value ?? 0
            let extract = (obj["extract"] as? Bool) ?? false
            files.append(OnlineManifestEntry(path: path, key: key, size: size, sha256: sha, extract: extract))
        }
        return OnlineManifest(
            gameName: (root["gameName"] as? String) ?? slug,
            baseName: (root["baseName"] as? String) ?? slug,
            totalBytes: (root["totalBytes"] as? NSNumber)?.int64Value ?? files.reduce(0) { $0 + $1.size },
            files: files
        )
    }

    @discardableResult
    nonisolated static func downloadWithResume(
        cdnRoot: String,
        entry: OnlineManifestEntry,
        partURL: URL,
        handle: ActiveDownloadHandle?,
        onProgress: @escaping (Int64, Int64) -> Void
    ) async throws -> Int64 {
        let encodedKey = encodePathSegments(entry.key)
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
            onProgress(existingSize, 0)
            return 0
        }

        var req = URLRequest(url: url, timeoutInterval: 60)
        req.setValue("ElfHub/1.1 (iOS)", forHTTPHeaderField: "User-Agent")
        if existingSize > 0 {
            req.setValue("bytes=\(existingSize)-", forHTTPHeaderField: "Range")
        }

        let effectiveHandle = handle ?? ActiveDownloadHandle()
        return try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { continuation in
                let delegate = ChunkedFileDownloader(
                    partURL: partURL,
                    existingSize: existingSize,
                    handle: effectiveHandle,
                    onProgress: onProgress,
                    completion: { result in
                        continuation.resume(with: result)
                    }
                )
                let config = URLSessionConfiguration.ephemeral
                config.timeoutIntervalForRequest = 60
                config.timeoutIntervalForResource = 3600
                let queue = OperationQueue()
                queue.maxConcurrentOperationCount = 1
                queue.qualityOfService = .userInitiated
                let session = URLSession(configuration: config, delegate: delegate, delegateQueue: queue)
                let task = session.dataTask(with: req)
                effectiveHandle.attach(task)
                task.resume()
            }
        } onCancel: {
            effectiveHandle.stop(reason: .cancelled)
        }
    }

    nonisolated static func sha256File(_ url: URL) throws -> String {
        let fh = try FileHandle(forReadingFrom: url)
        defer { try? fh.close() }
        var hasher = SHA256()
        while true {
            let done: Bool = try autoreleasepool {
                let chunk = try fh.read(upToCount: 512 * 1024) ?? Data()
                if chunk.isEmpty { return true }
                hasher.update(data: chunk)
                return false
            }
            if done { break }
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }
}

final class ActiveDownloadHandle: @unchecked Sendable {
    private let lock = NSLock()
    private var task: URLSessionDataTask?
    private var stopReason: OnlineInstallerError?

    func attach(_ task: URLSessionDataTask) {
        lock.lock()
        let reason = stopReason
        self.task = task
        lock.unlock()
        if reason != nil {
            task.cancel()
        }
    }

    func stop(reason: OnlineInstallerError) {
        lock.lock()
        if stopReason == nil { stopReason = reason }
        let t = task
        lock.unlock()
        t?.cancel()
    }

    var currentStopReason: OnlineInstallerError? {
        lock.lock()
        defer { lock.unlock() }
        return stopReason
    }
}

private final class ChunkedFileDownloader: NSObject, URLSessionDataDelegate {
    private let partURL: URL
    private var written: Int64
    private var sessionWritten: Int64 = 0
    private var lastReported: Int64
    private var lastReportTime: CFAbsoluteTime = 0
    private let handle: ActiveDownloadHandle
    private let onProgress: (Int64, Int64) -> Void
    private var completion: ((Result<Int64, Error>) -> Void)?

    private var outFd: Int32 = -1
    private var writeBuffer = Data()
    private let flushThreshold = 128 * 1024
    private var streamError: Error?

    init(
        partURL: URL,
        existingSize: Int64,
        handle: ActiveDownloadHandle,
        onProgress: @escaping (Int64, Int64) -> Void,
        completion: @escaping (Result<Int64, Error>) -> Void
    ) {
        self.partURL = partURL
        self.written = existingSize
        self.lastReported = existingSize
        self.handle = handle
        self.onProgress = onProgress
        self.completion = completion
        super.init()
        self.writeBuffer.reserveCapacity(256 * 1024)
    }

    deinit {
        if outFd >= 0 {
            close(outFd)
            outFd = -1
        }
    }

    private func writeAll(_ data: Data) -> Bool {
        guard outFd >= 0, !data.isEmpty else { return true }
        return data.withUnsafeBytes { rawBuf in
            guard let base = rawBuf.baseAddress else { return true }
            var offset = 0
            let total = rawBuf.count
            while offset < total {
                let n = Darwin.write(outFd, base.advanced(by: offset), total - offset)
                if n < 0 {
                    if errno == EINTR { continue }
                    if errno == ENOSPC {
                        streamError = OnlineInstallerError.insufficientSpace
                    } else {
                        streamError = NSError(domain: NSPOSIXErrorDomain, code: Int(errno))
                    }
                    return false
                }
                if n == 0 {
                    streamError = NSError(domain: NSPOSIXErrorDomain, code: Int(EIO))
                    return false
                }
                offset += n
            }
            return true
        }
    }

    private func flushBuffer() -> Bool {
        guard !writeBuffer.isEmpty else { return true }
        let ok = writeAll(writeBuffer)
        writeBuffer.removeAll(keepingCapacity: true)
        return ok
    }

    func urlSession(
        _ session: URLSession,
        dataTask: URLSessionDataTask,
        didReceive response: URLResponse,
        completionHandler: @escaping (URLSession.ResponseDisposition) -> Void
    ) {
        if let reason = handle.currentStopReason {
            streamError = reason
            completionHandler(.cancel)
            return
        }
        let code = (response as? HTTPURLResponse)?.statusCode ?? 0
        var openFlags: Int32 = O_WRONLY | O_CREAT | O_CLOEXEC
        if written > 0 && code == 200 {
            // Server ignored Range header; restart cleanly.
            openFlags |= O_TRUNC
            written = 0
            sessionWritten = 0
            lastReported = 0
        } else if code != 200 && code != 206 {
            streamError = OnlineInstallerError.httpError(code)
            completionHandler(.cancel)
            return
        } else if written > 0 {
            openFlags |= O_APPEND
        } else {
            openFlags |= O_TRUNC
        }

        let fd = Darwin.open(partURL.path, openFlags, 0o644)
        if fd < 0 {
            streamError = errno == ENOSPC
                ? OnlineInstallerError.insufficientSpace
                : NSError(domain: NSPOSIXErrorDomain, code: Int(errno))
            completionHandler(.cancel)
            return
        }
        outFd = fd
        completionHandler(.allow)
    }

    func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive data: Data) {
        autoreleasepool {
            if let reason = handle.currentStopReason {
                streamError = reason
                dataTask.cancel()
                return
            }
            guard streamError == nil, outFd >= 0 else { return }

            if writeBuffer.isEmpty && data.count >= flushThreshold {
                if !writeAll(data) {
                    dataTask.cancel()
                    return
                }
            } else {
                writeBuffer.append(data)
                if writeBuffer.count >= flushThreshold {
                    if !flushBuffer() {
                        dataTask.cancel()
                        return
                    }
                }
            }

            let delta = Int64(data.count)
            written += delta
            sessionWritten += delta
            let now = CFAbsoluteTimeGetCurrent()
            if written - lastReported >= 256 * 1024 || now - lastReportTime >= 0.15 {
                lastReported = written
                lastReportTime = now
                onProgress(written, sessionWritten)
            }
        }
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        if outFd >= 0 {
            _ = flushBuffer()
            close(outFd)
            outFd = -1
        }
        session.finishTasksAndInvalidate()

        guard let finish = completion else { return }
        completion = nil

        if let reason = handle.currentStopReason {
            finish(.failure(reason))
        } else if let streamError {
            finish(.failure(streamError))
        } else if let error {
            let nsErr = error as NSError
            if nsErr.domain == NSURLErrorDomain && nsErr.code == NSURLErrorCancelled {
                finish(.failure(handle.currentStopReason ?? OnlineInstallerError.cancelled))
            } else {
                finish(.failure(error))
            }
        } else {
            onProgress(written, sessionWritten)
            finish(.success(sessionWritten))
        }
    }
}
