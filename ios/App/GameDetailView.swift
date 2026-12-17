import SwiftUI
import UniformTypeIdentifiers

struct GameDetailView: View {
    let gameID: String
    @ObservedObject var library: GameLibrary
    @ObservedObject var onlineCatalog: OnlineCatalogStore

    private enum ActiveSheet: Identifiable {
        case touchGuide
        case password(URL)

        var id: String {
            switch self {
            case .touchGuide: return "touchGuide"
            case .password(let url): return "password:\(url.path)"
            }
        }
    }

    @Environment(\.dismiss) private var dismiss

    @State private var engineOverride: String = "auto"
    @State private var encodingOverride: String = "default"
    @State private var ai6Speed: Int = 1
    @State private var selectedFontName: String = ""
    @State private var availableFonts: [URL] = []

    @State private var activeSheet: ActiveSheet?
    @State private var showUninstallConfirm = false
    @State private var showImportPicker = false
    @State private var importTypes: [UTType] = [.folder]
    @State private var showImportMenu = false
    @State private var isImporting = false
    @State private var importProgress: ImportProgress?
    @State private var importCancellation: LocalImportCancellation?
    @State private var importError: String?
    @State private var archivePassword = ""

    private var record: InstalledGameRecord? {
        library.record(for: gameID)
    }

    var body: some View {
        Group {
            if let record {
                detailScroll(for: record)
            } else {
                Text(hubText("detail.not_found"))
                    .foregroundColor(HubTheme.secondary)
            }
        }
        .background(HubTheme.background.ignoresSafeArea())
        .navigationBarTitleDisplayMode(.inline)
        .onAppear { syncSettings() }
    }

    @ViewBuilder
    private func detailScroll(for record: InstalledGameRecord) -> some View {
        let entry = record.entry
        let accent = HubTheme.accentColor(hex: entry.accentHex)
        let isFav = library.favorites.contains(entry.id)
        let effectiveEngine = record.effectiveEngine()

        ScrollView {
            VStack(alignment: .leading, spacing: 18) {
                // Header card
                HStack(alignment: .top, spacing: 16) {
                    CoverImageView(gameID: entry.id, accent: accent)
                        .frame(width: 112, height: 156)
                        .clipShape(RoundedRectangle(cornerRadius: 12, style: .continuous))
                        .shadow(color: .black.opacity(0.18), radius: 6, y: 3)

                    VStack(alignment: .leading, spacing: 8) {
                        Text(entry.localizedTitle())
                            .font(.title3.bold())
                            .foregroundColor(HubTheme.primaryText)

                        let sub = entry.secondaryTitle()
                        if !sub.isEmpty {
                            Text(sub)
                                .font(.caption)
                                .foregroundColor(HubTheme.secondary)
                                .lineLimit(2)
                        }

                        HStack(spacing: 6) {
                            badge(effectiveEngine.displayName, color: accent)
                            if entry.year > 0 {
                                badge("\(entry.year)", color: HubTheme.secondary)
                            }
                            if record.hasChinesePatch {
                                badge(hubText("badge.cn_patch"), color: HubTheme.success)
                            }
                        }

                        if !entry.tags.isEmpty {
                            Text(entry.tags.prefix(5).joined(separator: " · "))
                                .font(.caption2)
                                .foregroundColor(HubTheme.secondary)
                        }

                        Spacer(minLength: 0)

                        HStack(spacing: 10) {
                            if record.isInstalled {
                                Button {
                                    library.launch(record)
                                } label: {
                                    Label(hubText("detail.play"), systemImage: "play.fill")
                                        .font(.headline)
                                        .foregroundColor(.white)
                                        .padding(.horizontal, 18)
                                        .padding(.vertical, 10)
                                        .background(accent, in: Capsule())
                                }
                                .disabled(library.isRunningGame)
                            } else {
                                Button {
                                    showImportMenu = true
                                } label: {
                                    Label(hubText("detail.import_local"), systemImage: "square.and.arrow.down")
                                        .font(.subheadline.bold())
                                        .foregroundColor(HubTheme.onPrimary)
                                        .padding(.horizontal, 14)
                                        .padding(.vertical, 9)
                                        .background(HubTheme.primary, in: Capsule())
                                }
                                .disabled(isImporting)
                            }

                            Button {
                                library.toggleFavorite(entry.id)
                            } label: {
                                Image(systemName: isFav ? "star.fill" : "star")
                                    .font(.title3)
                                    .foregroundColor(isFav ? .yellow : HubTheme.secondary)
                                    .frame(width: 40, height: 40)
                                    .background(HubTheme.variant, in: Circle())
                            }
                            .accessibilityLabel(hubText("detail.favorite"))
                        }
                    }
                }
                .hubCard()

                if isImporting, let prog = importProgress {
                    VStack(alignment: .leading, spacing: 8) {
                        HStack {
                            ProgressView()
                            Text(prog.phase).font(.headline)
                            Spacer()
                            Button(hubText("common.cancel"), role: .destructive) {
                                importCancellation?.cancel()
                            }
                            .font(.caption.bold())
                        }
                        if prog.bytesTotal > 0 {
                            ProgressView(value: min(1.0, Double(prog.bytesDone) / Double(prog.bytesTotal)))
                        }
                        Text(prog.detail).font(.caption).foregroundColor(HubTheme.secondary).lineLimit(1)
                    }
                    .hubCard()
                }

                if !record.isInstalled && onlineCatalog.isEnabled && onlineCatalog.hasOnlineBase(for: entry.id) {
                    OnlineInstallCard(entry: entry, onlineCatalog: onlineCatalog) {
                        library.reload()
                    }
                }

                if !entry.summaryZh.isEmpty {
                    VStack(alignment: .leading, spacing: 6) {
                        Text(hubText("detail.summary")).font(.headline)
                        Text(entry.summaryZh)
                            .font(.subheadline)
                            .foregroundColor(HubTheme.secondary)
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .hubCard()
                }

                // Engine & runtime options
                VStack(alignment: .leading, spacing: 14) {
                    Text(hubText("detail.section_runtime")).font(.headline)

                    HStack {
                        Text(hubText("detail.engine"))
                        Spacer()
                        Picker(hubText("detail.engine"), selection: $engineOverride) {
                            Text(hubText("detail.auto_detect")).tag("auto")
                            Text("AI5WIN").tag(ElfEngine.ai5win.rawValue)
                            Text("AI6WIN").tag(ElfEngine.ai6win.rawValue)
                        }
                        .pickerStyle(.menu)
                        .onChange(of: engineOverride) { val in
                            GameSettingsStore.setEngineOverride(ElfEngine(rawValue: val), for: entry.id)
                        }
                    }

                    Divider()

                    HStack {
                        Text(hubText("detail.encoding"))
                        Spacer()
                        Picker(hubText("detail.encoding"), selection: $encodingOverride) {
                            Text(hubText("detail.use_default")).tag("default")
                            ForEach(ElfTextEncoding.allCases) { enc in
                                Text(enc.displayName).tag(enc.rawValue)
                            }
                        }
                        .pickerStyle(.menu)
                        .onChange(of: encodingOverride) { val in
                            GameSettingsStore.setEncodingOverride(ElfTextEncoding(rawValue: val), for: entry.id)
                        }
                    }

                    if effectiveEngine == .ai6win {
                        Divider()
                        VStack(alignment: .leading, spacing: 8) {
                            Text(hubText("detail.ai6_speed")).font(.subheadline)
                            Picker(hubText("detail.ai6_speed"), selection: $ai6Speed) {
                                ForEach(1...4, id: \.self) { mult in
                                    Text("\(mult)x").tag(mult)
                                }
                            }
                            .pickerStyle(.segmented)
                            .onChange(of: ai6Speed) { mult in
                                GameSettingsStore.setAi6Speed(mult, for: entry.id)
                            }
                        }
                    }

                    Divider()

                    HStack {
                        Text(hubText("detail.font"))
                        Spacer()
                        Picker(hubText("detail.font"), selection: $selectedFontName) {
                            Text(hubText("detail.use_default")).tag("")
                            ForEach(availableFonts, id: \.lastPathComponent) { url in
                                Text(url.lastPathComponent).tag(url.lastPathComponent)
                            }
                        }
                        .pickerStyle(.menu)
                        .onChange(of: selectedFontName) { name in
                            GameSettingsStore.setFontPath(name.isEmpty ? nil : name, for: entry.id)
                        }
                    }
                }
                .hubCard()

                // Management tools
                VStack(spacing: 0) {
                    NavigationLink {
                        SaveManagerView(record: record)
                    } label: {
                        managementRow(icon: "externaldrive", title: hubText("saves.title"))
                    }

                    Divider().padding(.leading, 44)

                    NavigationLink {
                        ModManagerView(record: record, onlineCatalog: onlineCatalog) {
                            library.reload()
                        }
                    } label: {
                        managementRow(icon: "puzzlepiece.extension", title: hubText("mod.title"))
                    }
                    .disabled(!record.isInstalled)

                    Divider().padding(.leading, 44)

                    NavigationLink {
                        GamepadEditorView(gameID: entry.id)
                    } label: {
                        managementRow(icon: "gamecontroller", title: hubText("pad.title"))
                    }

                    Divider().padding(.leading, 44)

                    Button {
                        activeSheet = .touchGuide
                    } label: {
                        managementRow(icon: "hand.tap", title: hubText("guide.title"))
                    }
                }
                .background(HubTheme.surface, in: RoundedRectangle(cornerRadius: 16, style: .continuous))
                .overlay(
                    RoundedRectangle(cornerRadius: 16, style: .continuous)
                        .strokeBorder(Color.primary.opacity(0.06), lineWidth: 1)
                )

                if record.isInstalled {
                    Button(role: .destructive) {
                        showUninstallConfirm = true
                    } label: {
                        Label(hubText("detail.uninstall"), systemImage: "trash")
                            .font(.headline)
                            .frame(maxWidth: .infinity)
                            .padding(.vertical, 12)
                            .background(HubTheme.danger.opacity(0.12), in: RoundedRectangle(cornerRadius: 12))
                    }
                }
            }
            .padding()
        }
        .confirmationDialog(hubText("import.choose_source"), isPresented: $showImportMenu) {
            Button(hubText("import.from_folder")) {
                importTypes = [.folder]
                showImportPicker = true
            }
            Button(hubText("import.from_archive")) {
                importTypes = LocalGameImporter.supportedArchiveTypes
                showImportPicker = true
            }
            Button(hubText("common.cancel"), role: .cancel) {}
        }
        .fileImporter(isPresented: $showImportPicker, allowedContentTypes: importTypes) { result in
            if case .success(let url) = result {
                startLocalImport(url, password: nil)
            }
        }
        .sheet(item: $activeSheet) { sheet in
            switch sheet {
            case .touchGuide:
                TouchGuideView()
            case .password(let url):
                NavigationView {
                    Form {
                        Section(hubText("import.password_prompt")) {
                            SecureField(hubText("import.password_placeholder"), text: $archivePassword)
                        }
                    }
                    .navigationTitle(hubText("import.password_title"))
                    .navigationBarTitleDisplayMode(.inline)
                    .toolbar {
                        ToolbarItem(placement: .cancellationAction) {
                            Button(hubText("common.cancel")) {
                                archivePassword = ""
                                activeSheet = nil
                            }
                        }
                        ToolbarItem(placement: .confirmationAction) {
                            Button(hubText("common.ok")) {
                                let pw = archivePassword
                                archivePassword = ""
                                activeSheet = nil
                                startLocalImport(url, password: pw)
                            }
                        }
                    }
                }
                .navigationViewStyle(.stack)
            }
        }
        .alert(hubText("detail.uninstall_title"), isPresented: $showUninstallConfirm) {
            Button(hubText("common.cancel"), role: .cancel) {}
            Button(hubText("detail.uninstall"), role: .destructive) {
                let wasCustom = record.isCustom
                do {
                    try library.uninstall(record)
                    if wasCustom {
                        dismiss()
                    }
                } catch {
                    importError = error.localizedDescription
                }
            }
        } message: {
            Text(hubText("detail.uninstall_msg"))
        }
        .alert(hubText("common.error"), isPresented: Binding(get: { importError != nil }, set: { if !$0 { importError = nil } })) {
            Button(hubText("common.ok"), role: .cancel) {}
        } message: {
            Text(importError ?? "")
        }
        .alert(hubText("common.error"), isPresented: Binding(get: { library.launchError != nil }, set: { if !$0 { library.launchError = nil } })) {
            Button(hubText("common.ok"), role: .cancel) {}
        } message: {
            Text(library.launchError ?? "")
        }
    }

    private func badge(_ text: String, color: Color) -> some View {
        Text(text)
            .font(.caption2.bold())
            .foregroundColor(color)
            .padding(.horizontal, 8)
            .padding(.vertical, 3)
            .background(color.opacity(0.14), in: Capsule())
    }

    private func managementRow(icon: String, title: String) -> some View {
        HStack(spacing: 12) {
            Image(systemName: icon)
                .foregroundColor(HubTheme.primary)
                .frame(width: 24)
            Text(title)
                .foregroundColor(HubTheme.primaryText)
            Spacer()
            Image(systemName: "chevron.right")
                .font(.caption.bold())
                .foregroundColor(HubTheme.secondary)
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 13)
    }

    private func syncSettings() {
        engineOverride = GameSettingsStore.engineOverride(for: gameID)?.rawValue ?? "auto"
        encodingOverride = GameSettingsStore.encodingOverride(for: gameID)?.rawValue ?? "default"
        ai6Speed = GameSettingsStore.ai6Speed(for: gameID)
        selectedFontName = GameSettingsStore.fontName(for: gameID) ?? ""
        availableFonts = HubPaths.availableFonts()
    }

    private func startLocalImport(_ url: URL, password: String?) {
        guard !isImporting else { return }
        isImporting = true
        importError = nil
        let cancel = LocalImportCancellation()
        importCancellation = cancel
        importProgress = ImportProgress(phase: hubText("import.phase_preparing"), detail: url.lastPathComponent, bytesDone: 0, bytesTotal: 0)
        let targetID = gameID
        DispatchQueue.global(qos: .userInitiated).async {
            do {
                _ = try LocalGameImporter.importLocalURL(url, preferredGameID: targetID, password: password, cancellation: cancel) { prog in
                    DispatchQueue.main.async { importProgress = prog }
                }
                DispatchQueue.main.async {
                    isImporting = false
                    importProgress = nil
                    importCancellation = nil
                    library.reload()
                }
            } catch LocalImportError.passwordRequired {
                DispatchQueue.main.async {
                    isImporting = false
                    importProgress = nil
                    importCancellation = nil
                    archivePassword = ""
                    activeSheet = .password(url)
                }
            } catch {
                DispatchQueue.main.async {
                    isImporting = false
                    importProgress = nil
                    importCancellation = nil
                    importError = error.localizedDescription
                }
            }
        }
    }
}
