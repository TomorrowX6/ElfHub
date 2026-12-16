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

enum WebDavSync {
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

    static func syncGame(gameID: String, config: WebDavConfig = loadConfig(), password: String = loadPassword()) async throws -> WebDavSyncSummary {
        guard config.isActive else { throw WebDavError.notConfigured }
        let slug = HubPaths.sanitizeSlug(gameID)
        let remoteBase = config.normalizedRemotePath()
        let remoteGamePath = "\(remoteBase)/\(slug)"
        try await ensureRemoteCollection(config: config, password: password, path: remoteGamePath)

        let localDir = SaveManager.saveDir(for: slug)
        let stateFile = localDir.appendingPathComponent(".webdav_sync_state.json")
        var state: [String: SyncRecord] = (try? Data(contentsOf: stateFile)).flatMap {
            try? JSONDecoder().decode([String: SyncRecord].self, from: $0)
        } ?? [:]

        let localFiles = Dictionary(uniqueKeysWithValues: SaveManager.listSaveFiles(for: slug).map { ($0.relativePath, $0) })
        let remoteEntries = try await listRemoteFiles(config: config, password: password, remoteDirPath: remoteGamePath)
        let remoteMap = Dictionary(uniqueKeysWithValues: remoteEntries.filter { !$0.isCollection }.map { ($0.name, $0) })

        let allKeys = Set(localFiles.keys).union(remoteMap.keys).sorted()
        var summary = WebDavSyncSummary()

        for key in allKeys {
            guard !key.contains("/"), !key.hasPrefix(".") else { continue }
            let localItem = localFiles[key]
            let remoteItem = remoteMap[key]
            let prev = state[key]

            let localHash: String? = localItem.flatMap { sha256Hex(url: $0.url) }
            let localChanged = localHash != prev?.localSha256
            let remoteChanged: Bool = {
                guard let remoteItem else { return false }
                if let prevEtag = prev?.remoteEtag, let curEtag = remoteItem.etag {
                    return prevEtag != curEtag
                }
                if let prevMod = prev?.remoteModified, let curMod = remoteItem.lastModified {
                    return prevMod != curMod
                }
                return prev == nil
            }()

            if let localItem, let localHash, remoteItem == nil {
                // Upload new local file
                let etag = try await uploadFile(localItem.url, config: config, password: password, remotePath: "\(remoteGamePath)/\(key)")
                state[key] = SyncRecord(localSha256: localHash, remoteEtag: etag, remoteModified: nil)
                summary.pushed += 1
            } else if localItem == nil, let remoteItem {
                // Download new remote file
                let dest = localDir.appendingPathComponent(key)
                let data = try await downloadFile(config: config, password: password, remotePath: "\(remoteGamePath)/\(key)")
                try data.write(to: dest, options: .atomic)
                state[key] = SyncRecord(localSha256: sha256Hex(data: data), remoteEtag: remoteItem.etag, remoteModified: remoteItem.lastModified)
                summary.pulled += 1
            } else if let localItem, let localHash, let remoteItem {
                if !localChanged && !remoteChanged {
                    summary.skipped += 1
                } else if localChanged && !remoteChanged {
                    let etag = try await uploadFile(localItem.url, config: config, password: password, remotePath: "\(remoteGamePath)/\(key)")
                    state[key] = SyncRecord(localSha256: localHash, remoteEtag: etag ?? remoteItem.etag, remoteModified: remoteItem.lastModified)
                    summary.pushed += 1
                } else if !localChanged && remoteChanged {
                    let data = try await downloadFile(config: config, password: password, remotePath: "\(remoteGamePath)/\(key)")
                    let remoteHash = sha256Hex(data: data)
                    if remoteHash != localHash {
                        try data.write(to: localItem.url, options: .atomic)
                        summary.pulled += 1
                    } else {
                        summary.skipped += 1
                    }
                    state[key] = SyncRecord(localSha256: remoteHash, remoteEtag: remoteItem.etag, remoteModified: remoteItem.lastModified)
                } else {
                    // Conflict: compare content first; if truly different, preserve local backup before pulling remote
                    let data = try await downloadFile(config: config, password: password, remotePath: "\(remoteGamePath)/\(key)")
                    let remoteHash = sha256Hex(data: data)
                    if remoteHash == localHash {
                        summary.skipped += 1
                    } else {
                        _ = try? SaveManager.createBackup(for: slug)
                        try data.write(to: localItem.url, options: .atomic)
                        summary.conflicts += 1
                        summary.pulled += 1
                    }
                    state[key] = SyncRecord(localSha256: remoteHash, remoteEtag: remoteItem.etag, remoteModified: remoteItem.lastModified)
                }
            }
        }

        if let encoded = try? JSONEncoder().encode(state) {
            try? encoded.write(to: stateFile, options: .atomic)
        }
        var updated = config
        updated.lastSyncTime = Date()
        saveConfig(updated)
        return summary
    }

    // MARK: - HTTP / WebDAV Primitives

    private static func makeURL(config: WebDavConfig, subpath: String) -> URL? {
        let base = config.normalizedServerURL()
        let encodedPath = subpath
            .split(separator: "/", omittingEmptySubsequences: false)
            .map { $0.addingPercentEncoding(withAllowedCharacters: .urlPathAllowed) ?? String($0) }
            .joined(separator: "/")
        return URL(string: base + encodedPath)
    }

    private static func authorizedRequest(url: URL, method: String, config: WebDavConfig, password: String) -> URLRequest {
        var req = URLRequest(url: url, timeoutInterval: 25)
        req.httpMethod = method
        req.setValue("ElfHub/1.1 (iOS)", forHTTPHeaderField: "User-Agent")
        if !config.username.isEmpty {
            let token = Data("\(config.username):\(password)".utf8).base64EncodedString()
            req.setValue("Basic \(token)", forHTTPHeaderField: "Authorization")
        }
        return req
    }

    private static func ensureRemoteCollection(config: WebDavConfig, password: String, path: String) async throws {
        let segments = path.split(separator: "/").map(String.init)
        var current = ""
        for seg in segments {
            current += "/" + seg
            guard let url = makeURL(config: config, subpath: current) else { throw WebDavError.invalidURL }
            let req = authorizedRequest(url: url, method: "MKCOL", config: config, password: password)
            let (_, resp) = try await URLSession.shared.data(for: req)
            let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
            // 201 Created, 405 Method Not Allowed (already exists), 301/200 OK
            if !(200...299).contains(code) && code != 405 && code != 301 {
                throw WebDavError.httpStatus(code, HTTPURLResponse.localizedString(forStatusCode: code))
            }
        }
    }

    private static func listRemoteFiles(config: WebDavConfig, password: String, remoteDirPath: String) async throws -> [RemoteEntry] {
        guard let url = makeURL(config: config, subpath: remoteDirPath + "/") else { throw WebDavError.invalidURL }
        var req = authorizedRequest(url: url, method: "PROPFIND", config: config, password: password)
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

    private static func uploadFile(_ fileURL: URL, config: WebDavConfig, password: String, remotePath: String) async throws -> String? {
        guard let url = makeURL(config: config, subpath: remotePath) else { throw WebDavError.invalidURL }
        var req = authorizedRequest(url: url, method: "PUT", config: config, password: password)
        req.setValue("application/octet-stream", forHTTPHeaderField: "Content-Type")
        let body = try Data(contentsOf: fileURL)
        let (_, resp) = try await URLSession.shared.upload(for: req, from: body)
        guard let http = resp as? HTTPURLResponse, (200...299).contains(http.statusCode) else {
            let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
            throw WebDavError.httpStatus(code, HTTPURLResponse.localizedString(forStatusCode: code))
        }
        return http.value(forHTTPHeaderField: "ETag")
    }

    private static func downloadFile(config: WebDavConfig, password: String, remotePath: String) async throws -> Data {
        guard let url = makeURL(config: config, subpath: remotePath) else { throw WebDavError.invalidURL }
        let req = authorizedRequest(url: url, method: "GET", config: config, password: password)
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
        private var entries: [RemoteEntry] = []
        private var currentElement = ""
        private var currentHref = ""
        private var currentEtag: String?
        private var currentMod: String?
        private var currentIsCollection = false
        private var inResponse = false

        init(basePath: String) {
            self.basePath = basePath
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
                currentEtag = nil
                currentMod = nil
                currentIsCollection = false
            } else if name == "collection" && inResponse {
                currentIsCollection = true
            }
        }

        func parser(_ parser: XMLParser, foundCharacters string: String) {
            guard inResponse else { return }
            let trimmed = string.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !trimmed.isEmpty else { return }
            switch currentElement {
            case "href": currentHref += trimmed
            case "getetag": currentEtag = (currentEtag ?? "") + trimmed
            case "getlastmodified": currentMod = (currentMod ?? "") + trimmed
            default: break
            }
        }

        func parser(_ parser: XMLParser, didEndElement elementName: String, namespaceURI: String?, qualifiedName qName: String?) {
            if localName(elementName) == "response" {
                inResponse = false
                let decodedHref = currentHref.removingPercentEncoding ?? currentHref
                var cleaned = decodedHref
                while cleaned.hasSuffix("/") { cleaned.removeLast() }
                let trimmedBase = basePath.hasSuffix("/") ? String(basePath.dropLast()) : basePath
                if !cleaned.isEmpty && !cleaned.hasSuffix(trimmedBase) {
                    let fileName = (cleaned as NSString).lastPathComponent
                    if !fileName.isEmpty {
                        entries.append(RemoteEntry(
                            href: decodedHref,
                            name: fileName,
                            isCollection: currentIsCollection,
                            etag: currentEtag,
                            lastModified: currentMod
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
