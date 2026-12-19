import SwiftUI
import UniformTypeIdentifiers

struct LauncherView: View {
    @ObservedObject var library: GameLibrary
    @ObservedObject var onlineCatalog: OnlineCatalogStore
    @Binding var pendingExternalImportURL: URL?

    @Environment(\.hubThemeRevision) private var themeRevision
    @AppStorage("hub.gameSort") private var sortRaw = HubGameSort.catalog.rawValue
    @AppStorage("hub.gameFilter") private var filterRaw = HubGameFilter.all.rawValue
    @AppStorage("hub.onboardingDone") private var onboardingDone = false
    @AppStorage(UpdateChecker.storageKey) private var autoCheckUpdates = true

    private enum ActiveSheet: Identifiable {
        case settings
        case onboarding
        case password(URL)
        case updateRelease(GitHubReleaseInfo)

        var id: String {
            switch self {
            case .settings: return "settings"
            case .onboarding: return "onboarding"
            case .password(let url): return "password:\(url.path)"
            case .updateRelease(let rel): return "update:\(rel.tag)"
            }
        }
    }

    @State private var query = ""
    @State private var activeSheet: ActiveSheet?
    @State private var didCheckUpdates = false
    @State private var availableUpdate: GitHubReleaseInfo?
    @State private var showImportMenu = false
    @State private var showFileImporter = false
    @State private var importTypes: [UTType] = [.folder]
    @State private var isImporting = false
    @State private var importProgress: ImportProgress?
    @State private var importCancellation: LocalImportCancellation?
    @State private var importAlertTitle = ""
    @State private var importAlertMessage: String?
    @State private var archivePassword = ""

    private var activeFilter: HubGameFilter {
        HubGameFilter(rawValue: filterRaw) ?? .all
    }

    private var activeSort: HubGameSort {
        HubGameSort(rawValue: sortRaw) ?? .catalog
    }

    private var visibleRecords: [InstalledGameRecord] {
        let trimmed = query.trimmingCharacters(in: .whitespacesAndNewlines)
        let favs = library.favorites
        let filtered = library.records.filter { rec in
            switch activeFilter {
            case .all: break
            case .favorites: if !favs.contains(rec.id) { return false }
            case .installed: if !rec.isInstalled { return false }
            case .ai5win: if rec.effectiveEngine() != .ai5win { return false }
            case .ai6win: if rec.effectiveEngine() != .ai6win { return false }
            }
            if trimmed.isEmpty { return true }
            return rec.entry.searchTerms.contains { $0.localizedCaseInsensitiveContains(trimmed) }
        }
        return filtered.sorted { lhs, rhs in
            if lhs.isInstalled != rhs.isInstalled && activeSort == .catalog {
                return lhs.isInstalled
            }
            switch activeSort {
            case .catalog:
                let li = ElfCatalog.orderIndex[lhs.id] ?? Int.max
                let ri = ElfCatalog.orderIndex[rhs.id] ?? Int.max
                if li != ri { return li < ri }
            case .releaseDate:
                if lhs.entry.year != rhs.entry.year { return lhs.entry.year > rhs.entry.year }
            case .name:
                break
            }
            return lhs.entry.localizedTitle().localizedStandardCompare(rhs.entry.localizedTitle()) == .orderedAscending
        }
    }

    private let gridColumns = [
        GridItem(.adaptive(minimum: 146, maximum: 200), spacing: 14)
    ]

    var body: some View {
        let _ = themeRevision
        let records = visibleRecords
        NavigationView {
            ScrollView {
                VStack(alignment: .leading, spacing: 16) {
                    if autoCheckUpdates, let rel = availableUpdate {
                        updateBanner(rel)
                    }
                    searchBar
                    filterChipsRow

                    if isImporting, let prog = importProgress {
                        importProgressBanner(prog)
                    }

                    if records.isEmpty {
                        emptyStateView
                    } else {
                        LazyVGrid(columns: gridColumns, spacing: 16) {
                            ForEach(records) { rec in
                                NavigationLink {
                                    GameDetailView(gameID: rec.id, library: library, onlineCatalog: onlineCatalog)
                                } label: {
                                    GameGridCard(
                                        record: rec,
                                        isFavorite: library.favorites.contains(rec.id),
                                        hasOnline: onlineCatalog.isEnabled && onlineCatalog.hasOnlineBase(for: rec.id)
                                    )
                                }
                                .buttonStyle(.plain)
                            }
                        }
                    }
                }
                .padding(.horizontal, 16)
                .padding(.vertical, 12)
            }
            .background(HubTheme.background.ignoresSafeArea())
            .navigationTitle("ElfHub")
            .toolbar {
                ToolbarItemGroup(placement: .navigationBarTrailing) {
                    Menu {
                        Picker(hubText("sort.title"), selection: $sortRaw) {
                            ForEach(HubGameSort.allCases) { s in
                                Text(hubText(s.titleKey)).tag(s.rawValue)
                            }
                        }
                    } label: {
                        Image(systemName: "arrow.up.arrow.down.circle")
                    }
                    .accessibilityLabel(hubText("sort.title"))

                    Button {
                        showImportMenu = true
                    } label: {
                        Image(systemName: "plus.circle")
                    }
                    .accessibilityLabel(hubText("import.add_game"))

                    Button {
                        activeSheet = .settings
                    } label: {
                        Image(systemName: "gearshape")
                    }
                    .accessibilityLabel(hubText("settings.title"))
                }
            }
            .onAppear {
                if !onboardingDone && activeSheet == nil {
                    activeSheet = .onboarding
                }
                if onlineCatalog.isEnabled {
                    onlineCatalog.refreshCatalog()
                }
                consumeExternalURLIfNeeded()
            }
            .onChange(of: pendingExternalImportURL) { _ in
                consumeExternalURLIfNeeded()
            }
            .onChange(of: autoCheckUpdates) { enabled in
                if !enabled { availableUpdate = nil }
            }
            .task {
                guard !didCheckUpdates else { return }
                didCheckUpdates = true
                guard autoCheckUpdates else { return }
                if case .updateAvailable(let rel) = await UpdateChecker.checkForUpdates(), autoCheckUpdates {
                    availableUpdate = rel
                }
            }
            .confirmationDialog(hubText("import.choose_source"), isPresented: $showImportMenu) {
                Button(hubText("import.from_folder")) {
                    importTypes = [.folder]
                    showFileImporter = true
                }
                Button(hubText("import.from_archive")) {
                    importTypes = LocalGameImporter.supportedArchiveTypes
                    showFileImporter = true
                }
                Button(hubText("common.cancel"), role: .cancel) {}
            }
            .fileImporter(isPresented: $showFileImporter, allowedContentTypes: importTypes) { result in
                if case .success(let url) = result {
                    startImport(url, password: nil)
                }
            }
            .sheet(item: $activeSheet, onDismiss: {
                consumeExternalURLIfNeeded()
            }) { sheet in
                switch sheet {
                case .settings:
                    SettingsView(onlineCatalog: onlineCatalog)
                case .updateRelease(let rel):
                    UpdateReleaseSheet(release: rel)
                case .onboarding:
                    OnboardingSheet(onlineCatalog: onlineCatalog) {
                        onboardingDone = true
                        activeSheet = nil
                    }
                    .onDisappear { onboardingDone = true }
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
                                    startImport(url, password: pw)
                                }
                            }
                        }
                    }
                    .navigationViewStyle(.stack)
                }
            }
            .alert(importAlertTitle, isPresented: Binding(get: { importAlertMessage != nil }, set: { if !$0 { importAlertMessage = nil } })) {
                Button(hubText("common.ok"), role: .cancel) {}
            } message: {
                Text(importAlertMessage ?? "")
            }
        }
        .navigationViewStyle(.stack)
    }

    private func updateBanner(_ release: GitHubReleaseInfo) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 8) {
                Image(systemName: "arrow.down.circle.fill")
                    .foregroundColor(HubTheme.primary)
                Text(hubText("update.banner_title", release.tag))
                    .font(.subheadline.weight(.semibold))
                    .foregroundColor(HubTheme.primaryText)
                Spacer()
            }
            HStack(spacing: 12) {
                Button(hubText("update.now")) {
                    activeSheet = .updateRelease(release)
                }
                .font(.subheadline.weight(.semibold))
                .foregroundColor(HubTheme.primary)
                Spacer()
                Button(hubText("common.close")) {
                    availableUpdate = nil
                }
                .font(.subheadline)
                .foregroundColor(HubTheme.secondary)
            }
        }
        .hubCard()
    }

    private var searchBar: some View {
        HStack(spacing: 10) {
            Image(systemName: "magnifyingglass").foregroundColor(HubTheme.secondary)
            TextField(hubText("launcher.search_placeholder"), text: $query)
                .submitLabel(.search)
                .disableAutocorrection(true)
                .textInputAutocapitalization(.never)
            if !query.isEmpty {
                Button { query = "" } label: {
                    Image(systemName: "xmark.circle.fill").foregroundColor(HubTheme.secondary)
                }
            }
        }
        .padding(.horizontal, 14)
        .frame(minHeight: 46)
        .background(HubTheme.surface, in: RoundedRectangle(cornerRadius: 14, style: .continuous))
        .overlay(
            RoundedRectangle(cornerRadius: 14, style: .continuous)
                .strokeBorder(Color.primary.opacity(0.06), lineWidth: 1)
        )
    }

    private var filterChipsRow: some View {
        ScrollView(.horizontal, showsIndicators: false) {
            HStack(spacing: 8) {
                ForEach(HubGameFilter.allCases) { filter in
                    let selected = filter == activeFilter
                    Button {
                        filterRaw = filter.rawValue
                    } label: {
                        Text(hubText(filter.titleKey))
                            .font(.subheadline.weight(selected ? .semibold : .regular))
                            .foregroundColor(selected ? HubTheme.onPrimary : HubTheme.primaryText)
                            .padding(.horizontal, 14)
                            .padding(.vertical, 7)
                            .background(
                                Capsule().fill(selected ? HubTheme.primary : HubTheme.surface)
                            )
                    }
                    .buttonStyle(.plain)
                }
            }
        }
    }

    private func importProgressBanner(_ prog: ImportProgress) -> some View {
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
            Text(prog.detail)
                .font(.caption)
                .foregroundColor(HubTheme.secondary)
                .lineLimit(1)
        }
        .hubCard()
    }

    private var emptyStateView: some View {
        VStack(spacing: 12) {
            Image(systemName: query.isEmpty ? "tray" : "magnifyingglass")
                .font(.largeTitle)
                .foregroundColor(HubTheme.secondary)
            Text(query.isEmpty ? hubText("launcher.empty_filter") : hubText("launcher.no_results"))
                .font(.headline)
                .foregroundColor(HubTheme.secondary)
            if !query.isEmpty || activeFilter != .all {
                Button(hubText("launcher.reset_filters")) {
                    query = ""
                    filterRaw = HubGameFilter.all.rawValue
                }
                .buttonStyle(.bordered)
            }
        }
        .frame(maxWidth: .infinity)
        .padding(.vertical, 48)
    }

    private func consumeExternalURLIfNeeded() {
        guard let url = pendingExternalImportURL, !isImporting, activeSheet == nil else { return }
        pendingExternalImportURL = nil
        startImport(url, password: nil)
    }

    private func startImport(_ url: URL, password: String?) {
        guard !isImporting else { return }
        isImporting = true
        let cancel = LocalImportCancellation()
        importCancellation = cancel
        importProgress = ImportProgress(phase: hubText("import.phase_preparing"), detail: url.lastPathComponent, bytesDone: 0, bytesTotal: 0)

        DispatchQueue.global(qos: .userInitiated).async {
            do {
                let entry = try LocalGameImporter.importLocalURL(url, password: password, cancellation: cancel) { prog in
                    DispatchQueue.main.async { importProgress = prog }
                }
                DispatchQueue.main.async {
                    isImporting = false
                    importProgress = nil
                    importCancellation = nil
                    library.reload()
                    importAlertTitle = hubText("import.success_title")
                    importAlertMessage = hubText("import.success_msg", entry.localizedTitle())
                    consumeExternalURLIfNeeded()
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
                    importAlertTitle = hubText("common.error")
                    importAlertMessage = error.localizedDescription
                    consumeExternalURLIfNeeded()
                }
            }
        }
    }
}

private struct GameGridCard: View {
    let record: InstalledGameRecord
    let isFavorite: Bool
    let hasOnline: Bool

    var body: some View {
        let entry = record.entry
        let accent = HubTheme.accentColor(hex: entry.accentHex)

        VStack(alignment: .leading, spacing: 8) {
            ZStack(alignment: .topTrailing) {
                CoverImageView(gameID: entry.id, accent: accent)
                    .frame(height: 196)
                    .frame(maxWidth: .infinity)
                    .clipped()
                    .opacity(record.isInstalled ? 1.0 : 0.72)

                VStack(alignment: .trailing, spacing: 4) {
                    if record.isInstalled {
                        Text(hubText("badge.installed"))
                            .font(.system(size: 10, weight: .bold))
                            .foregroundColor(.white)
                            .padding(.horizontal, 7)
                            .padding(.vertical, 3)
                            .background(accent.opacity(0.92), in: Capsule())
                    } else if hasOnline {
                        Image(systemName: "icloud.and.arrow.down")
                            .font(.caption2.bold())
                            .foregroundColor(.white)
                            .padding(5)
                            .background(Color.black.opacity(0.6), in: Circle())
                    }
                    if record.hasChinesePatch {
                        Text(hubText("badge.cn_short"))
                            .font(.system(size: 10, weight: .bold))
                            .foregroundColor(.white)
                            .padding(.horizontal, 6)
                            .padding(.vertical, 2)
                            .background(Color.green.opacity(0.9), in: Capsule())
                    }
                    if isFavorite {
                        Image(systemName: "star.fill")
                            .font(.caption2)
                            .foregroundColor(.yellow)
                            .padding(5)
                            .background(Color.black.opacity(0.55), in: Circle())
                    }
                }
                .padding(8)
            }

            VStack(alignment: .leading, spacing: 3) {
                Text(entry.localizedTitle())
                    .font(.subheadline.bold())
                    .foregroundColor(HubTheme.primaryText)
                    .lineLimit(1)

                HStack(spacing: 6) {
                    Text(record.effectiveEngine().displayName)
                        .font(.caption2.bold())
                        .foregroundColor(accent)
                    if entry.year > 0 {
                        Text("· \(entry.year)")
                            .font(.caption2)
                            .foregroundColor(HubTheme.secondary)
                    }
                    Spacer()
                }
            }
            .padding(.horizontal, 10)
            .padding(.bottom, 10)
        }
        .background(HubTheme.surface, in: RoundedRectangle(cornerRadius: 14, style: .continuous))
        .clipShape(RoundedRectangle(cornerRadius: 14, style: .continuous))
        .overlay(
            RoundedRectangle(cornerRadius: 14, style: .continuous)
                .strokeBorder(record.isInstalled ? accent.opacity(0.45) : Color.primary.opacity(0.06), lineWidth: record.isInstalled ? 1.5 : 1)
        )
    }
}

struct OnboardingSheet: View {
    @ObservedObject var onlineCatalog: OnlineCatalogStore
    let onFinish: () -> Void

    @State private var showDisclaimer = false

    var body: some View {
        NavigationView {
            ScrollView {
                VStack(alignment: .leading, spacing: 20) {
                    VStack(spacing: 10) {
                        Image(systemName: "sparkles.tv.fill")
                            .font(.system(size: 52))
                            .foregroundColor(HubTheme.primary)
                        Text(hubText("onboarding.welcome_title"))
                            .font(.title2.bold())
                        Text(hubText("onboarding.welcome_subtitle"))
                            .font(.subheadline)
                            .foregroundColor(HubTheme.secondary)
                            .multilineTextAlignment(.center)
                    }
                    .frame(maxWidth: .infinity)
                    .padding(.top, 8)

                    featureRow(icon: "cpu", title: hubText("onboarding.dual_engine_title"), detail: hubText("onboarding.dual_engine_desc"))
                    featureRow(icon: "folder.badge.plus", title: hubText("onboarding.import_title"), detail: hubText("onboarding.import_desc"))
                    featureRow(icon: "gamecontroller", title: hubText("onboarding.controls_title"), detail: hubText("onboarding.controls_desc"))

                    VStack(alignment: .leading, spacing: 8) {
                        Text(hubText("settings.online_install")).font(.headline)
                        Text(hubText("onboarding.online_intro"))
                            .font(.footnote)
                            .foregroundColor(HubTheme.secondary)
                        Button(hubText("onboarding.enable_online")) {
                            showDisclaimer = true
                        }
                        .buttonStyle(.bordered)
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .hubCard()

                    Button {
                        onFinish()
                    } label: {
                        Text(hubText("onboarding.get_started"))
                            .font(.headline)
                            .foregroundColor(HubTheme.onPrimary)
                            .frame(maxWidth: .infinity)
                            .padding(.vertical, 13)
                            .background(HubTheme.primary, in: RoundedRectangle(cornerRadius: 14))
                    }
                }
                .padding()
            }
            .background(HubTheme.background.ignoresSafeArea())
            .navigationTitle("ElfHub")
            .navigationBarTitleDisplayMode(.inline)
            .sheet(isPresented: $showDisclaimer) {
                OnlineDisclaimerSheet {
                    onlineCatalog.setEnabled(true)
                }
            }
        }
        .navigationViewStyle(.stack)
    }

    private func featureRow(icon: String, title: String, detail: String) -> some View {
        HStack(alignment: .top, spacing: 12) {
            Image(systemName: icon)
                .font(.title3)
                .foregroundColor(HubTheme.primary)
                .frame(width: 28)
            VStack(alignment: .leading, spacing: 3) {
                Text(title).font(.headline)
                Text(detail).font(.subheadline).foregroundColor(HubTheme.secondary)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .hubCard()
    }
}
