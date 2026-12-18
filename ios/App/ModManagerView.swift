import SwiftUI
import UniformTypeIdentifiers

struct ModManagerView: View {
    let record: InstalledGameRecord
    @ObservedObject var onlineCatalog: OnlineCatalogStore
    var onChanged: () -> Void

    @State private var snapshot = ModStateSnapshot(hasChinesePatch: false, backedUpFiles: [], addedFiles: [])
    @State private var pickingPatch = false
    @State private var isWorking = false
    @State private var progressText = ""
    @State private var statusMessage: String?
    @State private var errorMessage: String?
    @State private var showRestoreConfirm = false
    @State private var pendingPasswordURL: URL?
    @State private var archivePassword = ""
    @State private var showPasswordSheet = false

    var body: some View {
        List {
            Section(hubText("mod.section_status")) {
                HStack {
                    Text(hubText("mod.cn_status"))
                    Spacer()
                    Text(snapshot.hasChinesePatch ? hubText("mod.status_installed") : hubText("mod.status_none"))
                        .foregroundColor(snapshot.hasChinesePatch ? HubTheme.success : HubTheme.secondary)
                }
                if let root = record.gameRoot {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(hubText("mod.game_dir")).font(.caption).foregroundColor(HubTheme.secondary)
                        Text(root.path).font(.caption2).foregroundColor(HubTheme.secondary)
                    }
                }
            }

            Section(hubText("mod.section_actions")) {
                if onlineCatalog.isEnabled && onlineCatalog.hasOnlineCnPatch(for: record.id) {
                    Button {
                        applyOnlineCnPatch()
                    } label: {
                        Label(hubText("mod.install_online_cn"), systemImage: "icloud.and.arrow.down")
                    }
                    .disabled(isWorking || record.gameRoot == nil)
                }

                Button {
                    pickingPatch = true
                } label: {
                    Label(hubText("mod.install_local_archive"), systemImage: "doc.zipper")
                }
                .disabled(isWorking || record.gameRoot == nil)

                if snapshot.canRestore {
                    Button(role: .destructive) {
                        showRestoreConfirm = true
                    } label: {
                        Label(hubText("mod.restore_original"), systemImage: "arrow.uturn.backward")
                    }
                    .disabled(isWorking)
                }
            }

            if isWorking {
                Section {
                    HStack(spacing: 12) {
                        ProgressView()
                        Text(progressText.isEmpty ? hubText("common.working") : progressText)
                            .font(.subheadline)
                    }
                }
            } else if let statusMessage {
                Section {
                    Text(statusMessage)
                        .font(.footnote)
                        .foregroundColor(HubTheme.success)
                }
            }

            Section(hubText("mod.section_backups")) {
                if snapshot.backedUpFiles.isEmpty && snapshot.addedFiles.isEmpty {
                    Text(hubText("mod.no_backups"))
                        .foregroundColor(HubTheme.secondary)
                } else {
                    ForEach(snapshot.backedUpFiles) { item in
                        HStack {
                            Text(item.relativePath).font(.subheadline)
                            Spacer()
                            Text(HubPaths.formatBytes(item.sizeBytes))
                                .font(.caption)
                                .foregroundColor(HubTheme.secondary)
                        }
                    }
                    if !snapshot.addedFiles.isEmpty {
                        Text(hubText("mod.added_files_count", snapshot.addedFiles.count))
                            .font(.caption)
                            .foregroundColor(HubTheme.secondary)
                    }
                }
            }
        }
        .navigationTitle(hubText("mod.title"))
        .onAppear { reload() }
        .fileImporter(isPresented: $pickingPatch, allowedContentTypes: LocalGameImporter.supportedArchiveTypes) { result in
            switch result {
            case .success(let url):
                applyLocalPatch(url, password: nil)
            case .failure(let err):
                errorMessage = err.localizedDescription
            }
        }
        .sheet(isPresented: $showPasswordSheet) {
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
                            pendingPasswordURL = nil
                            archivePassword = ""
                            showPasswordSheet = false
                        }
                    }
                    ToolbarItem(placement: .confirmationAction) {
                        Button(hubText("common.ok")) {
                            let url = pendingPasswordURL
                            let pw = archivePassword
                            archivePassword = ""
                            showPasswordSheet = false
                            if let url { applyLocalPatch(url, password: pw) }
                        }
                    }
                }
            }
            .navigationViewStyle(.stack)
        }
        .alert(hubText("mod.restore_confirm_title"), isPresented: $showRestoreConfirm) {
            Button(hubText("common.cancel"), role: .cancel) {}
            Button(hubText("mod.restore_original"), role: .destructive) {
                restoreOriginal()
            }
        } message: {
            Text(hubText("mod.restore_confirm_msg"))
        }
        .alert(hubText("common.error"), isPresented: Binding(get: { errorMessage != nil }, set: { if !$0 { errorMessage = nil } })) {
            Button(hubText("common.ok"), role: .cancel) {}
        } message: {
            Text(errorMessage ?? "")
        }
    }

    private func reload() {
        guard let root = record.gameRoot else { return }
        DispatchQueue.global(qos: .userInitiated).async {
            let inspected = ModManager.inspect(gameRoot: root)
            DispatchQueue.main.async {
                snapshot = inspected
            }
        }
    }

    private func applyLocalPatch(_ url: URL, password: String?) {
        guard !isWorking, let root = record.gameRoot else { return }
        isWorking = true
        statusMessage = nil
        progressText = hubText("mod.online_applying")

        DispatchQueue.global(qos: .userInitiated).async {
            do {
                let count = try ModManager.applyPatchArchive(url, to: root, password: password) { _, name in
                    DispatchQueue.main.async { progressText = name }
                }
                DispatchQueue.main.async {
                    isWorking = false
                    pendingPasswordURL = nil
                    statusMessage = hubText("mod.applied_count", count)
                    reload()
                    onChanged()
                }
            } catch ModManagerError.passwordRequired {
                DispatchQueue.main.async {
                    isWorking = false
                    pendingPasswordURL = url
                    showPasswordSheet = true
                }
            } catch {
                DispatchQueue.main.async {
                    isWorking = false
                    errorMessage = error.localizedDescription
                }
            }
        }
    }

    private func applyOnlineCnPatch() {
        guard !isWorking, let root = record.gameRoot else { return }
        isWorking = true
        statusMessage = nil
        progressText = hubText("mod.online_fetching")
        let gameID = record.id
        let manifestURL = onlineCatalog.item(for: gameID)?.manifestUrl

        Task {
            do {
                let count = try await OnlineCatalogStore.downloadAndApplyOnlineCnPatch(
                    gameID: gameID,
                    manifestURL: manifestURL,
                    gameRoot: root
                ) { status in
                    Task { @MainActor in progressText = status }
                }
                await MainActor.run {
                    isWorking = false
                    statusMessage = hubText("mod.applied_count", count)
                    reload()
                    onChanged()
                }
            } catch {
                await MainActor.run {
                    isWorking = false
                    errorMessage = error.localizedDescription
                }
            }
        }
    }

    private func restoreOriginal() {
        guard !isWorking, let root = record.gameRoot else { return }
        isWorking = true
        progressText = hubText("mod.restoring")
        DispatchQueue.global(qos: .userInitiated).async {
            do {
                let count = try ModManager.restoreBackup(in: root)
                DispatchQueue.main.async {
                    isWorking = false
                    statusMessage = hubText("mod.restored_count", count)
                    reload()
                    onChanged()
                }
            } catch {
                DispatchQueue.main.async {
                    isWorking = false
                    errorMessage = error.localizedDescription
                }
            }
        }
    }
}
