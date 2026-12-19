import SwiftUI

struct LicenseEntry: Codable, Identifiable {
    let displayName: String
    let fileName: String
    let url: String

    var id: String { fileName }

    static let all: [LicenseEntry] = {
        guard let url = Bundle.main.url(forResource: "manifest", withExtension: "json", subdirectory: "licenses"),
              let data = try? Data(contentsOf: url),
              let items = try? JSONDecoder().decode([LicenseEntry].self, from: data) else {
            return []
        }
        return items
    }()

    static func loadAll() -> [LicenseEntry] { all }

    func loadText() -> String {
        guard let url = Bundle.main.url(forResource: fileName, withExtension: nil, subdirectory: "licenses"),
              let text = try? String(contentsOf: url, encoding: .utf8) else {
            return ""
        }
        return text
    }
}

struct SettingsView: View {
    @ObservedObject var onlineCatalog: OnlineCatalogStore
    @AppStorage(HubLanguage.storageKey) private var languageRaw = HubLanguage.system.rawValue
    @AppStorage(HubAppearance.storageKey) private var appearanceRaw = HubAppearance.system.rawValue
    @AppStorage(HubPalette.storageKey) private var paletteRaw = HubPalette.indigo.rawValue
    @AppStorage(HubPalette.customHexKey) private var customHex = HubPalette.defaultCustomHex
    @AppStorage(GameSettingsStore.defaultEncodingKey) private var defaultEncodingRaw = ElfTextEncoding.auto.rawValue
    @AppStorage(HubScreenAwake.storageKey) private var keepScreenOn = true
    @AppStorage(GameSettingsStore.floatingScreenshotEnabledKey) private var floatingScreenshot = false
    @AppStorage(GameSettingsStore.saveScreenshotToPhotosKey) private var saveToPhotos = false
    @AppStorage(OnlineCatalogStore.enabledStorageKey) private var onlineEnabled = false
    @AppStorage(UpdateChecker.storageKey) private var autoCheckUpdates = true

    private enum ActiveSheet: Identifiable {
        case disclaimer
        case release(GitHubReleaseInfo)

        var id: String {
            switch self {
            case .disclaimer: return "disclaimer"
            case .release(let rel): return "release:\(rel.tag)"
            }
        }
    }

    @State private var activeSheet: ActiveSheet?
    @State private var hexInput = HubPalette.currentCustomHex
    @State private var updateState: UpdateCheckResult = .idle
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationView {
            Form {
                Section(hubText("settings.section_appearance")) {
                    Picker(hubText("settings.language"), selection: $languageRaw) {
                        ForEach(HubLanguage.allCases) { lang in
                            Text(lang.nativeLabel).tag(lang.rawValue)
                        }
                    }

                    Picker(hubText("settings.appearance"), selection: $appearanceRaw) {
                        ForEach(HubAppearance.allCases) { mode in
                            Text(hubText(mode.titleKey)).tag(mode.rawValue)
                        }
                    }

                    VStack(alignment: .leading, spacing: 10) {
                        Text(hubText("settings.palette")).font(.subheadline)
                        ScrollView(.horizontal, showsIndicators: false) {
                            HStack(spacing: 12) {
                                ForEach(HubPalette.allCases) { pal in
                                    let isSelected = paletteRaw == pal.rawValue
                                    let swatch = Color(pal.tokens(isDark: false, customHex: customHex).primary)
                                    Button {
                                        paletteRaw = pal.rawValue
                                    } label: {
                                        VStack(spacing: 4) {
                                            Circle()
                                                .fill(swatch)
                                                .frame(width: 30, height: 30)
                                                .overlay(
                                                    Circle()
                                                        .stroke(isSelected ? Color.primary : Color.clear, lineWidth: 2.5)
                                                        .padding(-3)
                                                )
                                            Text(hubText(pal.titleKey))
                                                .font(.caption2)
                                                .foregroundColor(HubTheme.primaryText)
                                        }
                                    }
                                    .buttonStyle(.plain)
                                }
                            }
                            .padding(.vertical, 4)
                        }
                    }

                    if paletteRaw == HubPalette.custom.rawValue {
                        HStack {
                            TextField("#3F51B5", text: $hexInput)
                                .textInputAutocapitalization(.characters)
                                .disableAutocorrection(true)
                            Button(hubText("common.apply")) {
                                if let parsed = HubPalette.parseHex(hexInput) {
                                    let formatted = HubPalette.formatHex(parsed)
                                    hexInput = formatted
                                    customHex = formatted
                                }
                            }
                            .buttonStyle(.bordered)
                        }
                    }
                }

                Section(hubText("settings.section_engine")) {
                    Picker(hubText("settings.default_encoding"), selection: $defaultEncodingRaw) {
                        ForEach(ElfTextEncoding.allCases) { enc in
                            Text(enc.displayName).tag(enc.rawValue)
                        }
                    }
                    Toggle(hubText("settings.keep_screen_on"), isOn: $keepScreenOn)
                    Toggle(hubText("settings.floating_screenshot"), isOn: $floatingScreenshot)
                    Toggle(hubText("settings.save_screenshots_photos"), isOn: $saveToPhotos)
                    NavigationLink {
                        GamepadEditorView(gameID: nil)
                    } label: {
                        Label(hubText("pad.title"), systemImage: "gamecontroller")
                    }
                }

                Section(hubText("settings.section_online")) {
                    Toggle(hubText("settings.online_install"), isOn: Binding(
                        get: { onlineEnabled },
                        set: { newValue in
                            if newValue {
                                activeSheet = .disclaimer
                            } else {
                                onlineEnabled = false
                                onlineCatalog.setEnabled(false)
                            }
                        }
                    ))
                    NavigationLink {
                        WebDavSettingsView()
                    } label: {
                        Label(hubText("webdav.title"), systemImage: "icloud")
                    }
                }

                Section(hubText("settings.section_tools")) {
                    NavigationLink {
                        ToolsView()
                    } label: {
                        Label(hubText("tools.title"), systemImage: "wrench.and.screwdriver")
                    }
                }

                Section(hubText("settings.section_about")) {
                    HStack {
                        Text(hubText("about.version"))
                        Spacer()
                        Text("\(UpdateChecker.currentMarketingVersion) (\(UpdateChecker.currentGitCommit))")
                            .foregroundColor(HubTheme.secondary)
                    }

                    Toggle(hubText("update.auto_check"), isOn: $autoCheckUpdates)

                    Button {
                        runUpdateCheck()
                    } label: {
                        HStack {
                            Label(hubText("update.check"), systemImage: "arrow.triangle.2.circlepath")
                            Spacer()
                            switch updateState {
                            case .checking:
                                ProgressView()
                            case .upToDate:
                                Text(hubText("update.up_to_date"))
                                    .font(.caption)
                                    .foregroundColor(HubTheme.success)
                            case .updateAvailable(let rel):
                                Text(rel.tag)
                                    .font(.caption.bold())
                                    .foregroundColor(HubTheme.primary)
                            case .failed:
                                Text(hubText("update.failed"))
                                    .font(.caption)
                                    .foregroundColor(HubTheme.danger)
                            case .idle:
                                EmptyView()
                            }
                        }
                    }

                    Link(destination: UpdateChecker.repoWebURL) {
                        Label("GitHub · TomorrowX6/ElfHub", systemImage: "link")
                    }

                    NavigationLink {
                        LicensesListView()
                    } label: {
                        Label(hubText("about.licenses"), systemImage: "doc.plaintext")
                    }
                }
            }
            .navigationTitle(hubText("settings.title"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button(hubText("common.done")) { dismiss() }
                }
            }
            .sheet(item: $activeSheet) { sheet in
                switch sheet {
                case .disclaimer:
                    OnlineDisclaimerSheet {
                        onlineEnabled = true
                        onlineCatalog.setEnabled(true)
                    }
                case .release(let rel):
                    UpdateReleaseSheet(release: rel)
                }
            }
        }
        .navigationViewStyle(.stack)
    }

    private func runUpdateCheck() {
        updateState = .checking
        Task {
            let res = await UpdateChecker.checkForUpdates()
            await MainActor.run {
                updateState = res
                if case .updateAvailable(let rel) = res {
                    activeSheet = .release(rel)
                }
            }
        }
    }
}

struct LicensesListView: View {
    private let licenses = LicenseEntry.all

    var body: some View {
        List(licenses) { entry in
            NavigationLink {
                LicenseDetailView(entry: entry)
            } label: {
                VStack(alignment: .leading, spacing: 3) {
                    Text(entry.displayName).font(.headline)
                    Text(entry.url).font(.caption).foregroundColor(HubTheme.secondary)
                }
            }
        }
        .navigationTitle(hubText("about.licenses"))
    }
}

private struct LicenseDetailView: View {
    let entry: LicenseEntry
    @State private var text: String?

    var body: some View {
        Group {
            if let text {
                ScrollView {
                    Text(text)
                        .font(.system(.caption, design: .monospaced))
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .padding()
                }
            } else {
                ProgressView()
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
        .background(HubTheme.background.ignoresSafeArea())
        .navigationTitle(entry.displayName)
        .navigationBarTitleDisplayMode(.inline)
        .task(id: entry.id) {
            let loaded = await Task.detached(priority: .userInitiated) {
                entry.loadText()
            }.value
            if !Task.isCancelled {
                text = loaded
            }
        }
    }
}
