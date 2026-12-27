import Foundation
import UniformTypeIdentifiers

enum LocalImportError: LocalizedError {
    case passwordRequired
    case noGameDetected
    case insufficientSpace
    case cancelled
    case extractionFailed(String)

    var errorDescription: String? {
        switch self {
        case .passwordRequired: return hubText("error.archive_password_required")
        case .noGameDetected: return hubText("error.no_elf_game_found")
        case .insufficientSpace: return hubText("error.insufficient_storage")
        case .cancelled: return hubText("error.import_cancelled")
        case .extractionFailed(let msg): return msg
        }
    }
}

struct ImportProgress: Equatable {
    var phase: String
    var detail: String
    var bytesDone: Int64
    var bytesTotal: Int64
}

final class LocalImportCancellation {
    private let lock = NSLock()
    private var cancelled = false

    func cancel() {
        lock.lock()
        cancelled = true
        lock.unlock()
    }

    var isCancelled: Bool {
        lock.lock()
        defer { lock.unlock() }
        return cancelled
    }
}

enum LocalGameImporter {
    static let archiveExtensions: Set<String> = ["zip", "7z", "rar", "tar", "gz", "tgz", "xz", "txz", "iso", "mdf"]

    static var supportedArchiveTypes: [UTType] {
        var types: [UTType] = [.archive, .zip, .gzip, .diskImage]
        for ext in ["7z", "rar", "tar", "iso", "mdf"] {
            if let t = UTType(filenameExtension: ext) {
                types.append(t)
            }
        }
        return types
    }

    static func isArchiveOrDisc(_ url: URL) -> Bool {
        archiveExtensions.contains(url.pathExtension.lowercased())
    }

    private final class ExtractCallbackContext {
        let destRoot: URL
        let cancellation: LocalImportCancellation
        let onProgress: (Int64, String) -> Void
        var currentFileName: String = ""
        var entryError: Error?
        var lastProgressBytes: Int64 = 0
        var lastProgressTime: CFAbsoluteTime = 0

        init(destRoot: URL, cancellation: LocalImportCancellation, onProgress: @escaping (Int64, String) -> Void) {
            self.destRoot = destRoot
            self.cancellation = cancellation
            self.onProgress = onProgress
        }

        func reportProgress(_ bytes: Int64, force: Bool = false) {
            let now = CFAbsoluteTimeGetCurrent()
            if force || lastProgressTime == 0 || bytes - lastProgressBytes >= 512 * 1024 || now - lastProgressTime >= 0.15 {
                lastProgressBytes = bytes
                lastProgressTime = now
                onProgress(bytes, currentFileName)
            }
        }
    }

    private static func canonicalRealPathURL(for dir: URL) -> URL {
        if let raw = realpath(dir.path, nil) {
            defer { free(raw) }
            return URL(fileURLWithPath: String(cString: raw), isDirectory: true)
        }
        return dir.resolvingSymlinksInPath()
    }

    static func extractArchive(
        _ sourceURL: URL,
        to destinationDir: URL,
        password: String? = nil,
        cancellation: LocalImportCancellation = LocalImportCancellation(),
        onProgress: @escaping (Int64, String) -> Void = { _, _ in }
    ) throws -> Int {
        let fm = FileManager.default
        try fm.createDirectory(at: destinationDir, withIntermediateDirectories: true)
        // Use POSIX realpath() rather than URL.resolvingSymlinksInPath() (which strips /private on iOS)
        // so destination paths match ArchiveExtract.c's realpath() containment check on physical iOS devices.
        let resolvedDest = canonicalRealPathURL(for: destinationDir)

        if IsoExtractor.isDiscImage(sourceURL) {
            return try IsoExtractor.extract(
                sourceURL,
                to: resolvedDest,
                isCancelled: { cancellation.isCancelled },
                onProgress: { done, _, name in onProgress(done, name) }
            )
        }

        let fd = open(sourceURL.path, O_RDONLY)
        guard fd >= 0 else {
            throw LocalImportError.extractionFailed(String(cString: strerror(errno)))
        }
        defer { close(fd) }

        let ctx = ExtractCallbackContext(destRoot: resolvedDest, cancellation: cancellation, onProgress: onProgress)
        let opaque = Unmanaged.passUnretained(ctx).toOpaque()

        let entryCallback: ElfArchiveEntryCallback = { rawCtx, rawName, rawLen, isDir, _, outPath in
            guard let rawCtx, let rawName else { return 0 }
            let box = Unmanaged<ExtractCallbackContext>.fromOpaque(rawCtx).takeUnretainedValue()
            if box.cancellation.isCancelled { return -1 }

            let data = Data(bytes: rawName, count: rawLen)
            guard let rel = CjkTextCodec.normalizeArchiveRelativePath(data) else { return 0 }
            if rel.hasPrefix("__MACOSX/") || rel.hasSuffix("/.DS_Store") || rel == ".DS_Store" {
                return 0
            }

            let target = box.destRoot.appendingPathComponent(rel)
            if isDir != 0 {
                do {
                    try FileManager.default.createDirectory(at: target, withIntermediateDirectories: true)
                } catch {
                    box.entryError = error
                    return -1
                }
                return 0
            }

            do {
                try FileManager.default.createDirectory(at: target.deletingLastPathComponent(), withIntermediateDirectories: true)
            } catch {
                box.entryError = error
                return -1
            }

            box.currentFileName = rel
            if let outPath {
                outPath.pointee = strdup(target.path)
            }
            return 1
        }

        let progressCallback: ElfArchiveProgressCallback = { rawCtx, bytes in
            guard let rawCtx else { return 1 }
            let box = Unmanaged<ExtractCallbackContext>.fromOpaque(rawCtx).takeUnretainedValue()
            if box.cancellation.isCancelled { return 0 }
            box.reportProgress(bytes)
            return 1
        }

        var errBuf = [CChar](repeating: 0, count: 512)
        let rc = elfhub_extract_archive_fd(
            fd,
            resolvedDest.path,
            password,
            opaque,
            entryCallback,
            progressCallback,
            nil,
            &errBuf,
            errBuf.count
        )

        if let entryError = ctx.entryError {
            let nsErr = entryError as NSError
            if (nsErr.domain == NSCocoaErrorDomain && nsErr.code == NSFileWriteOutOfSpaceError) ||
               (nsErr.domain == NSPOSIXErrorDomain && nsErr.code == Int(ENOSPC)) {
                throw LocalImportError.insufficientSpace
            }
            throw LocalImportError.extractionFailed(entryError.localizedDescription)
        }
        if rc == ELFHUB_ARCHIVE_ERR_PASSWORD_REQUIRED {
            throw LocalImportError.passwordRequired
        }
        if rc == ELFHUB_ARCHIVE_ERR_NO_SPACE {
            throw LocalImportError.insufficientSpace
        }
        if rc == ELFHUB_ARCHIVE_ERR_CANCELLED {
            throw LocalImportError.cancelled
        }
        if rc < 0 {
            let msg = String(cString: errBuf)
            throw LocalImportError.extractionFailed(msg.isEmpty ? hubText("error.archive_extract_failed") : msg)
        }
        ctx.reportProgress(ctx.lastProgressBytes, force: true)
        return Int(rc)
    }

    static func importLocalURL(
        _ sourceURL: URL,
        preferredGameID: String? = nil,
        password: String? = nil,
        cancellation: LocalImportCancellation = LocalImportCancellation(),
        onProgress: @escaping (ImportProgress) -> Void
    ) throws -> ElfCatalogEntry {
        HubPaths.ensureBaseDirectories()
        let fm = FileManager.default

        let accessGranted = sourceURL.startAccessingSecurityScopedResource()
        defer {
            if accessGranted { sourceURL.stopAccessingSecurityScopedResource() }
        }

        let stagingRoot = HubPaths.gamesDir.appendingPathComponent(".import_\(UUID().uuidString)", isDirectory: true)
        try fm.createDirectory(at: stagingRoot, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: stagingRoot) }

        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: sourceURL.path, isDirectory: &isDir) else {
            throw LocalImportError.extractionFailed(hubText("error.source_not_found"))
        }

        let sourceName = sourceURL.lastPathComponent
        let totalSourceSize: Int64
        if isDir.boolValue {
            totalSourceSize = HubPaths.directorySize(at: sourceURL)
            let free = HubPaths.freeDiskBytes(at: HubPaths.gamesDir)
            if free > 0 && totalSourceSize + 64 * 1024 * 1024 > free {
                throw LocalImportError.insufficientSpace
            }
            onProgress(ImportProgress(phase: hubText("import.phase_copying"), detail: sourceName, bytesDone: 0, bytesTotal: totalSourceSize))
            try copyDirectoryRecursive(from: sourceURL, to: stagingRoot, totalBytes: totalSourceSize, cancellation: cancellation, onProgress: onProgress)
        } else {
            let attrs = try? fm.attributesOfItem(atPath: sourceURL.path)
            totalSourceSize = (attrs?[.size] as? NSNumber)?.int64Value ?? 0
            onProgress(ImportProgress(phase: hubText("import.phase_extracting"), detail: sourceName, bytesDone: 0, bytesTotal: totalSourceSize))
            _ = try extractArchive(sourceURL, to: stagingRoot, password: password, cancellation: cancellation) { done, file in
                onProgress(ImportProgress(phase: hubText("import.phase_extracting"), detail: file, bytesDone: done, bytesTotal: max(totalSourceSize, done)))
            }
        }

        if cancellation.isCancelled { throw LocalImportError.cancelled }

        onProgress(ImportProgress(phase: hubText("import.phase_detecting"), detail: sourceName, bytesDone: 1, bytesTotal: 1))
        guard let detected = ElfCatalog.findGameRoot(in: stagingRoot, maxDepth: 4) else {
            if ElfCatalog.containsUnsupportedAvKing(in: stagingRoot, maxDepth: 4) {
                let msg: String
                switch HubLanguage.current.resolved() {
                case .simplifiedChinese:
                    msg = "《AV之王 / AVキング》采用 Nude Maker 自研引擎，并非 AI5WIN / AI6WIN 引擎，ElfHub 暂不支持运行"
                case .japanese:
                    msg = "「AVキング」は Nude Maker 独自エンジン採用のため（AI5WIN/AI6WIN 非対応）、ElfHub では起動できません"
                default:
                    msg = "\"AV King (AVキング)\" uses Nude Maker's custom engine instead of AI5WIN/AI6WIN and is not supported by ElfHub."
                }
                throw LocalImportError.extractionFailed(msg)
            }
            throw LocalImportError.noGameDetected
        }

        let hints = [sourceName, detected.root.lastPathComponent]
        let matchedEntry: ElfCatalogEntry
        let targetSlug: String
        var customTitleToPersist: String?
        if let preferredGameID, let entry = ElfCatalog.byID[preferredGameID] {
            matchedEntry = entry
            targetSlug = entry.id
        } else if let entry = ElfCatalog.matchDirectory(detected.root, detectedEngine: detected.engine, hints: hints) {
            matchedEntry = entry
            targetSlug = entry.id
        } else {
            let cleanName = ((sourceName as NSString).deletingPathExtension.isEmpty ? sourceName : (sourceName as NSString).deletingPathExtension)
            let slug = HubPaths.customGameSlug(for: cleanName)
            matchedEntry = ElfCatalog.customEntry(id: slug, name: cleanName, engine: detected.engine)
            targetSlug = slug
            customTitleToPersist = cleanName
        }

        ElfCatalog.preserveLocalAi5Edition(in: detected.root, entry: ElfCatalog.byID[targetSlug], sourceHints: hints)
        if let customTitleToPersist {
            HubPaths.writeCustomGameMetadata(title: customTitleToPersist, in: detected.root)
        }

        let destination = HubPaths.gameContainerDir(for: targetSlug)
        let backupOld = HubPaths.gamesDir.appendingPathComponent(".replace_\(UUID().uuidString)", isDirectory: true)
        let hadExisting = fm.fileExists(atPath: destination.path)

        do {
            if hadExisting {
                try fm.moveItem(at: destination, to: backupOld)
            }
            // Move the detected game root directly into destination so nested archive wrappers are flattened cleanly.
            try fm.moveItem(at: detected.root, to: destination)
            if hadExisting {
                try? fm.removeItem(at: backupOld)
            }
        } catch {
            if hadExisting && fm.fileExists(atPath: backupOld.path) && !fm.fileExists(atPath: destination.path) {
                try? fm.moveItem(at: backupOld, to: destination)
            }
            throw error
        }

        return matchedEntry
    }

    private static func copyDirectoryRecursive(
        from src: URL,
        to dst: URL,
        totalBytes: Int64,
        cancellation: LocalImportCancellation,
        onProgress: @escaping (ImportProgress) -> Void
    ) throws {
        let fm = FileManager.default
        guard let enumerator = fm.enumerator(
            at: src,
            includingPropertiesForKeys: [.isDirectoryKey, .isRegularFileKey, .fileSizeKey],
            options: []
        ) else { return }

        let basePath = src.standardizedFileURL.path
        var doneBytes: Int64 = 0
        var lastProgressBytes: Int64 = 0
        var lastProgressTime = CFAbsoluteTimeGetCurrent()
        var lastRel = ""

        for case let itemURL as URL in enumerator {
            if cancellation.isCancelled { throw LocalImportError.cancelled }
            let stdPath = itemURL.standardizedFileURL.path
            guard stdPath.hasPrefix(basePath) else { continue }
            var rel = String(stdPath.dropFirst(basePath.count))
            while rel.hasPrefix("/") { rel.removeFirst() }
            if rel.isEmpty || rel.hasPrefix("__MACOSX/") || rel.hasSuffix(".DS_Store") { continue }

            let vals = try itemURL.resourceValues(forKeys: [.isDirectoryKey, .isRegularFileKey, .fileSizeKey])
            let target = dst.appendingPathComponent(rel)
            if vals.isDirectory == true {
                try fm.createDirectory(at: target, withIntermediateDirectories: true)
            } else if vals.isRegularFile == true {
                try fm.createDirectory(at: target.deletingLastPathComponent(), withIntermediateDirectories: true)
                if fm.fileExists(atPath: target.path) {
                    try fm.removeItem(at: target)
                }
                try fm.copyItem(at: itemURL, to: target)
                doneBytes += Int64(vals.fileSize ?? 0)
                lastRel = rel
                let now = CFAbsoluteTimeGetCurrent()
                if doneBytes - lastProgressBytes >= 512 * 1024 || now - lastProgressTime >= 0.15 {
                    lastProgressBytes = doneBytes
                    lastProgressTime = now
                    onProgress(ImportProgress(phase: hubText("import.phase_copying"), detail: rel, bytesDone: doneBytes, bytesTotal: max(totalBytes, doneBytes)))
                }
            }
        }
        onProgress(ImportProgress(phase: hubText("import.phase_copying"), detail: lastRel, bytesDone: doneBytes, bytesTotal: max(totalBytes, doneBytes)))
    }
}
