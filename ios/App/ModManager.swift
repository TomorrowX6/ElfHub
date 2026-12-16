import Foundation

struct ModBackupEntry: Identifiable, Hashable {
    let relativePath: String
    let backupURL: URL
    let sizeBytes: Int64

    var id: String { relativePath }
}

struct ModStateSnapshot {
    let hasChinesePatch: Bool
    let backedUpFiles: [ModBackupEntry]
    let addedFiles: [String]

    var canRestore: Bool {
        !backedUpFiles.isEmpty || !addedFiles.isEmpty
    }
}

enum ModManagerError: LocalizedError {
    case gameNotInstalled
    case emptyPatchArchive
    case passwordRequired
    case failed(String)

    var errorDescription: String? {
        switch self {
        case .gameNotInstalled: return hubText("mod.error_not_installed")
        case .emptyPatchArchive: return hubText("mod.error_empty_archive")
        case .passwordRequired: return hubText("error.archive_password_required")
        case .failed(let msg): return msg
        }
    }
}

enum ModManager {
    private static let backupDirName = ".elfhub_backup"
    private static let addedManifestName = ".added_files.txt"
    private static let payloadSubdirs: Set<String> = [
        "data", "mes", "layer", "music", "voice", "effect", "cg", "bgm", "se", "script", "patch", "rmt", "elfimage"
    ]
    private static let docOnlyExts: Set<String> = ["txt", "md", "html", "htm", "url", "rtf", "nfo", "pdf", "lnk"]

    static func backupDir(in gameRoot: URL) -> URL {
        gameRoot.appendingPathComponent(backupDirName, isDirectory: true)
    }

    static func inspect(gameRoot: URL) -> ModStateSnapshot {
        let bdir = backupDir(in: gameRoot)
        let fm = FileManager.default
        var backups: [ModBackupEntry] = []

        if let enumerator = fm.enumerator(
            at: bdir,
            includingPropertiesForKeys: [.isRegularFileKey, .fileSizeKey],
            options: []
        ) {
            let base = bdir.standardizedFileURL.path
            for case let fileURL as URL in enumerator {
                if fileURL.lastPathComponent == addedManifestName || fileURL.lastPathComponent == "\(addedManifestName).tmp" {
                    continue
                }
                guard let vals = try? fileURL.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey]),
                      vals.isRegularFile == true else { continue }
                let std = fileURL.standardizedFileURL.path
                guard std.hasPrefix(base) else { continue }
                var rel = String(std.dropFirst(base.count))
                while rel.hasPrefix("/") { rel.removeFirst() }
                if !rel.isEmpty {
                    backups.append(ModBackupEntry(
                        relativePath: rel,
                        backupURL: fileURL,
                        sizeBytes: Int64(vals.fileSize ?? 0)
                    ))
                }
            }
        }
        backups.sort { $0.relativePath < $1.relativePath }
        let added = readAddedManifest(in: bdir)
        let hasCN = ElfCatalog.hasChinesePatch(in: gameRoot)
        return ModStateSnapshot(hasChinesePatch: hasCN, backedUpFiles: backups, addedFiles: added)
    }

    @discardableResult
    static func applyPatchArchive(
        _ archiveURL: URL,
        to gameRoot: URL,
        password: String? = nil,
        cancellation: LocalImportCancellation = LocalImportCancellation(),
        onProgress: @escaping (Int64, String) -> Void = { _, _ in }
    ) throws -> Int {
        let granted = archiveURL.startAccessingSecurityScopedResource()
        defer { if granted { archiveURL.stopAccessingSecurityScopedResource() } }

        let fm = FileManager.default
        let staging = HubPaths.tempDir.appendingPathComponent("mod_\(UUID().uuidString)", isDirectory: true)
        try fm.createDirectory(at: staging, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: staging) }

        do {
            _ = try LocalGameImporter.extractArchive(
                archiveURL,
                to: staging,
                password: password,
                cancellation: cancellation,
                onProgress: onProgress
            )
        } catch LocalImportError.passwordRequired {
            throw ModManagerError.passwordRequired
        }

        let payloadRoot = resolvePatchRoot(in: staging)
        let filesToApply = collectRegularFiles(in: payloadRoot)
        let meaningful = filesToApply.filter { !docOnlyExts.contains(($0.rel as NSString).pathExtension.lowercased()) }
        guard !meaningful.isEmpty else {
            throw ModManagerError.emptyPatchArchive
        }

        // Check available free space before modifying the game directory.
        let requiredBytes = filesToApply.reduce(Int64(0)) { acc, item in
            let newSize = (try? fm.attributesOfItem(atPath: item.url.path)[.size] as? NSNumber)?.int64Value ?? 0
            let dest = gameRoot.appendingPathComponent(item.rel)
            let origSize = fm.fileExists(atPath: dest.path)
                ? ((try? fm.attributesOfItem(atPath: dest.path)[.size] as? NSNumber)?.int64Value ?? 0)
                : 0
            return acc + newSize + origSize
        }
        let freeBytes = HubPaths.freeDiskBytes(at: gameRoot)
        if freeBytes > 0 && requiredBytes + 64 * 1024 * 1024 > freeBytes {
            throw LocalImportError.insufficientSpace
        }

        let bdir = backupDir(in: gameRoot)
        let bdirExistedBefore = fm.fileExists(atPath: bdir.path)
        try fm.createDirectory(at: bdir, withIntermediateDirectories: true)

        let existingAdded = readAddedManifest(in: bdir)
        var addedByLower: [String: String] = [:]
        for rel in existingAdded {
            addedByLower[rel.lowercased()] = rel
        }

        let rollbackDir = HubPaths.tempDir.appendingPathComponent("mod_rb_\(UUID().uuidString)", isDirectory: true)
        try fm.createDirectory(at: rollbackDir, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: rollbackDir) }

        var newlyBackedUp: [(dest: URL, backupURL: URL)] = []
        var overwrittenSnapshots: [(dest: URL, snapshotURL: URL)] = []
        var newlyCreatedFiles: [URL] = []
        var applied = 0

        do {
            for item in filesToApply {
                if cancellation.isCancelled {
                    throw LocalImportError.cancelled
                }
                let rel = item.rel
                if rel.hasPrefix(".") || rel.hasPrefix("__MACOSX/") { continue }
                let lowerKey = rel.lowercased()
                let dest = gameRoot.appendingPathComponent(rel)
                let backupTarget = bdir.appendingPathComponent(rel)

                if fm.fileExists(atPath: dest.path) {
                    // Backup original once (never overwrite an existing pristine backup).
                    if !fm.fileExists(atPath: backupTarget.path) && addedByLower[lowerKey] == nil {
                        try fm.createDirectory(at: backupTarget.deletingLastPathComponent(), withIntermediateDirectories: true)
                        try fm.copyItem(at: dest, to: backupTarget)
                        newlyBackedUp.append((dest, backupTarget))
                    } else {
                        let snapURL = rollbackDir.appendingPathComponent("\(overwrittenSnapshots.count)_\(dest.lastPathComponent)")
                        try fm.copyItem(at: dest, to: snapURL)
                        overwrittenSnapshots.append((dest, snapURL))
                    }
                    try fm.removeItem(at: dest)
                } else {
                    addedByLower[lowerKey] = rel
                    newlyCreatedFiles.append(dest)
                }

                try fm.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
                try fm.copyItem(at: item.url, to: dest)
                applied += 1
            }

            try writeAddedManifest(Array(addedByLower.values).sorted(), to: bdir)
            return applied
        } catch {
            // Rollback partial patch application cleanly.
            for created in newlyCreatedFiles.reversed() {
                try? fm.removeItem(at: created)
            }
            for snap in overwrittenSnapshots.reversed() {
                try? fm.removeItem(at: snap.dest)
                try? fm.moveItem(at: snap.snapshotURL, to: snap.dest)
            }
            for item in newlyBackedUp.reversed() {
                try? fm.removeItem(at: item.dest)
                try? fm.moveItem(at: item.backupURL, to: item.dest)
            }
            if !bdirExistedBefore {
                try? fm.removeItem(at: bdir)
            } else {
                try? writeAddedManifest(existingAdded, to: bdir)
            }
            throw error
        }
    }

    static func restoreBackup(in gameRoot: URL) throws -> Int {
        let fm = FileManager.default
        let bdir = backupDir(in: gameRoot)
        let snapshot = inspect(gameRoot: gameRoot)
        var restored = 0

        // Remove newly added patch files
        for rel in snapshot.addedFiles {
            let target = gameRoot.appendingPathComponent(rel)
            if fm.fileExists(atPath: target.path) {
                try? fm.removeItem(at: target)
                restored += 1
            }
        }

        // Restore backed-up original files
        for item in snapshot.backedUpFiles {
            let dest = gameRoot.appendingPathComponent(item.relativePath)
            try fm.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
            if fm.fileExists(atPath: dest.path) {
                try fm.removeItem(at: dest)
            }
            try fm.moveItem(at: item.backupURL, to: dest)
            restored += 1
        }

        try? fm.removeItem(at: bdir)
        return restored
    }

    private static func resolvePatchRoot(in dir: URL) -> URL {
        let fm = FileManager.default
        var current = dir
        for _ in 0..<4 {
            guard let names = try? fm.contentsOfDirectory(atPath: current.path) else { break }
            let visible = names.filter { !$0.hasPrefix(".") && $0 != "__MACOSX" }
            if visible.count == 1 {
                let only = visible[0]
                let child = current.appendingPathComponent(only)
                var isDir: ObjCBool = false
                if fm.fileExists(atPath: child.path, isDirectory: &isDir), isDir.boolValue,
                   !payloadSubdirs.contains(only.lowercased()) {
                    current = child
                    continue
                }
            }
            break
        }
        return current
    }

    private static func collectRegularFiles(in root: URL) -> [(rel: String, url: URL)] {
        let fm = FileManager.default
        guard let enumerator = fm.enumerator(
            at: root,
            includingPropertiesForKeys: [.isRegularFileKey],
            options: []
        ) else { return [] }
        let base = root.standardizedFileURL.path
        var out: [(String, URL)] = []
        for case let fileURL as URL in enumerator {
            guard let vals = try? fileURL.resourceValues(forKeys: [.isRegularFileKey]),
                  vals.isRegularFile == true else { continue }
            let std = fileURL.standardizedFileURL.path
            guard std.hasPrefix(base) else { continue }
            var rel = String(std.dropFirst(base.count))
            while rel.hasPrefix("/") { rel.removeFirst() }
            if !rel.isEmpty { out.append((rel, fileURL)) }
        }
        return out
    }

    private static func readAddedManifest(in bdir: URL) -> [String] {
        let url = bdir.appendingPathComponent(addedManifestName)
        guard let text = try? String(contentsOf: url, encoding: .utf8) else { return [] }
        return text
            .components(separatedBy: .newlines)
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { line in
                !line.isEmpty &&
                !line.hasPrefix("/") &&
                !line.contains("\\") &&
                !line.split(separator: "/").contains("..")
            }
    }

    private static func writeAddedManifest(_ lines: [String], to bdir: URL) throws {
        let url = bdir.appendingPathComponent(addedManifestName)
        let content = lines.joined(separator: "\n") + (lines.isEmpty ? "" : "\n")
        try content.write(to: url, atomically: true, encoding: .utf8)
    }
}
