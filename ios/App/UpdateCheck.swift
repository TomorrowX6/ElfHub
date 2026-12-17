import Foundation
import SwiftUI

struct GitHubReleaseInfo: Equatable {
    let tag: String
    let title: String
    let notes: String
    let htmlURL: URL
    let ipaURL: URL?
}

enum UpdateCheckResult: Equatable {
    case idle
    case checking
    case upToDate(currentVersion: String)
    case updateAvailable(GitHubReleaseInfo)
    case failed(String)
}

enum UpdateChecker {
    static let repoWebURL = URL(string: "https://github.com/TomorrowX6/ElfHub")!
    static let latestReleaseAPI = URL(string: "https://api.github.com/repos/TomorrowX6/ElfHub/releases/latest")!

    static var currentMarketingVersion: String {
        (Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String) ?? "1.1.26"
    }

    static var currentGitCommit: String {
        let raw = (Bundle.main.infoDictionary?["ElfHubGitCommit"] as? String) ?? ""
        return raw.isEmpty ? "dev" : String(raw.prefix(8))
    }

    struct Semver: Comparable {
        let major: Int
        let minor: Int
        let patch: Int

        static func parse(_ raw: String) -> Semver? {
            var s = raw.trimmingCharacters(in: .whitespacesAndNewlines)
            if s.hasPrefix("v") || s.hasPrefix("V") { s.removeFirst() }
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

    static func checkForUpdates() async -> UpdateCheckResult {
        var req = URLRequest(url: latestReleaseAPI, timeoutInterval: 15)
        req.setValue("ElfHub/\(currentMarketingVersion) (iOS)", forHTTPHeaderField: "User-Agent")
        req.setValue("application/vnd.github+json", forHTTPHeaderField: "Accept")
        do {
            let (data, resp) = try await URLSession.shared.data(for: req)
            let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
            guard code == 200 else {
                return .failed("GitHub HTTP \(code)")
            }
            guard let json = try JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let tag = json["tag_name"] as? String, !tag.isEmpty else {
                return .failed(hubText("update.error_parse"))
            }
            let title = ((json["name"] as? String) ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
            let notes = ((json["body"] as? String) ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
            let htmlStr = (json["html_url"] as? String) ?? "\(repoWebURL.absoluteString)/releases/tag/\(tag)"
            let htmlURL = URL(string: htmlStr) ?? repoWebURL

            var ipaURL: URL?
            if let assets = json["assets"] as? [[String: Any]] {
                for asset in assets {
                    if let name = asset["name"] as? String, name.lowercased().hasSuffix(".ipa"),
                       let dl = asset["browser_download_url"] as? String, let u = URL(string: dl) {
                        ipaURL = u
                        break
                    }
                }
            }

            let cur = currentMarketingVersion
            if let remoteVer = Semver.parse(tag), let localVer = Semver.parse(cur), remoteVer > localVer {
                return .updateAvailable(GitHubReleaseInfo(
                    tag: tag,
                    title: title.isEmpty ? "ElfHub \(tag)" : title,
                    notes: notes,
                    htmlURL: htmlURL,
                    ipaURL: ipaURL
                ))
            }
            return .upToDate(currentVersion: cur)
        } catch {
            return .failed(error.localizedDescription)
        }
    }
}

struct UpdateReleaseSheet: View {
    let release: GitHubReleaseInfo
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationView {
            ScrollView {
                VStack(alignment: .leading, spacing: 16) {
                    HStack {
                        Image(systemName: "arrow.down.circle.fill")
                            .font(.largeTitle)
                            .foregroundColor(HubTheme.primary)
                        VStack(alignment: .leading, spacing: 4) {
                            Text(release.title).font(.headline)
                            Text(release.tag).font(.subheadline).foregroundColor(HubTheme.secondary)
                        }
                    }
                    if !release.notes.isEmpty {
                        Text(release.notes)
                            .font(.subheadline)
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .hubCard()
                    }
                    Link(destination: release.ipaURL ?? release.htmlURL) {
                        Text(hubText("update.open_release"))
                            .font(.headline)
                            .foregroundColor(HubTheme.onPrimary)
                            .frame(maxWidth: .infinity)
                            .padding(.vertical, 12)
                            .background(HubTheme.primary, in: RoundedRectangle(cornerRadius: 12))
                    }
                }
                .padding()
            }
            .background(HubTheme.background.ignoresSafeArea())
            .navigationTitle(hubText("update.available_title"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button(hubText("common.close")) { dismiss() }
                }
            }
        }
        .navigationViewStyle(.stack)
    }
}
