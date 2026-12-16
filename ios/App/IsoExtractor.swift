import Foundation

enum IsoExtractError: LocalizedError {
    case invalidImage
    case cancelled
    case noSpace

    var errorDescription: String? {
        switch self {
        case .invalidImage: return hubText("error.iso_invalid")
        case .cancelled: return hubText("error.import_cancelled")
        case .noSpace: return hubText("error.insufficient_storage")
        }
    }
}

enum IsoExtractor {
    struct Layout {
        let stride: Int
        let offset: Int
    }

    struct Extent {
        let lba: Int64
        let size: Int64
    }

    struct Descriptor {
        let layout: Layout
        let root: Extent
        let joliet: Bool
    }

    struct Entry {
        let name: String
        let isDirectory: Bool
        var extents: [Extent]
        var multiExtent: Bool
    }

    private static let layouts: [Layout] = [
        Layout(stride: 2048, offset: 0),
        Layout(stride: 2352, offset: 16),
        Layout(stride: 2352, offset: 24),
        Layout(stride: 2448, offset: 16),
        Layout(stride: 2448, offset: 24)
    ]

    private static func read(_ file: FileHandle, offset: Int64, count: Int) throws -> Data {
        guard offset >= 0, count >= 0 else { throw IsoExtractError.invalidImage }
        try file.seek(toOffset: UInt64(offset))
        let data = try file.read(upToCount: count) ?? Data()
        guard data.count == count else { throw IsoExtractError.invalidImage }
        return data
    }

    private static func le32(_ data: Data, _ offset: Int) -> Int64 {
        (0..<4).reduce(Int64(0)) { $0 | (Int64(data[offset + $1]) << ($1 * 8)) }
    }

    static func descriptor(_ file: FileHandle) throws -> Descriptor? {
        let cd001 = Data("CD001".utf8)
        for layout in layouts {
            guard let header = try? read(file, offset: Int64(16 * layout.stride + layout.offset), count: 7),
                  header.subdata(in: 1..<6) == cd001 else {
                continue
            }
            var primary: Extent?
            var joliet: Extent?
            for sector in 16...64 {
                guard let data = try? read(file, offset: Int64(sector * layout.stride + layout.offset), count: 2048) else {
                    break
                }
                guard data.subdata(in: 1..<6) == cd001 else { break }
                if data[0] == 255 { break }
                if data[0] == 1 {
                    primary = Extent(lba: le32(data, 158), size: le32(data, 166))
                } else if data[0] == 2 && data[88] == 0x25 && data[89] == 0x2F && [0x40, 0x43, 0x45].contains(data[90]) {
                    joliet = Extent(lba: le32(data, 158), size: le32(data, 166))
                }
            }
            if let root = joliet ?? primary, root.size > 0 {
                return Descriptor(layout: layout, root: root, joliet: joliet != nil)
            }
        }
        return nil
    }

    static func isDiscImage(_ source: URL) -> Bool {
        guard let file = try? FileHandle(forReadingFrom: source) else { return false }
        defer { try? file.close() }
        return (try? descriptor(file)) != nil
    }

    private static func directoryBytes(_ file: FileHandle, _ layout: Layout, _ extent: Extent) throws -> Data {
        var data = Data()
        var remaining = min(extent.size, 32 * 1024 * 1024)
        var lba = extent.lba
        while remaining > 0 {
            let count = Int(min(remaining, 2048))
            data.append(try read(file, offset: lba * Int64(layout.stride) + Int64(layout.offset), count: count))
            remaining -= Int64(count)
            lba += 1
        }
        return data
    }

    private static func parseEntries(_ data: Data, joliet: Bool) throws -> [Entry] {
        var result: [Entry] = []
        var pos = 0
        while pos + 33 <= data.count {
            let length = Int(data[pos])
            if length == 0 {
                pos = (pos / 2048 + 1) * 2048
                continue
            }
            guard length >= 33, pos + length <= data.count else { throw IsoExtractError.invalidImage }
            let idLen = Int(data[pos + 32])
            guard pos + 33 + idLen <= pos + length else { throw IsoExtractError.invalidImage }
            let id = data.subdata(in: (pos + 33)..<(pos + 33 + idLen))
            defer { pos += length }

            if id.isEmpty || (id.count == 1 && (id[0] == 0 || id[0] == 1)) { continue }
            var name: String
            if joliet {
                name = String(data: id, encoding: .utf16BigEndian) ?? ""
            } else {
                name = CjkTextCodec.decodeBestCjkText(id, preferGbkOnTie: false)
            }
            while name.hasSuffix("\0") { name.removeLast() }
            if let semi = name.lastIndex(of: ";"), semi != name.startIndex,
               name[name.index(after: semi)...].allSatisfy({ $0 >= "0" && $0 <= "9" }) {
                name = String(name[..<semi])
            }
            if !joliet {
                while name.count > 1 && name.hasSuffix(".") {
                    name.removeLast()
                }
            }
            if name.isEmpty || name == "." || name == ".." || name.contains("/") || name.contains("\\") || name.contains("\0") {
                continue
            }
            let flags = data[pos + 25]
            let isDir = (flags & 2) != 0
            let multi = (flags & 128) != 0
            let extent = Extent(lba: le32(data, pos + 2), size: le32(data, pos + 10))
            if !isDir, let last = result.last, !last.isDirectory, last.multiExtent, last.name == name {
                result[result.count - 1].extents.append(extent)
                result[result.count - 1].multiExtent = multi
            } else {
                result.append(Entry(name: name, isDirectory: isDir, extents: [extent], multiExtent: multi))
            }
        }
        return result
    }

    @discardableResult
    static func extract(
        _ source: URL,
        to destination: URL,
        isCancelled: () -> Bool = { false },
        onProgress: (Int64, Int64, String) -> Void = { _, _, _ in }
    ) throws -> Int {
        let file = try FileHandle(forReadingFrom: source)
        defer { try? file.close() }
        guard let desc = try descriptor(file) else { throw IsoExtractError.invalidImage }

        let fm = FileManager.default
        try fm.createDirectory(at: destination, withIntermediateDirectories: true)

        var queue: [(String, Extent)] = [("", desc.root)]
        var visited = Set<Int64>()
        var filesToWrite: [(rel: String, dest: URL, extents: [Extent], size: Int64)] = []
        var totalBytes: Int64 = 0
        var idx = 0

        while idx < queue.count {
            if isCancelled() { throw IsoExtractError.cancelled }
            let (prefix, extent) = queue[idx]
            idx += 1
            guard visited.insert(extent.lba).inserted else { throw IsoExtractError.invalidImage }
            let dirData = try directoryBytes(file, desc.layout, extent)
            for entry in try parseEntries(dirData, joliet: desc.joliet) {
                let rel = prefix.isEmpty ? entry.name : "\(prefix)/\(entry.name)"
                let target = destination.appendingPathComponent(rel)
                if entry.isDirectory {
                    try fm.createDirectory(at: target, withIntermediateDirectories: true)
                    if let first = entry.extents.first, first.lba > 0 && first.size > 0 {
                        queue.append((rel, first))
                    }
                } else {
                    let size = entry.extents.reduce(Int64(0)) { $0 + max(0, $1.size) }
                    totalBytes += size
                    filesToWrite.append((rel, target, entry.extents, size))
                }
            }
        }

        let freeBytes = HubPaths.freeDiskBytes(at: destination)
        if freeBytes > 0 && totalBytes + 64 * 1024 * 1024 > freeBytes {
            throw IsoExtractError.noSpace
        }

        var doneBytes: Int64 = 0
        var lastProgressBytes: Int64 = 0
        var lastProgressTime = CFAbsoluteTimeGetCurrent()
        let chunkSectors = 64 // 128 KB logical chunks
        for item in filesToWrite {
            if isCancelled() { throw IsoExtractError.cancelled }
            try fm.createDirectory(at: item.dest.deletingLastPathComponent(), withIntermediateDirectories: true)
            fm.createFile(atPath: item.dest.path, contents: nil)
            let outHandle = try FileHandle(forWritingTo: item.dest)
            defer { try? outHandle.close() }

            for extent in item.extents {
                var remaining = extent.size
                var lba = extent.lba
                while remaining > 0 {
                    if isCancelled() { throw IsoExtractError.cancelled }
                    try autoreleasepool {
                        if desc.layout.stride == 2048 && desc.layout.offset == 0 {
                            let count = Int(min(remaining, Int64(chunkSectors * 2048)))
                            let data = try read(file, offset: lba * 2048, count: count)
                            try outHandle.write(contentsOf: data)
                            remaining -= Int64(count)
                            doneBytes += Int64(count)
                            lba += Int64((count + 2047) / 2048)
                        } else {
                            let sectorsToRead = Int(min(Int64(chunkSectors), (remaining + 2047) / 2048))
                            let batchLogical = Int(min(remaining, Int64(sectorsToRead * 2048)))
                            let lastTake = batchLogical - (sectorsToRead - 1) * 2048
                            let rawBytes = (sectorsToRead - 1) * desc.layout.stride + desc.layout.offset + lastTake
                            let rawBlock = try read(file, offset: lba * Int64(desc.layout.stride), count: rawBytes)
                            var outChunk = Data(capacity: batchLogical)
                            rawBlock.withUnsafeBytes { ptr in
                                guard let base = ptr.baseAddress else { return }
                                var leftInBatch = batchLogical
                                for s in 0..<sectorsToRead {
                                    let take = min(leftInBatch, 2048)
                                    if take <= 0 { break }
                                    let secOff = s * desc.layout.stride + desc.layout.offset
                                    outChunk.append(base.advanced(by: secOff).assumingMemoryBound(to: UInt8.self), count: take)
                                    leftInBatch -= take
                                }
                            }
                            try outHandle.write(contentsOf: outChunk)
                            remaining -= Int64(batchLogical)
                            doneBytes += Int64(batchLogical)
                            lba += Int64(sectorsToRead)
                        }
                    }
                    let now = CFAbsoluteTimeGetCurrent()
                    if doneBytes - lastProgressBytes >= 512 * 1024 || now - lastProgressTime >= 0.15 {
                        lastProgressBytes = doneBytes
                        lastProgressTime = now
                        onProgress(doneBytes, totalBytes, item.rel)
                    }
                }
            }
        }
        onProgress(doneBytes, totalBytes, filesToWrite.last?.rel ?? "")

        return filesToWrite.count
    }
}
