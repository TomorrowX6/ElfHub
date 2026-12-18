import Foundation

enum SaveZip {
    struct Entry {
        var name: String
        var data: Data
        var modified: Date = Date()
    }

    enum Failure: LocalizedError {
        case invalidArchive
        case unsupportedArchive

        var errorDescription: String? {
            switch self {
            case .invalidArchive: return hubText("error.zip_corrupt")
            case .unsupportedArchive: return hubText("error.zip_unsupported")
            }
        }
    }

    static let maxEntryDecompressedBytes = 256 * 1024 * 1024
    static let maxTotalDecompressedBytes = 512 * 1024 * 1024
    private static let inflateChunkSize = 64 * 1024
    private static let gregorian = Calendar(identifier: .gregorian)

    private static func crc(_ data: Data) -> UInt32 {
        data.withUnsafeBytes {
            UInt32(crc32(0, $0.bindMemory(to: Bytef.self).baseAddress, uInt(data.count)))
        }
    }

    private static func transform(
        _ data: Data,
        expectedSize: Int? = nil,
        maxOutputBytes: Int = maxEntryDecompressedBytes
    ) throws -> Data {
        var stream = z_stream()
        if let expectedSize {
            let limit = min(expectedSize, min(maxOutputBytes, maxEntryDecompressedBytes))
            guard expectedSize >= 0, limit >= 0, data.count <= Int(UInt32.max) else {
                throw Failure.invalidArchive
            }
            let status = inflateInit2_(&stream, -MAX_WBITS, ZLIB_VERSION, Int32(MemoryLayout<z_stream>.size))
            guard status == Z_OK else { throw Failure.invalidArchive }
            defer { inflateEnd(&stream) }

            var chunk = [Bytef](repeating: 0, count: inflateChunkSize)
            var output = Data()
            try data.withUnsafeBytes { input in
                stream.next_in = UnsafeMutablePointer(mutating: input.bindMemory(to: Bytef.self).baseAddress)
                stream.avail_in = uInt(data.count)

                var result: Int32 = Z_OK
                while result != Z_STREAM_END {
                    let produced: Int = chunk.withUnsafeMutableBufferPointer { dst in
                        stream.next_out = dst.baseAddress
                        stream.avail_out = uInt(inflateChunkSize)
                        result = inflate(&stream, Z_NO_FLUSH)
                        return inflateChunkSize - Int(stream.avail_out)
                    }
                    if produced > 0 {
                        guard produced <= limit - output.count else {
                            throw Failure.invalidArchive
                        }
                        chunk.withUnsafeBytes { rawBuf in
                            if let base = rawBuf.baseAddress {
                                output.append(base.assumingMemoryBound(to: UInt8.self), count: produced)
                            }
                        }
                    }
                    if result == Z_STREAM_END {
                        break
                    }
                    if result != Z_OK {
                        throw Failure.invalidArchive
                    }
                    if produced == 0 && stream.avail_in == 0 {
                        throw Failure.invalidArchive
                    }
                }
            }
            guard stream.total_in == uLong(data.count), output.count == expectedSize else {
                throw Failure.invalidArchive
            }
            return output
        }

        let status = deflateInit2_(
            &stream,
            Z_DEFAULT_COMPRESSION,
            Z_DEFLATED,
            -MAX_WBITS,
            8,
            Z_DEFAULT_STRATEGY,
            ZLIB_VERSION,
            Int32(MemoryLayout<z_stream>.size)
        )
        guard status == Z_OK else { throw Failure.invalidArchive }
        defer { deflateEnd(&stream) }

        var output = Data(count: max(1, Int(deflateBound(&stream, uLong(data.count)))))
        let capacity = output.count
        let result = data.withUnsafeBytes { input in
            output.withUnsafeMutableBytes { target -> Int32 in
                stream.next_in = UnsafeMutablePointer(mutating: input.bindMemory(to: Bytef.self).baseAddress)
                stream.avail_in = uInt(data.count)
                stream.next_out = target.bindMemory(to: Bytef.self).baseAddress
                stream.avail_out = uInt(capacity)
                return deflate(&stream, Z_FINISH)
            }
        }
        guard result == Z_STREAM_END, stream.total_in == uLong(data.count) else {
            throw Failure.invalidArchive
        }
        output.count = Int(stream.total_out)
        return output
    }

    private static func dos(_ date: Date) -> (UInt16, UInt16) {
        let c = gregorian.dateComponents([.year, .month, .day, .hour, .minute, .second], from: date)
        let hour = UInt16(max(0, min(23, c.hour ?? 0)))
        let minute = UInt16(max(0, min(59, c.minute ?? 0)))
        let secondHalf = UInt16(max(0, min(59, c.second ?? 0)) / 2)
        let time: UInt16 = (hour << 11) | (minute << 5) | secondHalf
        let year = UInt16(min(2107, max(1980, c.year ?? 2024)) - 1980)
        let month = UInt16(max(1, min(12, c.month ?? 1)))
        let day = UInt16(max(1, min(31, c.day ?? 1)))
        let dosDate: UInt16 = (year << 9) | (month << 5) | day
        return (time, dosDate)
    }

    static func write(_ entries: [Entry], to url: URL) throws {
        var out = Data()
        var central = Data()
        guard entries.count < 65535 else { throw Failure.unsupportedArchive }

        var totalUncompressed = 0
        for entry in entries {
            guard entry.data.count <= maxEntryDecompressedBytes,
                  entry.data.count <= maxTotalDecompressedBytes - totalUncompressed else {
                throw Failure.unsupportedArchive
            }
            totalUncompressed += entry.data.count
        }

        for entry in entries {
            let name = Data(entry.name.utf8)
            let packed = try transform(entry.data)
            guard name.count <= 65535, entry.data.count < Int(UInt32.max),
                  packed.count < Int(UInt32.max), out.count < Int(UInt32.max) else {
                throw Failure.unsupportedArchive
            }
            let offset = out.count
            let checksum = crc(entry.data)
            let (time, date) = dos(entry.modified)

            out.put32(0x04034B50); out.put16(20); out.put16(0x0800); out.put16(8)
            out.put16(time); out.put16(date); out.put32(checksum)
            out.put32(UInt32(packed.count)); out.put32(UInt32(entry.data.count))
            out.put16(UInt16(name.count)); out.put16(0)
            out.append(name); out.append(packed)

            central.put32(0x02014B50); central.put16(20); central.put16(20); central.put16(0x0800); central.put16(8)
            central.put16(time); central.put16(date); central.put32(checksum)
            central.put32(UInt32(packed.count)); central.put32(UInt32(entry.data.count))
            central.put16(UInt16(name.count)); central.put16(0); central.put16(0); central.put16(0)
            central.put16(0); central.put32(0); central.put32(UInt32(offset))
            central.append(name)
        }

        let centralOffset = out.count
        guard centralOffset < Int(UInt32.max), central.count < Int(UInt32.max) else {
            throw Failure.unsupportedArchive
        }
        out.append(central)
        out.put32(0x06054B50); out.put16(0); out.put16(0)
        out.put16(UInt16(entries.count)); out.put16(UInt16(entries.count))
        out.put32(UInt32(central.count)); out.put32(UInt32(centralOffset)); out.put16(0)
        try out.write(to: url, options: .atomic)
    }

    static func read(_ url: URL) throws -> [Entry] {
        if let fileSize = (try? url.resourceValues(forKeys: [.fileSizeKey]))?.fileSize,
           fileSize > maxTotalDecompressedBytes {
            throw Failure.unsupportedArchive
        }
        let bytes = try Data(contentsOf: url)
        return try read(data: bytes)
    }

    static func read(data rawBytes: Data) throws -> [Entry] {
        let bytes = rawBytes.startIndex == 0 ? rawBytes : Data(rawBytes)
        func n(_ p: Int, _ length: Int) throws -> Int {
            guard p >= 0, length <= bytes.count, p <= bytes.count - length else { throw Failure.invalidArchive }
            return (0..<length).reduce(0) { $0 | (Int(bytes[p + $1]) << ($1 * 8)) }
        }
        guard bytes.count >= 22 else { throw Failure.invalidArchive }
        guard let end = try stride(from: bytes.count - 22, through: max(0, bytes.count - 65557), by: -1).first(where: {
            try n($0, 4) == 0x06054B50 && $0 + 22 + n($0 + 20, 2) == bytes.count
        }) else { throw Failure.invalidArchive }
        guard try n(end + 4, 2) == 0, try n(end + 6, 2) == 0,
              try n(end + 8, 2) == n(end + 10, 2) else { throw Failure.unsupportedArchive }

        let count = try n(end + 10, 2)
        let centralSize = try n(end + 12, 4)
        var p = try n(end + 16, 4)
        let centralEnd = p + centralSize
        guard count < 65535, p >= 0, centralSize >= 0, centralEnd <= end else { throw Failure.invalidArchive }

        var entries: [Entry] = []
        var totalDecompressed = 0
        for _ in 0..<count {
            guard try n(p, 4) == 0x02014B50 else { throw Failure.invalidArchive }
            let flags = try n(p + 8, 2)
            let method = try n(p + 10, 2)
            guard (flags & 1) == 0, method == 0 || method == 8, try n(p + 34, 2) == 0 else {
                throw Failure.unsupportedArchive
            }
            let checksum = UInt32(try n(p + 16, 4))
            let packed = try n(p + 20, 4)
            let size = try n(p + 24, 4)
            let nameSize = try n(p + 28, 2)
            let extra = try n(p + 30, 2)
            let comment = try n(p + 32, 2)
            guard size >= 0,
                  size <= maxEntryDecompressedBytes,
                  size <= maxTotalDecompressedBytes - totalDecompressed,
                  p + 46 + nameSize + extra + comment <= centralEnd else {
                throw Failure.invalidArchive
            }

            let nameData = bytes.subdata(in: (p + 46)..<(p + 46 + nameSize))
            let name: String
            if (flags & 0x0800) != 0 {
                guard let utf8 = String(data: nameData, encoding: .utf8) else { throw Failure.invalidArchive }
                name = utf8
            } else if let utf8 = String(data: nameData, encoding: .utf8) {
                name = CjkTextCodec.repairSjisAsGbkMojibake(utf8)
            } else {
                let decoded = CjkTextCodec.repairSjisAsGbkMojibake(CjkTextCodec.decodeBestCjkText(nameData))
                guard !decoded.contains("\u{FFFD}") else { throw Failure.invalidArchive }
                name = decoded
            }

            let local = try n(p + 42, 4)
            guard try n(local, 4) == 0x04034B50, try n(local + 8, 2) == method else {
                throw Failure.invalidArchive
            }
            let start = try local + 30 + n(local + 26, 2) + n(local + 28, 2)
            guard start <= bytes.count, packed <= bytes.count - start else { throw Failure.invalidArchive }
            let compressed = bytes.subdata(in: start..<(start + packed))
            let entryLimit = min(maxEntryDecompressedBytes, maxTotalDecompressedBytes - totalDecompressed)
            let data: Data
            if method == 0 {
                guard compressed.count == size, compressed.count <= entryLimit else {
                    throw Failure.invalidArchive
                }
                data = compressed
            } else {
                data = try transform(compressed, expectedSize: size, maxOutputBytes: entryLimit)
            }
            guard data.count == size, data.count <= entryLimit, crc(data) == checksum else {
                throw Failure.invalidArchive
            }
            totalDecompressed += data.count

            let time = try n(p + 12, 2)
            let date = try n(p + 14, 2)
            let modified = gregorian.date(from: DateComponents(
                year: 1980 + (date >> 9), month: (date >> 5) & 15, day: date & 31,
                hour: time >> 11, minute: (time >> 5) & 63, second: (time & 31) * 2
            )) ?? Date(timeIntervalSince1970: 0)
            entries.append(Entry(name: name, data: data, modified: modified))
            p += 46 + nameSize + extra + comment
        }
        guard p == centralEnd else { throw Failure.invalidArchive }
        return entries
    }
}

private extension Data {
    mutating func put16(_ value: UInt16) {
        append(UInt8(value & 255))
        append(UInt8(value >> 8))
    }

    mutating func put32(_ value: UInt32) {
        put16(UInt16(value & 65535))
        put16(UInt16(value >> 16))
    }
}

struct SaveFileItem: Identifiable, Hashable {
    let relativePath: String
    let url: URL
    let sizeBytes: Int64
    let modified: Date

    var id: String { relativePath }
}

struct SaveBackupItem: Identifiable, Hashable {
    let url: URL
    let name: String
    let sizeBytes: Int64
    let created: Date

    var id: String { url.path }
}

enum SaveManager {
    private static let backupsFolderName = ".elfhub_save_backups"
    private static let webdavSyncStateName = ".webdav_sync_state.json"
    private static let preservedRootNames: Set<String> = [backupsFolderName, webdavSyncStateName]

    static func saveDir(for gameID: String) -> URL {
        let url = HubPaths.saveDir(for: gameID)
        try? FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        return url
    }

    static func backupsDir(for gameID: String) -> URL {
        let url = saveDir(for: gameID).appendingPathComponent(backupsFolderName, isDirectory: true)
        try? FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        return url
    }

    static func listSaveFiles(for gameID: String) -> [SaveFileItem] {
        let root = saveDir(for: gameID)
        let fm = FileManager.default
        guard let enumerator = fm.enumerator(
            at: root,
            includingPropertiesForKeys: [.isRegularFileKey, .fileSizeKey, .contentModificationDateKey],
            options: [.skipsHiddenFiles]
        ) else { return [] }

        let base = root.standardizedFileURL.path
        var items: [SaveFileItem] = []
        for case let fileURL as URL in enumerator {
            let std = fileURL.standardizedFileURL.path
            guard std.hasPrefix(base) else { continue }
            var rel = String(std.dropFirst(base.count))
            while rel.hasPrefix("/") { rel.removeFirst() }
            if rel.isEmpty || rel.hasPrefix(backupsFolderName) { continue }
            guard let vals = try? fileURL.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey, .contentModificationDateKey]),
                  vals.isRegularFile == true else { continue }
            items.append(SaveFileItem(
                relativePath: rel,
                url: fileURL,
                sizeBytes: Int64(vals.fileSize ?? 0),
                modified: vals.contentModificationDate ?? Date(timeIntervalSince1970: 0)
            ))
        }
        return items.sorted { $0.modified > $1.modified }
    }

    static func listBackups(for gameID: String) -> [SaveBackupItem] {
        let dir = backupsDir(for: gameID)
        let fm = FileManager.default
        guard let urls = try? fm.contentsOfDirectory(
            at: dir,
            includingPropertiesForKeys: [.fileSizeKey, .contentModificationDateKey],
            options: [.skipsHiddenFiles]
        ) else { return [] }
        return urls
            .filter { $0.pathExtension.lowercased() == "zip" }
            .compactMap { url -> SaveBackupItem? in
                let vals = try? url.resourceValues(forKeys: [.fileSizeKey, .contentModificationDateKey])
                return SaveBackupItem(
                    url: url,
                    name: url.lastPathComponent,
                    sizeBytes: Int64(vals?.fileSize ?? 0),
                    created: vals?.contentModificationDate ?? Date(timeIntervalSince1970: 0)
                )
            }
            .sorted { $0.created > $1.created }
    }

    static func exportZip(for gameID: String, to destinationURL: URL? = nil) throws -> URL {
        let files = listSaveFiles(for: gameID)
        let entries: [SaveZip.Entry] = try files.map { item in
            let data = try Data(contentsOf: item.url)
            return SaveZip.Entry(name: item.relativePath, data: data, modified: item.modified)
        }
        let target: URL
        if let destinationURL {
            target = destinationURL
        } else {
            let fmt = DateFormatter()
            fmt.dateFormat = "yyyyMMdd_HHmmss"
            let name = "ElfHub_\(HubPaths.sanitizeSlug(gameID))_saves_\(fmt.string(from: Date())).zip"
            let tmpDir = HubPaths.tempDir.appendingPathComponent("exports", isDirectory: true)
            try FileManager.default.createDirectory(at: tmpDir, withIntermediateDirectories: true)
            target = tmpDir.appendingPathComponent(name)
        }
        try SaveZip.write(entries, to: target)
        return target
    }

    @discardableResult
    static func createBackup(for gameID: String) throws -> SaveBackupItem {
        let fmt = DateFormatter()
        fmt.locale = Locale(identifier: "en_US_POSIX")
        fmt.dateFormat = "yyyyMMdd_HHmmss_SSS"
        let unique = String(UUID().uuidString.prefix(4)).lowercased()
        let name = "backup_\(fmt.string(from: Date()))_\(unique).zip"
        let dest = backupsDir(for: gameID).appendingPathComponent(name)
        _ = try exportZip(for: gameID, to: dest)
        let attrs = try? FileManager.default.attributesOfItem(atPath: dest.path)
        let sz = (attrs?[.size] as? NSNumber)?.int64Value ?? 0
        return SaveBackupItem(url: dest, name: name, sizeBytes: sz, created: Date())
    }

    static func importZip(_ zipURL: URL, for gameID: String, createSafetyBackup: Bool = true) throws -> Int {
        let granted = zipURL.startAccessingSecurityScopedResource()
        defer { if granted { zipURL.stopAccessingSecurityScopedResource() } }

        let entries = try SaveZip.read(zipURL)
        let filtered = entries.compactMap { entry -> (rel: String, entry: SaveZip.Entry)? in
            guard !entry.name.hasSuffix("/") else { return nil }
            guard let rel = CjkTextCodec.normalizeArchiveRelativePath(Data(entry.name.utf8)) else { return nil }
            if rel.hasPrefix("__MACOSX/") || rel.hasPrefix(".") || rel.contains("/.") { return nil }
            return (rel, entry)
        }
        guard !filtered.isEmpty else {
            throw SaveZip.Failure.invalidArchive
        }

        // Deduplicate entries case-insensitively for APFS safety (last entry wins).
        var indexByLower: [String: Int] = [:]
        var deduped: [(rel: String, entry: SaveZip.Entry)] = []
        deduped.reserveCapacity(filtered.count)
        for item in filtered {
            let lowerKey = item.rel.lowercased()
            if let existing = indexByLower[lowerKey] {
                deduped[existing] = item
            } else {
                indexByLower[lowerKey] = deduped.count
                deduped.append(item)
            }
        }

        if createSafetyBackup && !listSaveFiles(for: gameID).isEmpty {
            _ = try? createBackup(for: gameID)
        }

        let fm = FileManager.default
        let root = saveDir(for: gameID)
        let staging = root.appendingPathComponent(".restore_\(UUID().uuidString)", isDirectory: true)
        let oldBackup = root.appendingPathComponent(".old_saves_\(UUID().uuidString)", isDirectory: true)
        try fm.createDirectory(at: staging, withIntermediateDirectories: true)
        defer {
            try? fm.removeItem(at: staging)
            try? fm.removeItem(at: oldBackup)
        }

        for (rel, entry) in deduped {
            let dest = staging.appendingPathComponent(rel)
            try fm.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
            try entry.data.write(to: dest, options: .atomic)
            try? fm.setAttributes([.modificationDate: entry.modified], ofItemAtPath: dest.path)
        }

        // Atomically replace saveDir contents while preserving backups and WebDAV sync state.
        try fm.createDirectory(at: oldBackup, withIntermediateDirectories: true)
        let existingItems = (try? fm.contentsOfDirectory(at: root, includingPropertiesForKeys: nil, options: [])) ?? []
        var movedOldNames: [String] = []
        var movedNewNames: [String] = []

        do {
            for itemURL in existingItems {
                let name = itemURL.lastPathComponent
                if preservedRootNames.contains(name) || name.hasPrefix(".restore_") || name.hasPrefix(".old_saves_") {
                    continue
                }
                try fm.moveItem(at: itemURL, to: oldBackup.appendingPathComponent(name))
                movedOldNames.append(name)
            }

            let stagedTopItems = try fm.contentsOfDirectory(at: staging, includingPropertiesForKeys: nil, options: [])
            for itemURL in stagedTopItems {
                let name = itemURL.lastPathComponent
                let dst = root.appendingPathComponent(name)
                if fm.fileExists(atPath: dst.path) {
                    try fm.removeItem(at: dst)
                }
                try fm.moveItem(at: itemURL, to: dst)
                movedNewNames.append(name)
            }
        } catch {
            // Rollback partially installed files and restore previous saves.
            for name in movedNewNames {
                try? fm.removeItem(at: root.appendingPathComponent(name))
            }
            for name in movedOldNames {
                let src = oldBackup.appendingPathComponent(name)
                let dst = root.appendingPathComponent(name)
                if fm.fileExists(atPath: src.path) {
                    try? fm.removeItem(at: dst)
                    try? fm.moveItem(at: src, to: dst)
                }
            }
            throw error
        }

        return deduped.count
    }

    static func deleteFile(_ item: SaveFileItem) throws {
        try FileManager.default.removeItem(at: item.url)
    }

    static func deleteBackup(_ backup: SaveBackupItem) throws {
        try FileManager.default.removeItem(at: backup.url)
    }

    static func clearAllSaves(for gameID: String, keepBackups: Bool = true) throws {
        if keepBackups && !listSaveFiles(for: gameID).isEmpty {
            _ = try? createBackup(for: gameID)
        }
        let fm = FileManager.default
        for item in listSaveFiles(for: gameID) {
            try fm.removeItem(at: item.url)
        }
    }
}
