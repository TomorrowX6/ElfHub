import CryptoKit
import Foundation
import SwiftUI
import UIKit

struct GitHubReleaseInfo: Identifiable, Equatable, Sendable {
    var id: String { tag }
    let tag: String
    let title: String
    let notes: String
    let htmlURL: URL
    let ipaURL: URL?
    let ipaURLs: [URL]
    let ipaName: String
    let ipaSize: Int64
    let sha256: String?
}

enum UpdateCheckResult: Equatable, Sendable {
    case idle
    case checking
    case upToDate(currentVersion: String)
    case updateAvailable(GitHubReleaseInfo)
    case failed(String)
}

enum UpdateChecker {
    static let storageKey = "hub.checkForUpdates"
    static let bundleIdentifier = "io.github.elfhub"
    static let repoWebURL = URL(string: "https://github.com/TomorrowX6/ElfHub")!
    static let latestReleaseAPI = URL(string: "https://api.github.com/repos/TomorrowX6/ElfHub/releases/latest")!
    static let storeAltSourceURL = URL(string: "https://elf.000.moe/store/files/altstore/source.json")!
    static let sideStoreURL = URL(string: "sidestore://source?url=https%3A%2F%2Felf.000.moe%2Fstore%2Ffiles%2Faltstore%2Fsource.json")!
    static let altStoreURL = URL(string: "altstore://source?url=https%3A%2F%2Felf.000.moe%2Fstore%2Ffiles%2Faltstore%2Fsource.json")!

    static var currentMarketingVersion: String {
        (Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String) ?? "1.1.27"
    }

    static var currentBuildNumber: Int {
        Int((Bundle.main.infoDictionary?["CFBundleVersion"] as? String) ?? "1") ?? 1
    }

    static var currentGitCommit: String {
        let raw = (Bundle.main.infoDictionary?["ElfHubGitCommit"] as? String) ?? ""
        return raw.isEmpty ? "dev" : String(raw.prefix(8))
    }

    struct Semver: Comparable, Sendable {
        let major: Int
        let minor: Int
        let patch: Int

        static func parse(_ raw: String) -> Semver? {
            var s = raw.trimmingCharacters(in: .whitespacesAndNewlines)
            if s.hasPrefix("v") || s.hasPrefix("V") { s.removeFirst() }
            if let plus = s.firstIndex(of: "+") { s = String(s[..<plus]) }
            if let dash = s.firstIndex(of: "-") { s = String(s[..<dash]) }
            let parts = s.split(separator: ".").compactMap { Int($0) }
            guard parts.count >= 2 else { return nil }
            return Semver(major: parts[0], minor: parts[1], patch: parts.count > 2 ? parts[2] : 0)
        }

        static func < (lhs: Semver, rhs: Semver) -> Bool {
            if lhs.major != rhs.major { return lhs.major < rhs.major }
            if lhs.minor != rhs.minor { return lhs.minor < rhs.minor }
            return lhs.patch < rhs.patch
        }
    }

    private struct GitHubAsset: Decodable {
        let name: String
        let size: Int64?
        let digest: String?
        let browser_download_url: String
    }

    private struct GitHubReleasePayload: Decodable {
        let tag_name: String
        let name: String?
        let body: String?
        let html_url: String?
        let assets: [GitHubAsset]?
    }

    private struct AltSourceVersion: Decodable {
        let version: String?
        let buildVersion: String?
        let localizedDescription: String?
        let downloadURL: String?
        let size: Int64?
        let sha256: String?
    }

    private struct AltSourceApp: Decodable {
        let bundleIdentifier: String?
        let version: String?
        let buildVersion: String?
        let downloadURL: String?
        let size: Int64?
        let versionDescription: String?
        let versions: [AltSourceVersion]?
    }

    private struct AltSourceRoot: Decodable {
        let apps: [AltSourceApp]?
    }

    static func releaseURL(tag: String) -> URL {
        URL(string: "\(repoWebURL.absoluteString)/releases/tag/\(tag)") ?? repoWebURL
    }

    static func isHex(_ value: String, length: ClosedRange<Int>) -> Bool {
        let bytes = value.utf8
        return length.contains(bytes.count) && bytes.allSatisfy {
            (48...57).contains($0) || (65...70).contains($0) || (97...102).contains($0)
        }
    }

    static func normalizeSha256(_ raw: String?) -> String? {
        guard var value = raw?.trimmingCharacters(in: .whitespacesAndNewlines), !value.isEmpty else {
            return nil
        }
        if value.lowercased().hasPrefix("sha256:") {
            value = String(value.dropFirst(7)).trimmingCharacters(in: .whitespacesAndNewlines)
        }
        return isHex(value, length: 64...64) ? value.lowercased() : nil
    }

    static func parseSHA256Sums(_ text: String, assetName: String) -> String? {
        let targetBase = (assetName as NSString).lastPathComponent
        guard !targetBase.isEmpty else { return nil }
        for rawLine in text.split(whereSeparator: \.isNewline) {
            let line = rawLine.trimmingCharacters(in: .whitespaces)
            guard !line.isEmpty, !line.hasPrefix("#") else { continue }
            let parts = line.split(maxSplits: 1, omittingEmptySubsequences: true, whereSeparator: { $0 == " " || $0 == "\t" })
            guard parts.count == 2 else { continue }
            let digestStr = String(parts[0])
            guard let digest = normalizeSha256(digestStr) else { continue }
            var candidate = parts[1].trimmingCharacters(in: .whitespaces)
            if candidate.hasPrefix("*") {
                candidate.removeFirst()
            }
            let candBase = ((candidate.replacingOccurrences(of: "\\", with: "/")) as NSString).lastPathComponent
            if candidate.caseInsensitiveCompare(assetName) == .orderedSame ||
                candBase.caseInsensitiveCompare(targetBase) == .orderedSame {
                return digest
            }
        }
        return nil
    }

    private static func extractTagFromIPAName(_ filename: String) -> String? {
        let lower = filename.lowercased()
        guard lower.hasSuffix(".ipa"), filename.hasPrefix("ElfHub-") else { return nil }
        let rest = String(filename.dropFirst("ElfHub-".count))
        if let iosRange = rest.range(of: "-ios", options: .caseInsensitive) {
            let candidate = String(rest[..<iosRange.lowerBound])
            if !candidate.isEmpty { return candidate }
        }
        if let dash = rest.firstIndex(of: "-") {
            let candidate = String(rest[..<dash])
            if !candidate.isEmpty { return candidate }
        }
        return nil
    }

    private static func versionsMatch(_ a: String, _ b: String) -> Bool {
        if a.caseInsensitiveCompare(b) == .orderedSame { return true }
        if let sa = Semver.parse(a), let sb = Semver.parse(b) {
            return sa == sb
        }
        return false
    }

    private static func isNewerVersion(remote: String, current: String, remoteBuild: Int? = nil, currentBuild: Int = 1) -> Bool {
        if let r = Semver.parse(remote), let c = Semver.parse(current) {
            if r != c { return r > c }
        }
        if let rb = remoteBuild, currentBuild > 1, rb > currentBuild {
            return true
        }
        return false
    }

    static func parseGitHubRelease(_ data: Data) -> (release: GitHubReleaseInfo, checksumsURL: URL?)? {
        guard let rel = try? JSONDecoder().decode(GitHubReleasePayload.self, from: data) else {
            return nil
        }
        let tag = rel.tag_name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !tag.isEmpty else { return nil }
        let title = (rel.name?.trimmingCharacters(in: .whitespacesAndNewlines)).flatMap { $0.isEmpty ? nil : $0 } ?? "ElfHub \(tag)"
        let notes = rel.body?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        let htmlURL: URL = {
            if let raw = rel.html_url, raw.hasPrefix("https://"), let url = URL(string: raw) {
                return url
            }
            return releaseURL(tag: tag)
        }()

        var ipaURLs: [URL] = []
        var ipaName = "ElfHub-\(tag)-ios-unsigned.ipa"
        var ipaSize: Int64 = 0
        var ipaSha: String? = nil
        var checksumsURL: URL? = nil

        if let assets = rel.assets {
            for asset in assets {
                let lower = asset.name.lowercased()
                if lower == "sha256sums.txt" || lower == "sha256sums",
                   asset.browser_download_url.hasPrefix("https://"),
                   let url = URL(string: asset.browser_download_url) {
                    checksumsURL = url
                    continue
                }
                if ipaURLs.isEmpty,
                   lower.hasSuffix(".ipa"),
                   asset.browser_download_url.hasPrefix("https://"),
                   let url = URL(string: asset.browser_download_url) {
                    ipaURLs.append(url)
                    ipaName = asset.name
                    ipaSize = max(0, asset.size ?? 0)
                    ipaSha = normalizeSha256(asset.digest)
                }
            }
        }

        let info = GitHubReleaseInfo(
            tag: tag,
            title: title,
            notes: notes,
            htmlURL: htmlURL,
            ipaURL: ipaURLs.first,
            ipaURLs: ipaURLs,
            ipaName: ipaName,
            ipaSize: ipaSize,
            sha256: ipaSha
        )
        return (info, checksumsURL)
    }

    static func parseAltStoreSource(
        _ data: Data,
        currentVersion: String = currentMarketingVersion,
        currentBuild: Int = currentBuildNumber
    ) -> (release: GitHubReleaseInfo?, parsedSource: Bool) {
        guard let root = try? JSONDecoder().decode(AltSourceRoot.self, from: data),
              let app = root.apps?.first(where: { $0.bundleIdentifier == bundleIdentifier }) ?? root.apps?.first else {
            return (nil, false)
        }
        let latest = app.versions?.first
        guard let rawURL = latest?.downloadURL ?? app.downloadURL,
              rawURL.hasPrefix("https://"),
              let mirrorURL = URL(string: rawURL) else {
            return (nil, true)
        }
        let filename = mirrorURL.lastPathComponent
        guard filename.lowercased().hasSuffix(".ipa") else {
            return (nil, true)
        }
        let rawVersion = (latest?.version ?? app.version ?? extractTagFromIPAName(filename) ?? "")
            .trimmingCharacters(in: .whitespacesAndNewlines)
        guard !rawVersion.isEmpty else { return (nil, true) }
        let tag = rawVersion.hasPrefix("v") || rawVersion.hasPrefix("V") ? rawVersion : "v\(rawVersion)"
        let remoteBuild = (latest?.buildVersion ?? app.buildVersion).flatMap(Int.init)

        guard isNewerVersion(remote: rawVersion, current: currentVersion, remoteBuild: remoteBuild, currentBuild: currentBuild) else {
            return (nil, true)
        }

        let sha = normalizeSha256(latest?.sha256)
        let size = max(0, latest?.size ?? app.size ?? 0)
        let notes = (latest?.localizedDescription ?? app.versionDescription ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        var urls = [mirrorURL]
        if let ghURL = URL(string: "\(repoWebURL.absoluteString)/releases/download/\(tag)/\(filename)"),
           ghURL != mirrorURL {
            urls.append(ghURL)
        }
        let info = GitHubReleaseInfo(
            tag: tag,
            title: "ElfHub \(tag)",
            notes: notes,
            htmlURL: releaseURL(tag: tag),
            ipaURL: urls.first,
            ipaURLs: urls,
            ipaName: filename,
            ipaSize: size,
            sha256: sha
        )
        return (info, true)
    }

    static func mergeAltStoreMirror(_ release: GitHubReleaseInfo, sourceData: Data?) -> GitHubReleaseInfo {
        guard let data = sourceData,
              let root = try? JSONDecoder().decode(AltSourceRoot.self, from: data),
              let app = root.apps?.first(where: { $0.bundleIdentifier == bundleIdentifier }) ?? root.apps?.first else {
            return release
        }
        let latest = app.versions?.first
        guard let rawURL = latest?.downloadURL ?? app.downloadURL,
              rawURL.hasPrefix("https://"),
              let mirrorURL = URL(string: rawURL) else {
            return release
        }
        let filename = mirrorURL.lastPathComponent
        let mirrorVersion = latest?.version ?? app.version ?? extractTagFromIPAName(filename) ?? ""
        guard !mirrorVersion.isEmpty, versionsMatch(mirrorVersion, release.tag) else {
            return release
        }

        let mirrorSha = normalizeSha256(latest?.sha256)
        if let existingSha = release.sha256, let mirrorSha,
           existingSha.caseInsensitiveCompare(mirrorSha) != .orderedSame {
            return release
        }

        var merged = [mirrorURL]
        for existing in release.ipaURLs where existing != mirrorURL {
            merged.append(existing)
        }
        let mirrorSize = max(0, latest?.size ?? app.size ?? 0)
        return GitHubReleaseInfo(
            tag: release.tag,
            title: release.title,
            notes: release.notes,
            htmlURL: release.htmlURL,
            ipaURL: merged.first,
            ipaURLs: merged,
            ipaName: release.ipaURLs.isEmpty ? filename : release.ipaName,
            ipaSize: release.ipaSize > 0 ? release.ipaSize : mirrorSize,
            sha256: release.sha256 ?? mirrorSha
        )
    }

    private static func fetch(_ url: URL, timeout: TimeInterval = 8) async -> (Data?, Int) {
        var req = URLRequest(url: url, timeoutInterval: timeout)
        req.setValue("ElfHub/\(currentMarketingVersion) (iOS)", forHTTPHeaderField: "User-Agent")
        req.setValue("application/vnd.github+json, application/json, text/plain", forHTTPHeaderField: "Accept")
        do {
            let (data, resp) = try await URLSession.shared.data(for: req)
            let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
            return code == 200 ? (data, code) : (nil, code)
        } catch {
            return (nil, 0)
        }
    }

    static func checkForUpdates() async -> UpdateCheckResult {
        let cur = currentMarketingVersion
        let (ghData, ghCode) = await fetch(latestReleaseAPI, timeout: 10)
        if let ghData, let parsed = parseGitHubRelease(ghData) {
            var info = parsed.release
            guard isNewerVersion(remote: info.tag, current: cur) else {
                return .upToDate(currentVersion: cur)
            }
            if info.sha256 == nil, let sumsURL = parsed.checksumsURL {
                let (sumsData, _) = await fetch(sumsURL, timeout: 5)
                if let sumsData,
                   let sumsText = String(data: sumsData, encoding: .utf8),
                   let foundSha = parseSHA256Sums(sumsText, assetName: info.ipaName) {
                    info = GitHubReleaseInfo(
                        tag: info.tag,
                        title: info.title,
                        notes: info.notes,
                        htmlURL: info.htmlURL,
                        ipaURL: info.ipaURL,
                        ipaURLs: info.ipaURLs,
                        ipaName: info.ipaName,
                        ipaSize: info.ipaSize,
                        sha256: foundSha
                    )
                }
            }
            let (mirrorData, _) = await fetch(storeAltSourceURL, timeout: 3.5)
            info = mergeAltStoreMirror(info, sourceData: mirrorData)
            return .updateAvailable(info)
        }

        // Fallback to self-hosted AltStore/SideStore source mirror on elf.000.moe
        let (mirrorData, mirrorCode) = await fetch(storeAltSourceURL, timeout: 8)
        if let mirrorData {
            let mirror = parseAltStoreSource(mirrorData, currentVersion: cur, currentBuild: currentBuildNumber)
            if let rel = mirror.release {
                return .updateAvailable(rel)
            }
            if mirror.parsedSource {
                return .upToDate(currentVersion: cur)
            }
        }

        if ghCode > 0 {
            return .failed("HTTP \(ghCode)")
        }
        if mirrorCode > 0 {
            return .failed("Mirror HTTP \(mirrorCode)")
        }
        return .failed(hubText("update.error_network"))
    }
}

struct UpdateReleaseSheet: View {
    let release: GitHubReleaseInfo
    @Environment(\.dismiss) private var dismiss
    @Environment(\.openURL) private var openURL
    @StateObject private var downloader = HubUpdateIPADownloader()
    @State private var shareURL: URL?

    private var formattedSize: String? {
        guard release.ipaSize > 0 else { return nil }
        return ByteCountFormatter.string(fromByteCount: release.ipaSize, countStyle: .file)
    }

    private var cleanNotes: String {
        let trimmed = release.notes
            .replacingOccurrences(of: "\r\n", with: "\n")
            .trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.count > 2400 {
            return String(trimmed.prefix(2400)) + "\n…"
        }
        return trimmed
    }

    var body: some View {
        NavigationView {
            List {
                Section(hubText("update.section_version")) {
                    HStack {
                        Text(hubText("about.version"))
                        Spacer()
                        Text(UpdateChecker.currentMarketingVersion)
                            .foregroundColor(HubTheme.secondary)
                    }
                    HStack {
                        Text(hubText("update.latest_version"))
                        Spacer()
                        Text(release.tag)
                            .font(.body.weight(.semibold))
                            .foregroundColor(HubTheme.primary)
                    }
                    if let size = formattedSize {
                        HStack {
                            Text(hubText("update.package_size"))
                            Spacer()
                            Text(size).foregroundColor(HubTheme.secondary)
                        }
                    }
                    if let sha = release.sha256 {
                        HStack {
                            Text("SHA-256")
                            Spacer()
                            Text(String(sha.prefix(16)) + "…")
                                .font(.caption.monospaced())
                                .foregroundColor(HubTheme.secondary)
                        }
                    }
                }

                Section(hubText("update.section_notes")) {
                    ReleaseNotesView(
                        notes: cleanNotes,
                        sectionTitle: hubText("update.section_notes"),
                        fallback: hubText("update.notes_fallback")
                    )
                    .font(.footnote)
                    .foregroundColor(HubTheme.secondary)
                    .textSelection(.enabled)
                    .padding(.vertical, 4)
                }

                Section {
                    Button {
                        openURL(UpdateChecker.sideStoreURL)
                    } label: {
                        Label(hubText("update.open_sidestore"), systemImage: "arrow.down.app")
                    }
                    .disabled(downloader.isDownloading)

                    Button {
                        openURL(UpdateChecker.altStoreURL)
                    } label: {
                        Label(hubText("update.open_altstore"), systemImage: "arrow.down.circle")
                    }
                    .disabled(downloader.isDownloading)

                    if !release.ipaURLs.isEmpty {
                        if downloader.isDownloading {
                            VStack(alignment: .leading, spacing: 8) {
                                HStack {
                                    Text(hubText("update.downloading_ipa"))
                                        .font(.subheadline.weight(.medium))
                                    Spacer()
                                    Button(hubText("common.cancel"), role: .cancel) {
                                        downloader.cancel()
                                    }
                                    .font(.subheadline)
                                }
                                if let fraction = downloader.fraction {
                                    ProgressView(value: fraction)
                                } else {
                                    ProgressView()
                                }
                                if !downloader.detailText.isEmpty {
                                    Text(downloader.detailText)
                                        .font(.caption)
                                        .foregroundColor(HubTheme.secondary)
                                }
                            }
                            .padding(.vertical, 4)
                        } else {
                            Button {
                                downloader.download(release: release) { url in
                                    shareURL = url
                                }
                            } label: {
                                Label(hubText("update.download_share_ipa"), systemImage: "square.and.arrow.down")
                            }
                        }
                    }

                    Link(destination: release.htmlURL) {
                        Label(hubText("update.open_release"), systemImage: "safari")
                    }
                } header: {
                    Text(hubText("update.section_methods"))
                } footer: {
                    if let failure = downloader.failureMessage {
                        Text(failure).foregroundColor(HubTheme.danger)
                    } else {
                        Text(hubText("update.methods_footer"))
                    }
                }
            }
            .listStyle(.insetGrouped)
            .navigationTitle(hubText("update.available_title"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button(hubText("common.close")) {
                        downloader.cancel()
                        dismiss()
                    }
                }
            }
            .sheet(isPresented: Binding(get: { shareURL != nil }, set: { if !$0 { shareURL = nil } })) {
                if let url = shareURL {
                    HubUpdateFileShareSheet(url: url)
                }
            }
        }
        .navigationViewStyle(.stack)
        .onDisappear { downloader.cancel() }
    }
}

@MainActor
private final class HubUpdateIPADownloader: NSObject, ObservableObject, URLSessionDownloadDelegate {
    @Published var isDownloading = false
    @Published var fraction: Double?
    @Published var detailText = ""
    @Published var failureMessage: String?

    private final class TransferState: @unchecked Sendable {
        let lock = NSLock()
        var session: URLSession?
        var activeTask: URLSessionDownloadTask?
        var remainingURLs: [URL] = []
        var activeRelease: GitHubReleaseInfo?
        var completion: (@MainActor @Sendable (URL) -> Void)?
        var cancelled = false
    }

    private let state = TransferState()

    func download(release: GitHubReleaseInfo, onComplete: @escaping @MainActor @Sendable (URL) -> Void) {
        state.lock.lock()
        let busy = state.activeTask != nil || state.session != nil
        state.lock.unlock()
        guard !busy, !isDownloading else { return }

        if let cached = Self.cachedValidIPA(for: release) {
            onComplete(cached)
            return
        }

        state.lock.lock()
        state.cancelled = false
        state.activeRelease = release
        state.remainingURLs = release.ipaURLs
        state.completion = onComplete
        state.lock.unlock()

        failureMessage = nil
        fraction = release.ipaSize > 0 ? 0 : nil
        detailText = ""
        isDownloading = true
        startNextURL()
    }

    func cancel() {
        state.lock.lock()
        state.cancelled = true
        let task = state.activeTask
        let oldSession = state.session
        state.activeTask = nil
        state.session = nil
        state.remainingURLs.removeAll()
        state.completion = nil
        state.lock.unlock()

        task?.cancel()
        oldSession?.invalidateAndCancel()
        isDownloading = false
    }

    nonisolated private static func updatesDir() -> URL {
        let caches = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0]
        return caches.appendingPathComponent("app_updates", isDirectory: true)
    }

    nonisolated private static func destinationURL(for release: GitHubReleaseInfo) -> URL {
        let safe = release.ipaName.components(separatedBy: CharacterSet(charactersIn: "/\\")).last ?? "ElfHub-\(release.tag).ipa"
        let clean = safe.lowercased().hasSuffix(".ipa") ? safe : "ElfHub-\(release.tag).ipa"
        return updatesDir().appendingPathComponent(clean)
    }

    nonisolated private static func cachedValidIPA(for release: GitHubReleaseInfo) -> URL? {
        let dst = destinationURL(for: release)
        return verifyIPA(at: dst, expectedSize: release.ipaSize, expectedSha256: release.sha256) ? dst : nil
    }

    nonisolated private static func verifyIPA(at url: URL, expectedSize: Int64, expectedSha256: String?) -> Bool {
        guard let attrs = try? FileManager.default.attributesOfItem(atPath: url.path),
              let size = attrs[.size] as? Int64,
              size >= 4 else { return false }
        if expectedSize > 0 && size != expectedSize { return false }
        guard let fh = try? FileHandle(forReadingFrom: url) else { return false }
        defer { try? fh.close() }
        guard let magic = try? fh.read(upToCount: 4),
              magic.count == 4,
              magic[0] == 0x50, magic[1] == 0x4B, magic[2] == 0x03, magic[3] == 0x04 else {
            return false
        }
        if let expected = expectedSha256, !expected.isEmpty {
            try? fh.seek(toOffset: 0)
            var hasher = SHA256()
            while true {
                guard let chunk = try? fh.read(upToCount: 64 * 1024), !chunk.isEmpty else { break }
                hasher.update(data: chunk)
            }
            let actual = hasher.finalize().map { String(format: "%02x", $0) }.joined()
            if actual.caseInsensitiveCompare(expected) != .orderedSame {
                return false
            }
        }
        return true
    }

    nonisolated private func startNextURL() {
        state.lock.lock()
        if state.cancelled {
            state.lock.unlock()
            return
        }
        let oldSession = state.session
        state.session = nil
        state.activeTask = nil
        guard !state.remainingURLs.isEmpty else {
            state.lock.unlock()
            oldSession?.invalidateAndCancel()
            Task { @MainActor [weak self] in
                self?.isDownloading = false
                self?.failureMessage = hubText("update.ipa_download_failed")
            }
            return
        }
        let next = state.remainingURLs.removeFirst()
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 20
        config.timeoutIntervalForResource = 600
        let newSession = URLSession(configuration: config, delegate: self, delegateQueue: nil)
        var request = URLRequest(url: next)
        request.setValue("ElfHub/\(UpdateChecker.currentMarketingVersion) (iOS)", forHTTPHeaderField: "User-Agent")
        let task = newSession.downloadTask(with: request)
        state.session = newSession
        state.activeTask = task
        state.lock.unlock()

        oldSession?.invalidateAndCancel()
        task.resume()
    }

    nonisolated func urlSession(
        _ session: URLSession,
        downloadTask: URLSessionDownloadTask,
        didWriteData bytesWritten: Int64,
        totalBytesWritten: Int64,
        totalBytesExpectedToWrite: Int64
    ) {
        state.lock.lock()
        let valid = !state.cancelled && session === state.session && downloadTask === state.activeTask
        let expectedSize = state.activeRelease?.ipaSize ?? 0
        state.lock.unlock()
        guard valid else { return }

        let expected = totalBytesExpectedToWrite > 0 ? totalBytesExpectedToWrite : expectedSize
        let doneStr = ByteCountFormatter.string(fromByteCount: totalBytesWritten, countStyle: .file)
        let text: String
        let frac: Double?
        if expected > 0 {
            let totalStr = ByteCountFormatter.string(fromByteCount: expected, countStyle: .file)
            frac = min(1.0, max(0.0, Double(totalBytesWritten) / Double(expected)))
            text = "\(doneStr) / \(totalStr)"
        } else {
            frac = nil
            text = doneStr
        }
        Task { @MainActor [weak self] in
            self?.fraction = frac
            self?.detailText = text
        }
    }

    nonisolated func urlSession(
        _ session: URLSession,
        downloadTask: URLSessionDownloadTask,
        didFinishDownloadingTo location: URL
    ) {
        state.lock.lock()
        let valid = !state.cancelled && session === state.session && downloadTask === state.activeTask
        let release = state.activeRelease
        state.lock.unlock()
        guard valid, let release else { return }

        if let http = downloadTask.response as? HTTPURLResponse,
           http.statusCode != 200 || http.url?.scheme?.lowercased() != "https" {
            startNextURL()
            return
        }

        let dir = Self.updatesDir()
        let dst = Self.destinationURL(for: release)
        do {
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            if let existing = try? FileManager.default.contentsOfDirectory(at: dir, includingPropertiesForKeys: nil) {
                for item in existing where item.lastPathComponent != dst.lastPathComponent {
                    try? FileManager.default.removeItem(at: item)
                }
            }
            if FileManager.default.fileExists(atPath: dst.path) {
                try FileManager.default.removeItem(at: dst)
            }
            try FileManager.default.moveItem(at: location, to: dst)
            guard Self.verifyIPA(at: dst, expectedSize: release.ipaSize, expectedSha256: release.sha256) else {
                try? FileManager.default.removeItem(at: dst)
                startNextURL()
                return
            }
            state.lock.lock()
            let doneCallback = state.completion
            let finishedSession = state.session
            state.session = nil
            state.activeTask = nil
            state.completion = nil
            state.lock.unlock()

            finishedSession?.finishTasksAndInvalidate()
            Task { @MainActor [weak self] in
                self?.isDownloading = false
                doneCallback?(dst)
            }
        } catch {
            try? FileManager.default.removeItem(at: dst)
            startNextURL()
        }
    }

    nonisolated func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        state.lock.lock()
        let valid = !state.cancelled && session === state.session && task === state.activeTask
        state.lock.unlock()
        guard valid, error != nil else { return }
        startNextURL()
    }
}

private struct HubUpdateFileShareSheet: UIViewControllerRepresentable {
    let url: URL

    func makeUIViewController(context: Context) -> UIActivityViewController {
        UIActivityViewController(activityItems: [url], applicationActivities: nil)
    }

    func updateUIViewController(_ controller: UIActivityViewController, context: Context) {}
}
