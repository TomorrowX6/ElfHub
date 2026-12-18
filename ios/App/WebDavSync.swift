import CryptoKit
import Foundation
import Security
import SwiftUI

struct WebDavConfig: Codable, Equatable {
    static let defaultRemotePath = "/ElfHub/Saves"

    var enabled = false
    var autoSync = true
    var serverURL = ""
    var username = ""
    var remotePath = WebDavConfig.defaultRemotePath
    var lastSyncTime: Date?

    var isConfigured: Bool {
        !serverURL.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
    }

    var isActive: Bool {
        enabled && isConfigured
    }

    func normalizedServerURL() -> String {
        var s = serverURL.trimmingCharacters(in: .whitespacesAndNewlines)
        while s.hasSuffix("/") { s.removeLast() }
        return s
    }

    func normalizedRemotePath() -> String {
        var p = remotePath.trimmingCharacters(in: .whitespacesAndNewlines)
        if p.isEmpty { p = Self.defaultRemotePath }
        if !p.hasPrefix("/") { p = "/" + p }
        while p.count > 1 && p.hasSuffix("/") { p.removeLast() }
        return p
    }
}

struct WebDavSyncSummary: Equatable {
    var pulled = 0
    var pushed = 0
    var conflicts = 0
    var skipped = 0
}

enum WebDavError: LocalizedError {
    case notConfigured
    case invalidURL
    case httpStatus(Int, String)
    case network(String)

    var errorDescription: String? {
        switch self {
        case .notConfigured: return hubText("webdav.error_not_configured")
        case .invalidURL: return hubText("webdav.error_invalid_url")
        case .httpStatus(let code, let msg): return "WebDAV HTTP \(code): \(msg)"
        case .network(let msg): return msg
        }
    }
}

private actor WebDavSlugSyncGate {
    private var lockedSlugs: Set<String> = []
    private var waiters: [String: [CheckedContinuation<Void, Never>]] = [:]

    func acquire(slug: String) async {
        if !lockedSlugs.contains(slug) {
            lockedSlugs.insert(slug)
            return
        }
        await withCheckedContinuation { (continuation: CheckedContinuation<Void, Never>) in
            waiters[slug, default: []].append(continuation)
        }
    }

    func release(slug: String) {
        if var queue = waiters[slug], !queue.isEmpty {
            let next = queue.removeFirst()
            if queue.isEmpty {
                waiters.removeValue(forKey: slug)
            } else {
                waiters[slug] = queue
            }
            next.resume()
        } else {
            lockedSlugs.remove(slug)
        }
    }

    func waitUntilIdle(slug: String) async {
        await acquire(slug: slug)
        release(slug: slug)
    }
}

enum WebDavSync {
    private static let syncGate = WebDavSlugSyncGate()
    private static let configDefaultsKey = "hub.webdav.config"
    private static let keychainService = "io.github.elfhub.webdav"
    private static let keychainAccount = "password"

    private struct SyncRecord: Codable {
        var localSha256: String
        var remoteEtag: String?
        var remoteModified: String?
    }

    private struct RemoteEntry {
        var href: String
        var name: String
        var isCollection: Bool
        var etag: String?
        var lastModified: String?
    }

    static func loadConfig() -> WebDavConfig {
        guard let data = UserDefaults.standard.data(forKey: configDefaultsKey),
              let cfg = try? JSONDecoder().decode(WebDavConfig.self, from: data) else {
            return WebDavConfig()
        }
        return cfg
    }

    static func saveConfig(_ config: WebDavConfig) {
        if let data = try? JSONEncoder().encode(config) {
            UserDefaults.standard.set(data, forKey: configDefaultsKey)
        }
    }

    static func loadPassword() -> String {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: keychainService,
            kSecAttrAccount as String: keychainAccount,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne
        ]
        var out: AnyObject?
        guard SecItemCopyMatching(query as CFDictionary, &out) == errSecSuccess,
              let data = out as? Data,
              let str = String(data: data, encoding: .utf8) else {
            return ""
        }
        return str
    }

    static func savePassword(_ password: String) {
        let base: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: keychainService,
            kSecAttrAccount as String: keychainAccount
        ]
        SecItemDelete(base as CFDictionary)
        guard !password.isEmpty, let data = password.data(using: .utf8) else { return }
        var item = base
        item[kSecValueData as String] = data
        item[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        SecItemAdd(item as CFDictionary, nil)
    }

    static func testConnection(config: WebDavConfig, password: String) async throws {
        guard config.isConfigured else { throw WebDavError.notConfigured }
        guard let url = makeURL(config: config, subpath: "") else { throw WebDavError.invalidURL }
        var req = authorizedRequest(url: url, method: "PROPFIND", config: config, password: password)
        req.setValue("0", forHTTPHeaderField: "Depth")
        let (_, resp) = try await URLSession.shared.data(for: req)
        let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
        if code == 404 {
            try await ensureRemoteCollection(config: config, password: password, path: config.normalizedRemotePath())
            return
        }
        guard (200...299).contains(code) || code == 207 else {
            throw WebDavError.httpStatus(code, HTTPURLResponse.localizedString(forStatusCode: code))
        }
    }

    static func waitForPendingSync(gameID: String) async {
        let slug = HubPaths.sanitizeSlug(gameID)
        await syncGate.waitUntilIdle(slug: slug)
    }

    static func syncGame(
        gameID: String,
        config: WebDavConfig = loadConfig(),
        password: String = loadPassword(),
        requestTimeout: TimeInterval = 25
    ) async throws -> WebDavSyncSummary {
        guard config.isActive else { throw WebDavError.notConfigured }
        let slug = HubPaths.sanitizeSlug(gameID)
        await syncGate.acquire(slug: slug)
        do {
            let summary = try await performSyncGame(
                slug: slug,
                config: config,
                password: password,
                requestTimeout: requestTimeout
            )
            await syncGate.release(slug: slug)
            return summary
        } catch {
            await syncGate.release(slug: slug)
            throw error
        }
    }

    private static func performSyncGame(
        slug: String,
        config: WebDavConfig,
        password: String,
        requestTimeout: TimeInterval
    ) async throws -> WebDavSyncSummary {
        let remoteBase = config.normalizedRemotePath()
        let remoteGamePath = "\(remoteBase)/\(slug)"
        try await ensureRemoteCollection(config: config, password: password, path: remoteGamePath, timeout: requestTimeout)

        let fm = FileManager.default
        let localDir = SaveManager.saveDir(for: slug)
        let stateFile = localDir.appendingPathComponent(".webdav_sync_state.json")
        var state: [String: SyncRecord] = (try? Data(contentsOf: stateFile)).flatMap {
            try? JSONDecoder().decode([String: SyncRecord].self, from: $0)
        } ?? [:]
        var stateDirty = false
        defer {
            if stateDirty, let encoded = try? JSONEncoder().encode(state) {
                try? encoded.write(to: stateFile, options: .atomic)
            }
        }

        let localFiles = Dictionary(
            SaveManager.listSaveFiles(for: slug).map { ($0.relativePath, $0) },
            uniquingKeysWith: { _, latest in latest }
        )
        let remoteEntries = try await listRemoteFilesRecursive(
            config: config,
            password: password,
            remoteDirPath: remoteGamePath,
            relPrefix: "",
            depth: 0,
            timeout: requestTimeout
        )
        let remoteMap = Dictionary(
            remoteEntries.filter { !$0.isCollection }.map { ($0.name, $0) },
            uniquingKeysWith: { _, latest in latest }
        )

        let allKeys = Set(localFiles.keys).union(remoteMap.keys).sorted()
        var summary = WebDavSyncSummary()
        var createdSessionBackup = false
        var ensuredCollections: Set<String> = [remoteGamePath]

        func ensureParentCollection(for relKey: String) async throws {
            let parentRel = (relKey as NSString).deletingLastPathComponent
            guard !parentRel.isEmpty && parentRel != "." else { return }
            let fullRemoteDir = "\(remoteGamePath)/\(parentRel)"
            if ensuredCollections.contains(fullRemoteDir) { return }
            try await ensureRemoteCollection(config: config, password: password, path: fullRemoteDir, timeout: requestTimeout)
            ensuredCollections.insert(fullRemoteDir)
        }

        for key in allKeys {
            guard isSafeRelativeSaveKey(key) else { continue }
            let localItem = localFiles[key]
            let remoteItem = remoteMap[key]
            let prev = state[key]

            let localHash: String? = localItem.flatMap { sha256Hex(url: $0.url) }
            let localChanged = localHash != prev?.localSha256
            let remoteChanged: Bool = {
                guard let remoteItem else { return false }
                guard let prev else { return true }
                if let prevEtag = prev.remoteEtag, let curEtag = remoteItem.etag {
                    return prevEtag != curEtag
                }
                if let prevMod = prev.remoteModified, let curMod = remoteItem.lastModified {
                    return prevMod != curMod
                }
                // Missing comparable server metadata (e.g. both nil): fall back to SHA-256 comparison.
                return true
            }()

            if let localItem, let localHash, remoteItem == nil {
                // Upload new local file
                try await ensureParentCollection(for: key)
                let meta = try await uploadFile(
                    localItem.url,
                    config: config,
                    password: password,
                    remotePath: "\(remoteGamePath)/\(key)",
                    timeout: requestTimeout
                )
                state[key] = SyncRecord(localSha256: localHash, remoteEtag: meta.etag, remoteModified: meta.lastModified)
                stateDirty = true
                summary.pushed += 1
            } else if localItem == nil, let remoteItem {
                // Download new remote file
                let dest = localDir.appendingPathComponent(key)
                try fm.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
                let data = try await downloadFile(
                    config: config,
                    password: password,
                    remotePath: "\(remoteGamePath)/\(key)",
                    timeout: requestTimeout
                )
                try data.write(to: dest, options: .atomic)
                state[key] = SyncRecord(localSha256: sha256Hex(data: data), remoteEtag: remoteItem.etag, remoteModified: remoteItem.lastModified)
                stateDirty = true
                summary.pulled += 1
            } else if let localItem, let localHash, let remoteItem {
                if !localChanged && !remoteChanged {
                    summary.skipped += 1
                } else if localChanged && !remoteChanged {
                    try await ensureParentCollection(for: key)
                    let meta = try await uploadFile(
                        localItem.url,
                        config: config,
                        password: password,
                        remotePath: "\(remoteGamePath)/\(key)",
                        timeout: requestTimeout
                    )
                    state[key] = SyncRecord(
                        localSha256: localHash,
                        remoteEtag: meta.etag ?? remoteItem.etag,
                        remoteModified: meta.lastModified ?? remoteItem.lastModified
                    )
                    stateDirty = true
                    summary.pushed += 1
                } else if !localChanged && remoteChanged {
                    let data = try await downloadFile(
                        config: config,
                        password: password,
                        remotePath: "\(remoteGamePath)/\(key)",
                        timeout: requestTimeout
                    )
                    let remoteHash = sha256Hex(data: data)
                    if remoteHash != localHash {
                        try fm.createDirectory(at: localItem.url.deletingLastPathComponent(), withIntermediateDirectories: true)
                        try data.write(to: localItem.url, options: .atomic)
                        summary.pulled += 1
                    } else {
                        summary.skipped += 1
                    }
                    state[key] = SyncRecord(localSha256: remoteHash, remoteEtag: remoteItem.etag, remoteModified: remoteItem.lastModified)
                    stateDirty = true
                } else {
                    // Conflict: compare content first; if truly different, create at most ONE safety backup before pulling remote
                    let data = try await downloadFile(
                        config: config,
                        password: password,
                        remotePath: "\(remoteGamePath)/\(key)",
                        timeout: requestTimeout
                    )
                    let remoteHash = sha256Hex(data: data)
                    if remoteHash == localHash {
                        summary.skipped += 1
                    } else {
                        if !createdSessionBackup {
                            _ = try? SaveManager.createBackup(for: slug)
                            createdSessionBackup = true
                        }
                        try fm.createDirectory(at: localItem.url.deletingLastPathComponent(), withIntermediateDirectories: true)
                        try data.write(to: localItem.url, options: .atomic)
                        summary.conflicts += 1
                        summary.pulled += 1
                    }
                    state[key] = SyncRecord(localSha256: remoteHash, remoteEtag: remoteItem.etag, remoteModified: remoteItem.lastModified)
                    stateDirty = true
                }
            }
        }

        var updated = loadConfig()
        updated.lastSyncTime = Date()
        saveConfig(updated)
        return summary
    }

    // MARK: - HTTP / WebDAV Primitives

    private static func isSafeRelativeSaveKey(_ key: String) -> Bool {
        guard !key.isEmpty, !key.hasPrefix("/"), !key.hasPrefix("."), !key.contains("\\"), !key.contains("\0") else {
            return false
        }
        let segments = key.split(separator: "/", omittingEmptySubsequences: false)
        return !segments.contains { seg in
            seg.isEmpty || seg == "." || seg == ".." || seg.hasPrefix(".")
        }
    }

    private static func makeURL(config: WebDavConfig, subpath: String) -> URL? {
        let base = config.normalizedServerURL()
        let encodedPath = OnlineCatalogStore.encodePathSegments(subpath)
        return URL(string: base + encodedPath)
    }

    private static func authorizedRequest(
        url: URL,
        method: String,
        config: WebDavConfig,
        password: String,
        timeout: TimeInterval = 25
    ) -> URLRequest {
        var req = URLRequest(url: url, timeoutInterval: timeout)
        req.httpMethod = method
        req.setValue("ElfHub/1.1 (iOS)", forHTTPHeaderField: "User-Agent")
        if !config.username.isEmpty {
            let token = Data("\(config.username):\(password)".utf8).base64EncodedString()
            req.setValue("Basic \(token)", forHTTPHeaderField: "Authorization")
        }
        return req
    }

    private static func ensureRemoteCollection(
        config: WebDavConfig,
        password: String,
        path: String,
        timeout: TimeInterval = 25
    ) async throws {
        let segments = path.split(separator: "/").map(String.init)
        var current = ""
        for seg in segments {
            current += "/" + seg
            guard let url = makeURL(config: config, subpath: current) else { throw WebDavError.invalidURL }
            let req = authorizedRequest(url: url, method: "MKCOL", config: config, password: password, timeout: timeout)
            let (_, resp) = try await URLSession.shared.data(for: req)
            let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
            // 201 Created, 405 Method Not Allowed (already exists), 301/200 OK
            if !(200...299).contains(code) && code != 405 && code != 301 {
                throw WebDavError.httpStatus(code, HTTPURLResponse.localizedString(forStatusCode: code))
            }
        }
    }

    private static func listRemoteFilesRecursive(
        config: WebDavConfig,
        password: String,
        remoteDirPath: String,
        relPrefix: String,
        depth: Int,
        timeout: TimeInterval
    ) async throws -> [RemoteEntry] {
        let direct = try await listRemoteFiles(
            config: config,
            password: password,
            remoteDirPath: remoteDirPath,
            timeout: timeout
        )
        var out: [RemoteEntry] = []
        for entry in direct {
            let childName = entry.name
            if childName.isEmpty || childName.hasPrefix(".") || childName == ".." { continue }
            let relPath = relPrefix.isEmpty ? childName : "\(relPrefix)/\(childName)"
            if entry.isCollection {
                guard depth < 4 else { continue }
                let nested = try await listRemoteFilesRecursive(
                    config: config,
                    password: password,
                    remoteDirPath: "\(remoteDirPath)/\(childName)",
                    relPrefix: relPath,
                    depth: depth + 1,
                    timeout: timeout
                )
                out.append(contentsOf: nested)
            } else {
                var item = entry
                item.name = relPath
                out.append(item)
            }
        }
        return out
    }

    private static func listRemoteFiles(
        config: WebDavConfig,
        password: String,
        remoteDirPath: String,
        timeout: TimeInterval = 25
    ) async throws -> [RemoteEntry] {
        guard let url = makeURL(config: config, subpath: remoteDirPath + "/") else { throw WebDavError.invalidURL }
        var req = authorizedRequest(url: url, method: "PROPFIND", config: config, password: password, timeout: timeout)
        req.setValue("1", forHTTPHeaderField: "Depth")
        req.setValue("application/xml; charset=utf-8", forHTTPHeaderField: "Content-Type")
        req.httpBody = Data("""
        <?xml version="1.0" encoding="utf-8"?>
        <D:propfind xmlns:D="DAV:">
          <D:prop><D:getetag/><D:getlastmodified/><D:resourcetype/></D:prop>
        </D:propfind>
        """.utf8)
        let (data, resp) = try await URLSession.shared.data(for: req)
        let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
        guard (200...299).contains(code) || code == 207 else {
            throw WebDavError.httpStatus(code, HTTPURLResponse.localizedString(forStatusCode: code))
        }
        let parser = PropfindXMLParser(basePath: remoteDirPath)
        return parser.parse(data: data)
    }

    private static func fetchRemoteMetadata(
        config: WebDavConfig,
        password: String,
        remotePath: String,
        timeout: TimeInterval
    ) async -> (etag: String?, lastModified: String?) {
        guard let url = makeURL(config: config, subpath: remotePath) else { return (nil, nil) }
        // Try HEAD first (lightweight)
        let headReq = authorizedRequest(url: url, method: "HEAD", config: config, password: password, timeout: timeout)
        if let (_, resp) = try? await URLSession.shared.data(for: headReq),
           let http = resp as? HTTPURLResponse,
           (200...299).contains(http.statusCode) {
            let etag = http.value(forHTTPHeaderField: "ETag")?.trimmingCharacters(in: .whitespacesAndNewlines)
            let mod = http.value(forHTTPHeaderField: "Last-Modified")?.trimmingCharacters(in: .whitespacesAndNewlines)
            let cleanEtag = (etag?.isEmpty == false) ? etag : nil
            let cleanMod = (mod?.isEmpty == false) ? mod : nil
            if cleanEtag != nil || cleanMod != nil {
                return (cleanEtag, cleanMod)
            }
        }
        // Fallback to Depth: 0 PROPFIND for servers that omit ETag on HEAD
        var propReq = authorizedRequest(url: url, method: "PROPFIND", config: config, password: password, timeout: timeout)
        propReq.setValue("0", forHTTPHeaderField: "Depth")
        propReq.setValue("application/xml; charset=utf-8", forHTTPHeaderField: "Content-Type")
        propReq.httpBody = Data("""
        <?xml version="1.0" encoding="utf-8"?>
        <D:propfind xmlns:D="DAV:">
          <D:prop><D:getetag/><D:getlastmodified/></D:prop>
        </D:propfind>
        """.utf8)
        if let (data, resp) = try? await URLSession.shared.data(for: propReq),
           let http = resp as? HTTPURLResponse,
           ((200...299).contains(http.statusCode) || http.statusCode == 207) {
            let parser = PropfindXMLParser(basePath: "", includeSelf: true)
            if let first = parser.parse(data: data).first {
                return (first.etag, first.lastModified)
            }
        }
        return (nil, nil)
    }

    private static func uploadFile(
        _ fileURL: URL,
        config: WebDavConfig,
        password: String,
        remotePath: String,
        timeout: TimeInterval = 25
    ) async throws -> (etag: String?, lastModified: String?) {
        guard let url = makeURL(config: config, subpath: remotePath) else { throw WebDavError.invalidURL }
        var req = authorizedRequest(url: url, method: "PUT", config: config, password: password, timeout: timeout)
        req.setValue("application/octet-stream", forHTTPHeaderField: "Content-Type")
        let body = try Data(contentsOf: fileURL)
        let (_, resp) = try await URLSession.shared.upload(for: req, from: body)
        guard let http = resp as? HTTPURLResponse, (200...299).contains(http.statusCode) else {
            let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
            throw WebDavError.httpStatus(code, HTTPURLResponse.localizedString(forStatusCode: code))
        }
        var etag = http.value(forHTTPHeaderField: "ETag")?.trimmingCharacters(in: .whitespacesAndNewlines)
        var mod = http.value(forHTTPHeaderField: "Last-Modified")?.trimmingCharacters(in: .whitespacesAndNewlines)
        if etag?.isEmpty == true { etag = nil }
        if mod?.isEmpty == true { mod = nil }
        if etag == nil || mod == nil {
            let fetched = await fetchRemoteMetadata(config: config, password: password, remotePath: remotePath, timeout: timeout)
            if etag == nil { etag = fetched.etag }
            if mod == nil { mod = fetched.lastModified }
        }
        return (etag, mod)
    }

    private static func downloadFile(
        config: WebDavConfig,
        password: String,
        remotePath: String,
        timeout: TimeInterval = 25
    ) async throws -> Data {
        guard let url = makeURL(config: config, subpath: remotePath) else { throw WebDavError.invalidURL }
        let req = authorizedRequest(url: url, method: "GET", config: config, password: password, timeout: timeout)
        let (data, resp) = try await URLSession.shared.data(for: req)
        let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
        guard (200...299).contains(code) else {
            throw WebDavError.httpStatus(code, HTTPURLResponse.localizedString(forStatusCode: code))
        }
        return data
    }

    private static func sha256Hex(url: URL) -> String? {
        guard let data = try? Data(contentsOf: url) else { return nil }
        return sha256Hex(data: data)
    }

    private static func sha256Hex(data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    private final class PropfindXMLParser: NSObject, XMLParserDelegate {
        let basePath: String
        let includeSelf: Bool
        private var entries: [RemoteEntry] = []
        private var currentElement = ""
        private var currentHref = ""
        private var currentEtag = ""
        private var currentMod = ""
        private var currentIsCollection = false
        private var inResponse = false

        init(basePath: String, includeSelf: Bool = false) {
            self.basePath = basePath
            self.includeSelf = includeSelf
        }

        func parse(data: Data) -> [RemoteEntry] {
            let parser = XMLParser(data: data)
            parser.delegate = self
            parser.parse()
            return entries
        }

        private func localName(_ qname: String) -> String {
            qname.split(separator: ":").last.map(String.init)?.lowercased() ?? qname.lowercased()
        }

        func parser(_ parser: XMLParser, didStartElement elementName: String, namespaceURI: String?, qualifiedName qName: String?, attributes attributeDict: [String: String] = [:]) {
            let name = localName(elementName)
            currentElement = name
            if name == "response" {
                inResponse = true
                currentHref = ""
                currentEtag = ""
                currentMod = ""
                currentIsCollection = false
            } else if name == "collection" && inResponse {
                currentIsCollection = true
            }
        }

        func parser(_ parser: XMLParser, foundCharacters string: String) {
            guard inResponse else { return }
            switch currentElement {
            case "href": currentHref += string
            case "getetag": currentEtag += string
            case "getlastmodified": currentMod += string
            default: break
            }
        }

        func parser(_ parser: XMLParser, didEndElement elementName: String, namespaceURI: String?, qualifiedName qName: String?) {
            if localName(elementName) == "response" {
                inResponse = false
                let rawHref = currentHref.trimmingCharacters(in: .whitespacesAndNewlines)
                let trimmedEtag = currentEtag.trimmingCharacters(in: .whitespacesAndNewlines)
                let trimmedMod = currentMod.trimmingCharacters(in: .whitespacesAndNewlines)
                let etagVal: String? = trimmedEtag.isEmpty ? nil : trimmedEtag
                let modVal: String? = trimmedMod.isEmpty ? nil : trimmedMod

                let decodedHref: String
                if let comps = URLComponents(string: rawHref), !comps.path.isEmpty {
                    decodedHref = comps.path
                } else {
                    decodedHref = rawHref.removingPercentEncoding ?? rawHref
                }
                var cleaned = decodedHref
                while cleaned.count > 1 && cleaned.hasSuffix("/") { cleaned.removeLast() }
                var trimmedBase = basePath
                while trimmedBase.count > 1 && trimmedBase.hasSuffix("/") { trimmedBase.removeLast() }
                let isSelfEntry = !trimmedBase.isEmpty && (
                    cleaned == trimmedBase ||
                    cleaned.hasSuffix("/" + trimmedBase.trimmingCharacters(in: CharacterSet(charactersIn: "/")))
                )

                if includeSelf {
                    let fileName = (cleaned as NSString).lastPathComponent
                    entries.append(RemoteEntry(
                        href: decodedHref,
                        name: fileName,
                        isCollection: currentIsCollection,
                        etag: etagVal,
                        lastModified: modVal
                    ))
                } else if !cleaned.isEmpty && !isSelfEntry {
                    let fileName = (cleaned as NSString).lastPathComponent
                    if !fileName.isEmpty {
                        entries.append(RemoteEntry(
                            href: decodedHref,
                            name: fileName,
                            isCollection: currentIsCollection,
                            etag: etagVal,
                            lastModified: modVal
                        ))
                    }
                }
            }
            currentElement = ""
        }
    }
}

struct WebDavSettingsView: View {
    @State private var config = WebDavSync.loadConfig()
    @State private var password = WebDavSync.loadPassword()
    @State private var testing = false
    @State private var statusMessage: String?
    @State private var statusIsError = false

    var body: some View {
        Form {
            Section {
                Toggle(hubText("webdav.enable"), isOn: $config.enabled)
                Toggle(hubText("webdav.auto_sync"), isOn: $config.autoSync)
                    .disabled(!config.enabled)
            }

            Section(hubText("webdav.server_section")) {
                TextField(hubText("webdav.server_url_placeholder"), text: $config.serverURL)
                    .keyboardType(.URL)
                    .textInputAutocapitalization(.never)
                    .disableAutocorrection(true)
                TextField(hubText("webdav.username"), text: $config.username)
                    .textInputAutocapitalization(.never)
                    .disableAutocorrection(true)
                SecureField(hubText("webdav.password"), text: $password)
                TextField(hubText("webdav.remote_path"), text: $config.remotePath)
                    .textInputAutocapitalization(.never)
                    .disableAutocorrection(true)
            }

            Section {
                Button {
                    save()
                    runTest()
                } label: {
                    HStack {
                        Text(hubText("webdav.test_connection"))
                        Spacer()
                        if testing { ProgressView() }
                    }
                }
                .disabled(testing || !config.isConfigured)

                if let statusMessage {
                    Text(statusMessage)
                        .font(.footnote)
                        .foregroundColor(statusIsError ? HubTheme.danger : HubTheme.success)
                }
                if let last = config.lastSyncTime {
                    HStack {
                        Text(hubText("webdav.last_sync"))
                        Spacer()
                        Text(DateFormatter.localizedString(from: last, dateStyle: .short, timeStyle: .short))
                            .foregroundColor(HubTheme.secondary)
                    }
                }
            }
        }
        .navigationTitle(hubText("webdav.title"))
        .onDisappear { save() }
    }

    private func save() {
        WebDavSync.saveConfig(config)
        WebDavSync.savePassword(password)
    }

    private func runTest() {
        testing = true
        statusMessage = nil
        let snapConfig = config
        let snapPass = password
        Task {
            do {
                try await WebDavSync.testConnection(config: snapConfig, password: snapPass)
                await MainActor.run {
                    testing = false
                    statusIsError = false
                    statusMessage = hubText("webdav.test_ok")
                }
            } catch {
                await MainActor.run {
                    testing = false
                    statusIsError = true
                    statusMessage = error.localizedDescription
                }
            }
        }
    }
}
