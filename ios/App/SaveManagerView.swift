import SwiftUI
import UniformTypeIdentifiers

struct SaveManagerView: View {
    let record: InstalledGameRecord

    @State private var files: [SaveFileItem] = []
    @State private var backups: [SaveBackupItem] = []
    @State private var isWorking = false
    @State private var importingZip = false
    @State private var shareURL: URL?
    @State private var showClearConfirm = false
    @State private var statusMessage: String?
    @State private var errorMessage: String?

    var body: some View {
        List {
            Section(hubText("saves.section_actions")) {
                Button {
                    createBackup()
                } label: {
                    Label(hubText("saves.create_backup"), systemImage: "archivebox")
                }
                .disabled(files.isEmpty || isWorking)

                Button {
                    exportSaves()
                } label: {
                    Label(hubText("saves.export_zip"), systemImage: "square.and.arrow.up")
                }
                .disabled(files.isEmpty || isWorking)

                Button {
                    importingZip = true
                } label: {
                    Label(hubText("saves.import_zip"), systemImage: "square.and.arrow.down")
                }
                .disabled(isWorking)

                if WebDavSync.loadConfig().isActive {
                    Button {
                        syncWebDav()
                    } label: {
                        HStack {
                            Label(hubText("saves.webdav_sync"), systemImage: "arrow.triangle.2.circlepath.icloud")
                            Spacer()
                            if isWorking { ProgressView() }
                        }
                    }
                    .disabled(isWorking)
                }

                if !files.isEmpty {
                    Button(role: .destructive) {
                        showClearConfirm = true
                    } label: {
                        Label(hubText("saves.clear_all"), systemImage: "trash")
                    }
                    .disabled(isWorking)
                }
            }

            if let statusMessage {
                Section {
                    Text(statusMessage)
                        .font(.footnote)
                        .foregroundColor(HubTheme.success)
                }
            }

            Section(hubText("saves.section_files")) {
                if files.isEmpty {
                    Text(hubText("saves.empty"))
                        .foregroundColor(HubTheme.secondary)
                } else {
                    ForEach(files) { item in
                        HStack {
                            VStack(alignment: .leading, spacing: 3) {
                                Text(item.relativePath).font(.subheadline)
                                Text("\(HubPaths.formatBytes(item.sizeBytes)) · \(DateFormatter.localizedString(from: item.modified, dateStyle: .short, timeStyle: .short))")
                                    .font(.caption)
                                    .foregroundColor(HubTheme.secondary)
                            }
                            Spacer()
                        }
                    }
                    .onDelete { offsets in
                        for idx in offsets {
                            try? SaveManager.deleteFile(files[idx])
                        }
                        reload()
                    }
                }
            }

            Section(hubText("saves.section_backups")) {
                if backups.isEmpty {
                    Text(hubText("saves.no_backups"))
                        .foregroundColor(HubTheme.secondary)
                } else {
                    ForEach(backups) { backup in
                        HStack {
                            VStack(alignment: .leading, spacing: 3) {
                                Text(backup.name).font(.subheadline)
                                Text("\(HubPaths.formatBytes(backup.sizeBytes)) · \(DateFormatter.localizedString(from: backup.created, dateStyle: .short, timeStyle: .short))")
                                    .font(.caption)
                                    .foregroundColor(HubTheme.secondary)
                            }
                            Spacer()
                            Button(hubText("saves.restore")) {
                                restoreBackup(backup)
                            }
                            .buttonStyle(.bordered)
                            .disabled(isWorking)
                        }
                    }
                    .onDelete { offsets in
                        for idx in offsets {
                            try? SaveManager.deleteBackup(backups[idx])
                        }
                        reload()
                    }
                }
            }
        }
        .navigationTitle(hubText("saves.title"))
        .onAppear { reload() }
        .fileImporter(isPresented: $importingZip, allowedContentTypes: [.zip]) { result in
            switch result {
            case .success(let url):
                importZip(url)
            case .failure(let err):
                errorMessage = err.localizedDescription
            }
        }
        .sheet(isPresented: Binding(get: { shareURL != nil }, set: { if !$0 { shareURL = nil } })) {
            if let shareURL {
                ActivityShareSheet(items: [shareURL])
            }
        }
        .alert(hubText("saves.clear_confirm_title"), isPresented: $showClearConfirm) {
            Button(hubText("common.cancel"), role: .cancel) {}
            Button(hubText("saves.clear_all"), role: .destructive) {
                do {
                    try SaveManager.clearAllSaves(for: record.id)
                    statusMessage = hubText("saves.cleared")
                    reload()
                } catch {
                    errorMessage = error.localizedDescription
                }
            }
        } message: {
            Text(hubText("saves.clear_confirm_msg"))
        }
        .alert(hubText("common.error"), isPresented: Binding(get: { errorMessage != nil }, set: { if !$0 { errorMessage = nil } })) {
            Button(hubText("common.ok"), role: .cancel) {}
        } message: {
            Text(errorMessage ?? "")
        }
    }

    private func reload() {
        files = SaveManager.listSaveFiles(for: record.id)
        backups = SaveManager.listBackups(for: record.id)
    }

    private func createBackup() {
        do {
            _ = try SaveManager.createBackup(for: record.id)
            statusMessage = hubText("saves.backup_created")
            reload()
        } catch {
            errorMessage = error.localizedDescription
        }
    }

    private func exportSaves() {
        do {
            shareURL = try SaveManager.exportZip(for: record.id)
        } catch {
            errorMessage = error.localizedDescription
        }
    }

    private func importZip(_ url: URL) {
        isWorking = true
        let gameID = record.id
        DispatchQueue.global(qos: .userInitiated).async {
            do {
                let count = try SaveManager.importZip(url, for: gameID)
                DispatchQueue.main.async {
                    isWorking = false
                    statusMessage = hubText("saves.imported_count", count)
                    reload()
                }
            } catch {
                DispatchQueue.main.async {
                    isWorking = false
                    errorMessage = error.localizedDescription
                }
            }
        }
    }

    private func restoreBackup(_ backup: SaveBackupItem) {
        isWorking = true
        let gameID = record.id
        DispatchQueue.global(qos: .userInitiated).async {
            do {
                let count = try SaveManager.importZip(backup.url, for: gameID, createSafetyBackup: false)
                DispatchQueue.main.async {
                    isWorking = false
                    statusMessage = hubText("saves.restored_count", count)
                    reload()
                }
            } catch {
                DispatchQueue.main.async {
                    isWorking = false
                    errorMessage = error.localizedDescription
                }
            }
        }
    }

    private func syncWebDav() {
        isWorking = true
        let gameID = record.id
        Task {
            do {
                let summary = try await WebDavSync.syncGame(gameID: gameID)
                await MainActor.run {
                    isWorking = false
                    statusMessage = hubText("webdav.sync_done", summary.pulled, summary.pushed, summary.conflicts)
                    reload()
                }
            } catch {
                await MainActor.run {
                    isWorking = false
                    errorMessage = error.localizedDescription
                }
            }
        }
    }
}
