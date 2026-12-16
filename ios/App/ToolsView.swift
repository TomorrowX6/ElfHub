import SwiftUI
import UniformTypeIdentifiers

struct ToolsView: View {
    @State private var gamesBytes: Int64 = 0
    @State private var savesBytes: Int64 = 0
    @State private var logsBytes: Int64 = 0
    @State private var cacheBytes: Int64 = 0
    @State private var fonts: [URL] = []
    @State private var defaultFontName: String? = GameSettingsStore.defaultFontName()
    @State private var importingFont = false
    @State private var isExportingLogs = false
    @State private var shareURL: URL?
    @State private var statusMessage: String?

    var body: some View {
        List {
            Section(hubText("tools.section_storage")) {
                storageRow(hubText("tools.storage_games"), gamesBytes)
                storageRow(hubText("tools.storage_saves"), savesBytes)
                storageRow(hubText("tools.storage_logs"), logsBytes)
                storageRow(hubText("tools.storage_cache"), cacheBytes)
                Button(hubText("tools.clear_cache")) {
                    clearTempCache()
                }
            }

            Section(hubText("tools.section_fonts")) {
                Button {
                    importingFont = true
                } label: {
                    Label(hubText("tools.import_font"), systemImage: "textformat.alt")
                }

                Button {
                    GameSettingsStore.setDefaultFontPath(nil)
                    defaultFontName = nil
                } label: {
                    HStack {
                        Text(hubText("tools.system_font"))
                        Spacer()
                        if defaultFontName == nil {
                            Image(systemName: "checkmark").foregroundColor(HubTheme.primary)
                        }
                    }
                }
                .foregroundColor(HubTheme.primaryText)

                ForEach(fonts, id: \.lastPathComponent) { url in
                    Button {
                        GameSettingsStore.setDefaultFontPath(url.lastPathComponent)
                        defaultFontName = url.lastPathComponent
                    } label: {
                        HStack {
                            Text(url.lastPathComponent)
                            Spacer()
                            if defaultFontName == url.lastPathComponent {
                                Image(systemName: "checkmark").foregroundColor(HubTheme.primary)
                            }
                        }
                    }
                    .foregroundColor(HubTheme.primaryText)
                }
                .onDelete { offsets in
                    let toDelete = offsets.map { fonts[$0] }
                    for url in toDelete where defaultFontName == url.lastPathComponent {
                        GameSettingsStore.setDefaultFontPath(nil)
                        defaultFontName = nil
                    }
                    DispatchQueue.global(qos: .userInitiated).async {
                        for url in toDelete {
                            try? FileManager.default.removeItem(at: url)
                        }
                        DispatchQueue.main.async {
                            reload()
                        }
                    }
                }
            }

            Section(hubText("tools.section_logs")) {
                NavigationLink {
                    LogViewerScreen(title: hubText("tools.engine_log"), url: HubPaths.engineLogFile)
                } label: {
                    Label(hubText("tools.engine_log"), systemImage: "doc.text")
                }
                NavigationLink {
                    LogViewerScreen(title: hubText("tools.crash_log"), url: HubPaths.crashLogFile)
                } label: {
                    Label(hubText("tools.crash_log"), systemImage: "exclamationmark.triangle")
                }
                Button {
                    exportDiagnosticBundle()
                } label: {
                    HStack {
                        Label(hubText("tools.share_logs"), systemImage: "square.and.arrow.up")
                        Spacer()
                        if isExportingLogs { ProgressView() }
                    }
                }
                .disabled(isExportingLogs)
            }

            if let statusMessage {
                Section {
                    Text(statusMessage).font(.footnote).foregroundColor(HubTheme.success)
                }
            }
        }
        .navigationTitle(hubText("tools.title"))
        .onAppear { reload() }
        .fileImporter(isPresented: $importingFont, allowedContentTypes: fontUTTypes) { result in
            if case .success(let url) = result {
                importFont(url)
            }
        }
        .sheet(isPresented: Binding(get: { shareURL != nil }, set: { if !$0 { shareURL = nil } })) {
            if let shareURL {
                ActivityShareSheet(items: [shareURL])
            }
        }
    }

    private var fontUTTypes: [UTType] {
        var types: [UTType] = [.font]
        for ext in ["ttf", "otf", "ttc"] {
            if let t = UTType(filenameExtension: ext) { types.append(t) }
        }
        return types
    }

    private func storageRow(_ title: String, _ bytes: Int64) -> some View {
        HStack {
            Text(title)
            Spacer()
            Text(HubPaths.formatBytes(bytes)).foregroundColor(HubTheme.secondary)
        }
    }

    private func reload() {
        defaultFontName = GameSettingsStore.defaultFontName()
        DispatchQueue.global(qos: .utility).async {
            let f = HubPaths.availableFonts()
            let g = HubPaths.directorySize(at: HubPaths.gamesDir)
            let s = HubPaths.directorySize(at: HubPaths.savesDir)
            let l = HubPaths.directorySize(at: HubPaths.logsDir)
            let c = HubPaths.directorySize(at: HubPaths.tempDir)
            DispatchQueue.main.async {
                fonts = f
                gamesBytes = g
                savesBytes = s
                logsBytes = l
                cacheBytes = c
            }
        }
    }

    private func clearTempCache() {
        DispatchQueue.global(qos: .userInitiated).async {
            try? FileManager.default.removeItem(at: HubPaths.tempDir)
            HubPaths.cleanupOrphanStagingDirs()
            URLCache.shared.removeAllCachedResponses()
            DispatchQueue.main.async {
                statusMessage = hubText("tools.cache_cleared")
                reload()
            }
        }
    }

    private func importFont(_ url: URL) {
        let fileName = url.lastPathComponent
        DispatchQueue.global(qos: .userInitiated).async {
            let granted = url.startAccessingSecurityScopedResource()
            defer { if granted { url.stopAccessingSecurityScopedResource() } }
            HubPaths.ensureBaseDirectories()
            let dest = HubPaths.fontsDir.appendingPathComponent(fileName)
            do {
                if FileManager.default.fileExists(atPath: dest.path) {
                    try FileManager.default.removeItem(at: dest)
                }
                try FileManager.default.copyItem(at: url, to: dest)
                DispatchQueue.main.async {
                    GameSettingsStore.setDefaultFontPath(fileName)
                    defaultFontName = fileName
                    statusMessage = hubText("tools.font_imported", fileName)
                    reload()
                }
            } catch {
                DispatchQueue.main.async {
                    statusMessage = error.localizedDescription
                }
            }
        }
    }

    private func exportDiagnosticBundle() {
        guard !isExportingLogs else { return }
        isExportingLogs = true
        DispatchQueue.global(qos: .userInitiated).async {
            var entries: [SaveZip.Entry] = []
            for file in [HubPaths.engineLogFile, HubPaths.crashLogFile] {
                if let data = try? Data(contentsOf: file), !data.isEmpty {
                    entries.append(SaveZip.Entry(name: file.lastPathComponent, data: data))
                }
            }
            guard !entries.isEmpty else {
                DispatchQueue.main.async {
                    isExportingLogs = false
                    statusMessage = hubText("tools.no_logs")
                }
                return
            }
            let dir = HubPaths.tempDir.appendingPathComponent("diag", isDirectory: true)
            try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            let out = dir.appendingPathComponent("ElfHub_logs.zip")
            let resultURL: URL? = (try? SaveZip.write(entries, to: out)) != nil ? out : nil
            DispatchQueue.main.async {
                isExportingLogs = false
                if let resultURL {
                    shareURL = resultURL
                }
            }
        }
    }
}

struct LogViewerScreen: View {
    let title: String
    let url: URL
    @State private var content = ""
    @State private var logExists = false
    @State private var sharing = false

    var body: some View {
        ScrollView {
            Text(content.isEmpty ? hubText("tools.log_empty") : content)
                .font(.system(.caption, design: .monospaced))
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding()
        }
        .background(HubTheme.background.ignoresSafeArea())
        .navigationTitle(title)
        .toolbar {
            ToolbarItemGroup(placement: .navigationBarTrailing) {
                if logExists {
                    Button { sharing = true } label: { Image(systemName: "square.and.arrow.up") }
                    Button(role: .destructive) {
                        DispatchQueue.global(qos: .userInitiated).async {
                            try? FileManager.default.removeItem(at: url)
                            DispatchQueue.main.async {
                                content = ""
                                logExists = false
                            }
                        }
                    } label: { Image(systemName: "trash") }
                }
            }
        }
        .task(id: url) {
            let loaded: (String, Bool) = await Task.detached(priority: .userInitiated) {
                let exists = FileManager.default.fileExists(atPath: url.path)
                guard exists, let raw = try? String(contentsOf: url, encoding: .utf8) else {
                    return ("", exists)
                }
                let clipped = raw.count > 65_536 ? String(raw.suffix(65_536)) : raw
                return (clipped, true)
            }.value
            if !Task.isCancelled {
                content = loaded.0
                logExists = loaded.1
            }
        }
        .sheet(isPresented: $sharing) {
            ActivityShareSheet(items: [url])
        }
    }
}
