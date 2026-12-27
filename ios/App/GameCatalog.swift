import Foundation
import ImageIO
import SwiftUI
import UIKit

enum ElfEngine: String, Codable, CaseIterable, Identifiable {
    case ai5win
    case ai6win

    var id: String { rawValue }

    var displayName: String {
        switch self {
        case .ai5win: return "AI5WIN"
        case .ai6win: return "AI6WIN"
        }
    }
}

enum ElfTextEncoding: String, Codable, CaseIterable, Identifiable {
    case auto
    case cp932
    case cp936
    case utf8

    var id: String { rawValue }

    var displayName: String {
        switch self {
        case .auto: return hubText("encoding.auto")
        case .cp932: return "Shift-JIS (CP932)"
        case .cp936: return "GBK (CP936)"
        case .utf8: return "UTF-8"
        }
    }
}

struct ElfCatalogEntry: Codable, Identifiable, Hashable {
    let id: String
    let galGamesId: Int
    let titleZh: String
    let titleJa: String
    let titleEn: String
    let year: Int
    let engine: ElfEngine
    let ai5GameId: String?
    let width: Int
    let height: Int
    let coverResName: String
    let coverFile: String
    let summaryZh: String
    let tags: [String]
    let matchKeywords: [String]
    let accentHex: String
    let supports3dMap: Bool
    let defaultOnlineBytes: Int64?

    func localizedTitle(for language: HubLanguage = HubLanguage.current) -> String {
        switch language.resolved() {
        case .simplifiedChinese:
            return titleZh.isEmpty ? titleJa : titleZh
        case .japanese:
            return titleJa.isEmpty ? titleZh : titleJa
        case .english:
            if !titleEn.isEmpty { return titleEn }
            return titleJa.isEmpty ? titleZh : titleJa
        case .system:
            return titleZh.isEmpty ? titleJa : titleZh
        }
    }

    func secondaryTitle(for language: HubLanguage = HubLanguage.current) -> String {
        switch language.resolved() {
        case .simplifiedChinese:
            return titleJa == titleZh ? "" : titleJa
        case .japanese:
            return titleEn.isEmpty ? (titleZh == titleJa ? "" : titleZh) : titleEn
        case .english, .system:
            return titleZh == localizedTitle(for: language) ? titleJa : titleZh
        }
    }

    var searchTerms: [String] {
        var terms = [id, titleZh, titleJa, titleEn, engine.displayName]
        terms.append(contentsOf: tags)
        terms.append(contentsOf: matchKeywords)
        return terms.filter { !$0.isEmpty }
    }
}

enum ElfCatalog {
    static let githubURL = URL(string: "https://github.com/TomorrowX6/ElfHub")!

    static let entries: [ElfCatalogEntry] = {
        guard let url = Bundle.main.url(forResource: "catalog", withExtension: "json", subdirectory: "Catalog"),
              let data = try? Data(contentsOf: url),
              let decoded = try? JSONDecoder().decode([ElfCatalogEntry].self, from: data) else {
            return []
        }
        return decoded
    }()

    static let byID: [String: ElfCatalogEntry] = Dictionary(uniqueKeysWithValues: entries.map { ($0.id, $0) })
    static let orderIndex: [String: Int] = Dictionary(uniqueKeysWithValues: entries.enumerated().map { ($0.element.id, $0.offset) })

    private static let coverCache: NSCache<NSString, UIImage> = {
        let cache = NSCache<NSString, UIImage>()
        cache.countLimit = 48
        cache.totalCostLimit = 24 * 1024 * 1024
        return cache
    }()

    static func clearCoverCache() {
        coverCache.removeAllObjects()
    }

    static func cachedCoverImage(gameID: String) -> UIImage? {
        coverCache.object(forKey: gameID as NSString)
    }

    static func coverImage(for entry: ElfCatalogEntry) -> UIImage? {
        coverImage(gameID: entry.id)
    }

    static func coverImage(gameID: String, maxPixelDimension: CGFloat = 480) -> UIImage? {
        if let cached = cachedCoverImage(gameID: gameID) {
            return cached
        }
        guard let url = coverURL(for: gameID),
              let img = decodeCover(at: url, maxPixelDimension: maxPixelDimension) else {
            return nil
        }
        storeCoverInCache(img, for: gameID)
        return img
    }

    static func loadCoverImageAsync(gameID: String, maxPixelDimension: CGFloat = 480) async -> UIImage? {
        if let cached = cachedCoverImage(gameID: gameID) {
            return cached
        }
        guard let url = coverURL(for: gameID) else { return nil }
        return await Task.detached(priority: .userInitiated) {
            guard let img = decodeCover(at: url, maxPixelDimension: maxPixelDimension) else {
                return nil
            }
            storeCoverInCache(img, for: gameID)
            return img
        }.value
    }

    private static func coverURL(for gameID: String) -> URL? {
        Bundle.main.url(forResource: gameID, withExtension: "webp", subdirectory: "Catalog/covers")
            ?? Bundle.main.url(forResource: gameID, withExtension: "png", subdirectory: "Catalog/covers")
    }

    private static func decodeCover(at url: URL, maxPixelDimension: CGFloat) -> UIImage? {
        let sourceOpts: [CFString: Any] = [kCGImageSourceShouldCache: false]
        if let source = CGImageSourceCreateWithURL(url as CFURL, sourceOpts as CFDictionary) {
            let thumbOpts: [CFString: Any] = [
                kCGImageSourceCreateThumbnailFromImageAlways: true,
                kCGImageSourceShouldCacheImmediately: true,
                kCGImageSourceCreateThumbnailWithTransform: true,
                kCGImageSourceThumbnailMaxPixelSize: max(120, Int(maxPixelDimension))
            ]
            if let cgImg = CGImageSourceCreateThumbnailAtIndex(source, 0, thumbOpts as CFDictionary) {
                return UIImage(cgImage: cgImg)
            }
        }
        return UIImage(contentsOfFile: url.path)
    }

    private static func storeCoverInCache(_ img: UIImage, for gameID: String) {
        let pixels = Int(img.size.width * img.scale) * Int(img.size.height * img.scale)
        let cost = max(1, pixels * 4)
        coverCache.setObject(img, forKey: gameID as NSString, cost: cost)
    }

    static func customEntry(id: String, name: String, engine: ElfEngine) -> ElfCatalogEntry {
        ElfCatalogEntry(
            id: id,
            galGamesId: 0,
            titleZh: name,
            titleJa: name,
            titleEn: name,
            year: 0,
            engine: engine,
            ai5GameId: nil,
            width: engine == .ai6win ? 800 : 640,
            height: engine == .ai6win ? 600 : 480,
            coverResName: "",
            coverFile: "",
            summaryZh: "",
            tags: [],
            matchKeywords: [name],
            accentHex: "#3F51B5",
            supports3dMap: false,
            defaultOnlineBytes: nil
        )
    }

    // MARK: - Engine, Edition, and CN Patch Detection

    private static let ai6ExactFiles: Set<String> = [
        "ai6win.exe", "ai6win_cn.exe", "ai6win_chs.exe", "ai6win_sc.exe", "ai6win_cht.exe", "ai6win_zh.exe",
        "ai6win.ini", "ai6win_cn.ini", "ai6win_chs.ini", "ai6win_sc.ini", "ai6win_cht.ini", "ai6win_zh.ini",
        "ai6win_gb.ini", "ai6.exe", "layer.arc", "xermaoarchive.bin", "rmt.arc", "area.arc"
    ]

    private static let ai5ExactFiles: Set<String> = [
        "ai5win.exe", "ai5eng.exe", "ai5win_cn.exe", "ai5win_chs.exe", "ai5chn.exe",
        "ai5win.ini", "ai5eng.ini", "ai5sdl2.ini", "ai5win_cn.ini", "ai5win_chs.ini", "ai5chn.ini",
        "hagesaku.ini", "kisakudvd.ini", "kisakudvd.exe", "syuusaku.ini", "shuusaku.ini",
        "syuusaku.exe", "shuusaku.exe", "aiwin.ini", "ai5han.ini", "hanclub.ini", "ai5win.cini",
        "mes.dat", "pic.dat", "seq.dat", "movie.dat",
        "bgm.awd", "se.awd", "sysse.awd", "voice.awd", "bgm.awf", "se.awf", "voice.awf",
        "meschn.arc", "bgchn.arc", "script.arc", "scriph.arc", "bitmap.arc", "gcc.arc",
        "sequence.arc", "priv.arc", "event.arc", "every.arc",
        "voicemen.arc", "voicegirls.arc", "voiceother.arc", "voice1.arc", "voice2.arc", "voice3.arc"
    ]

    private static let ai5GenericArcNames: Set<String> = [
        "bg.arc", "bgm.arc", "voice.arc", "effect.arc", "priv.arc", "pic.arc",
        "seq.arc", "sysse.arc", "event.arc", "every.arc", "voicemen.arc", "voicegirls.arc",
        "aa_mj_voice.arc", "ha_voice.arc", "gcc.arc", "chs.arc", "hata.arc"
    ]

    private static let nonRootSubdirs: Set<String> = [
        "save", "savedata", "save52", "save53", "save54", "savedatsui3",
        "directx", "directx9c", "htmlhelp", "redist", "__macosx",
        "movie", "bgm", "se", "voice", "rmt", "menu", "ie501", "delenv",
        ".elfhub_backup", ".git", "patch", "crack", "nodvd", "omake", "bonus", "extras", "manual"
    ]

    static func containsUnsupportedAvKing(in root: URL, maxDepth: Int = 3) -> Bool {
        let fm = FileManager.default
        var queue: [(URL, Int)] = [(root, 0)]
        while !queue.isEmpty {
            let (dir, depth) = queue.removeFirst()
            guard let children = try? fm.contentsOfDirectory(
                at: dir,
                includingPropertiesForKeys: [.isDirectoryKey, .isRegularFileKey],
                options: [.skipsHiddenFiles]
            ) else { continue }
            var fileNames = Set<String>()
            var subdirs: [URL] = []
            for item in children {
                let vals = try? item.resourceValues(forKeys: [.isDirectoryKey, .isRegularFileKey])
                if vals?.isDirectory == true {
                    subdirs.append(item)
                } else if vals?.isRegularFile == true {
                    fileNames.insert(item.lastPathComponent.lowercased())
                }
            }
            if fileNames.contains("avking.map") ||
                (fileNames.contains("avking.exe") &&
                 (fileNames.contains("cg.bin") || fileNames.contains("bg.bin") || fileNames.contains("voice.bin"))) {
                return true
            }
            if depth < maxDepth {
                for sub in subdirs {
                    queue.append((sub, depth + 1))
                }
            }
        }
        return false
    }

    private static let gameAssetExts: Set<String> = [
        "arc", "dat", "mes", "awd", "awf", "bin", "vsd", "gpx", "gp8", "gcc", "g24", "akb"
    ]

    private static let chineseExactFiles: Set<String> = [
        "xermaoarchive.bin", "xermaohook.dll", "hookcreatfilea.dll",
        "debris_chs.dat", "debris_chs.exe", "sf-express.exe", "sf-express.ini",
        "hanclub.ini", "ai5han.ini", "syuusak2.ini", "msg2chs.arc",
        "ai5win.cini", "ai5win_chs.cpk", "liblary.lib",
        "ai6win_cn.ini", "ai6win_chs.ini", "ai6win_sc.ini", "ai6win_cht.ini", "ai6win_zh.ini",
        "ai6win_cn.exe", "ai6win_chs.exe", "ai6win_sc.exe", "ai6win_cht.exe",
        "ai5win_cn.ini", "ai5win_chs.ini", "ai5win_cn.exe", "ai5win_chs.exe",
        "ai5chs.ini", "ai5chs.exe", "ai5chs.dll", "mes_chs.bin",
        "ai5cn.ini", "ai5chn.ini", "meschn.arc", "bgchn.arc", "scriph.arc",
        "mes_cn.arc", "mes_chs.arc", "mes_sc.arc", "mes_ai.arc",
        "data_cn.arc", "data_chs.arc", "data_sc.arc",
        "layer_cn.arc", "layer_sc.arc", "patch_cn.arc", "patch_chs.arc", "patch_sc.arc",
        "chs.arc", "cn.arc", "chs.tbl", "gbk.tbl",
        "chs.dll", "cn.dll", "gbk.dll", "ai6_cn.dll", "hook_cn.dll",
        "uif_config.json", "trans.json", "text.json", "translation.json",
        "translations.json", "ai_trans.json", "galtransl.json",
        "simhei.ttf", "simsun.ttc", "msyh.ttf", "msyh.ttc"
    ]

    private static let chineseAssetExts: Set<String> = [
        "exe", "ini", "cini", "arc", "bin", "dat", "mes", "dll",
        "ttf", "otf", "ttc", "tbl", "pak", "cpk", "lib", "bat", "zip", "cfg", "json", "rmt", "chs"
    ]

    private static let chineseChsStemExts: Set<String> = [
        "ini", "exe", "arc", "bin", "tbl", "dll"
    ]

    private static let ai5EditionIDs: [String: String] = [
        "yuno": "yuno-eng",
        "shangrlia": "shangrlia2",
        "doukyuusei2": "doukyuusei2-dl",
        "kisaku": "kisaku-anim"
    ]

    private static let localAi5EditionMarker = ".elfhub-ai5-edition"

    private static let doukyuusei2DlSbox: [UInt8] = [
        0x63, 0x93, 0x0B, 0xCD, 0x51, 0x8A, 0x60, 0xC5, 0xB0, 0xF0, 0x26, 0xF6, 0xA5, 0x3D, 0x34, 0x9E,
        0x84, 0xFB, 0x1D, 0xDA, 0x62, 0xD1, 0xDC, 0xE1, 0x24, 0x7C, 0xA3, 0x95, 0x48, 0xA1, 0x3B, 0xD9,
        0x41, 0x1C, 0xEA, 0x90, 0xA9, 0xCE, 0x01, 0xF1, 0x45, 0xFF, 0x92, 0x1F, 0x61, 0x50, 0x2F, 0xF5,
        0x8C, 0x85, 0x87, 0x71, 0x66, 0x8E, 0x17, 0x59, 0x9C, 0x91, 0x79, 0xEB, 0xF2, 0x68, 0x69, 0x7F,
        0x52, 0x42, 0xB7, 0xED, 0x4F, 0x14, 0x35, 0x94, 0xAD, 0x4B, 0xCA, 0x4C, 0xA2, 0xD3, 0xD5, 0x09,
        0x64, 0x19, 0x5D, 0x27, 0x76, 0x31, 0x22, 0xD4, 0xBB, 0xA6, 0x0F, 0x0D, 0x56, 0xDD, 0x80, 0x13,
        0xBF, 0x72, 0x5B, 0xA4, 0x70, 0xF3, 0x4E, 0x53, 0xB9, 0xC0, 0x5C, 0xFE, 0x55, 0xA8, 0xE3, 0x07,
        0x0E, 0x00, 0x7E, 0xEF, 0x44, 0x20, 0x9F, 0xBE, 0x3C, 0x0A, 0x2E, 0xC7, 0x28, 0xB8, 0xE0, 0x33,
        0x3E, 0xD8, 0x7D, 0x32, 0x11, 0x6F, 0xB2, 0x67, 0x2C, 0x40, 0x1A, 0xE6, 0x8F, 0xB6, 0x49, 0x1B,
        0x46, 0x6C, 0xE2, 0xDB, 0x75, 0x77, 0x6E, 0x2D, 0x89, 0xE8, 0x96, 0xA7, 0x97, 0x99, 0xE9, 0x47,
        0x81, 0xD6, 0xFA, 0x36, 0xC3, 0xDE, 0x6D, 0xE4, 0x5E, 0x58, 0x02, 0xE5, 0x18, 0xCF, 0xCC, 0x65,
        0xAB, 0x04, 0xF7, 0x54, 0x78, 0x30, 0x5A, 0xB3, 0xA0, 0x0C, 0x06, 0xD0, 0xFC, 0xC6, 0x03, 0xD7,
        0x74, 0x3A, 0xBD, 0xB5, 0xC8, 0xB1, 0x6B, 0x6A, 0x2B, 0x43, 0xC1, 0x8D, 0x12, 0x15, 0x8B, 0x88,
        0xC4, 0xBA, 0xCB, 0xDF, 0x3F, 0x38, 0x73, 0xF4, 0x98, 0x23, 0x9D, 0x10, 0xD2, 0xAF, 0xEC, 0x7B,
        0x1E, 0xF8, 0xB4, 0xC2, 0xF9, 0x82, 0x29, 0xEE, 0x9B, 0x2A, 0x5F, 0xBC, 0x4D, 0x16, 0xFD, 0x9A,
        0x4A, 0xC9, 0xE7, 0x57, 0x21, 0x83, 0x05, 0x25, 0xAE, 0x39, 0x7A, 0x08, 0xAC, 0x86, 0x37, 0xAA
    ]

    struct DetectedRoot {
        let root: URL
        let engine: ElfEngine
        let hasExplicit: Bool
        let assetBytes: Int64
        let assetCount: Int
    }

    static func looksLikeElfFileNames(_ names: [String]) -> Bool {
        let lower = Set(names.map { $0.lowercased() })
        for name in lower {
            if ai6ExactFiles.contains(name) || ai5ExactFiles.contains(name) || ai5GenericArcNames.contains(name) ||
                name.hasPrefix("ai6win") || name.hasPrefix("ai5win") || name.hasPrefix("ai5eng") ||
                name == "mes.arc" || name == "mes_cn.arc" || name == "mes_chs.arc" || name == "mes_sc.arc" ||
                name == "data.arc" || name == "start.mes" || name == "main.mes" ||
                name.hasSuffix(".gpx") || name.hasSuffix(".gp8") || name.hasSuffix(".gcc") ||
                name.hasSuffix(".g24") || name.hasSuffix(".akb") || name.hasSuffix(".awd") || name.hasSuffix(".awf") {
                return true
            }
        }
        return lower.contains("music.arc") && lower.contains("effect.arc")
    }

    static func findGameRoot(in directory: URL, maxDepth: Int = 3) -> DetectedRoot? {
        var candidates: [DetectedRoot] = []
        collectCandidates(in: directory, maxDepth: maxDepth, out: &candidates)
        return candidates.min { a, b in
            if (a.assetCount > 0) != (b.assetCount > 0) { return a.assetCount > 0 }
            if a.assetBytes != b.assetBytes { return a.assetBytes > b.assetBytes }
            if a.hasExplicit != b.hasExplicit { return a.hasExplicit }
            if a.assetCount != b.assetCount { return a.assetCount > b.assetCount }
            return a.root.path < b.root.path
        }
    }

    private static func collectCandidates(in dir: URL, maxDepth: Int, out: inout [DetectedRoot]) {
        let fm = FileManager.default
        guard let names = try? fm.contentsOfDirectory(atPath: dir.path) else { return }
        if let (engine, explicit) = detectEngine(in: dir, names: names) {
            var assetBytes: Int64 = 0
            var assetCount = 0
            for name in names {
                let ext = (name as NSString).pathExtension.lowercased()
                if gameAssetExts.contains(ext) {
                    let url = dir.appendingPathComponent(name)
                    if let attrs = try? fm.attributesOfItem(atPath: url.path),
                       (attrs[.type] as? FileAttributeType) == .typeRegular {
                        assetCount += 1
                        assetBytes += (attrs[.size] as? NSNumber)?.int64Value ?? 0
                    }
                }
            }
            // Include ELFIMAGE or DATA asset subdirs when explicit
            if explicit {
                for subName in names where subName.lowercased() == "elfimage" || subName.lowercased() == "data" {
                    let subURL = dir.appendingPathComponent(subName)
                    if let subNames = try? fm.contentsOfDirectory(atPath: subURL.path) {
                        for sn in subNames where gameAssetExts.contains((sn as NSString).pathExtension.lowercased()) {
                            let fURL = subURL.appendingPathComponent(sn)
                            if let attrs = try? fm.attributesOfItem(atPath: fURL.path),
                               (attrs[.type] as? FileAttributeType) == .typeRegular {
                                assetCount += 1
                                assetBytes += (attrs[.size] as? NSNumber)?.int64Value ?? 0
                            }
                        }
                    }
                }
            }
            let cand = DetectedRoot(root: dir, engine: engine, hasExplicit: explicit, assetBytes: assetBytes, assetCount: assetCount)
            out.append(cand)
            if explicit && assetCount > 0 { return }
        }
        guard maxDepth > 0 else { return }
        for name in names.sorted() {
            let lower = name.lowercased()
            if name.hasPrefix(".") || nonRootSubdirs.contains(lower) { continue }
            let subURL = dir.appendingPathComponent(name)
            var isDir: ObjCBool = false
            if fm.fileExists(atPath: subURL.path, isDirectory: &isDir), isDir.boolValue {
                collectCandidates(in: subURL, maxDepth: maxDepth - 1, out: &out)
            }
        }
    }

    static func detectEngine(in dir: URL, names preloaded: [String]? = nil) -> (ElfEngine, Bool)? {
        let fm = FileManager.default
        guard let names = preloaded ?? (try? fm.contentsOfDirectory(atPath: dir.path)) else { return nil }
        if names.isEmpty { return nil }

        var lowerMap: [String: URL] = [:]
        for name in names {
            let low = name.lowercased()
            if lowerMap[low] == nil {
                lowerMap[low] = dir.appendingPathComponent(name)
            }
        }
        func regularFile(_ low: String) -> URL? {
            guard let url = lowerMap[low] else { return nil }
            var isDir: ObjCBool = false
            return (fm.fileExists(atPath: url.path, isDirectory: &isDir) && !isDir.boolValue) ? url : nil
        }

        for low in lowerMap.keys {
            if (ai6ExactFiles.contains(low) || low.hasPrefix("ai6win")), regularFile(low) != nil {
                return (.ai6win, true)
            }
        }
        for low in lowerMap.keys {
            if (ai5ExactFiles.contains(low) || low.hasPrefix("ai5win") || low.hasPrefix("ai5eng")), regularFile(low) != nil {
                return (.ai5win, true)
            }
        }

        for (low, url) in lowerMap where low.hasSuffix(".ini") && low != "id.ini" && low != "desktop.ini" {
            if looksLikeAi6Ini(url) { return (.ai6win, true) }
        }

        let mesArc = regularFile("mes.arc") ?? regularFile("mes_cn.arc") ?? regularFile("mes_chs.arc") ?? regularFile("mes_sc.arc")
        let dataArc = regularFile("data.arc")
        let hasAi6OnlyArcNames = regularFile("layer.arc") != nil ||
            (regularFile("music.arc") != nil && regularFile("effect.arc") != nil)

        var probeArcs: [URL] = []
        if let mesArc { probeArcs.append(mesArc) }
        if let dataArc { probeArcs.append(dataArc) }
        for generic in ai5GenericArcNames {
            if let f = regularFile(generic) { probeArcs.append(f) }
        }

        var mesLooksAi6: Bool?
        var mesLooksKisakuAnim = false
        for arc in probeArcs {
            let isAi6 = looksLikeAi6Archive(arc)
            if arc == mesArc { mesLooksAi6 = isAi6 }
            if isAi6 == true {
                let isKisakuAnim = !hasAi6OnlyArcNames && looksLikeKisakuAnimArchive(arc)
                if arc == mesArc { mesLooksKisakuAnim = isKisakuAnim }
                if !isKisakuAnim { return (.ai6win, true) }
            }
        }

        if mesArc != nil && (mesLooksAi6 == false || mesLooksKisakuAnim) {
            return (.ai5win, false)
        }
        if let dataArc, looksLikeAi5Archive(dataArc) {
            return (.ai5win, true)
        }

        if regularFile("music.arc") != nil && regularFile("effect.arc") != nil && regularFile("rapidfire.arc") == nil {
            let arcFiles = lowerMap.filter { $0.key.hasSuffix(".arc") }.values
            if regularFile("layer.arc") != nil || arcFiles.contains(where: { looksLikeAi6Archive($0) == true }) {
                return (.ai6win, false)
            }
        }

        if let looseMes = regularFile("start.mes") ?? regularFile("main.mes"), looksLikeAi6Script(looseMes) {
            return (.ai6win, false)
        }

        if lowerMap.keys.contains(where: { ai5GenericArcNames.contains($0) && regularFile($0) != nil }) {
            return (.ai5win, false)
        }

        for low in lowerMap.keys {
            if (low == "start.mes" || low == "main.mes" || low.hasSuffix(".gpx") || low.hasSuffix(".gp8") ||
                low.hasSuffix(".gcc") || low.hasSuffix(".g24") || low.hasSuffix(".akb")), regularFile(low) != nil {
                return (.ai5win, false)
            }
        }

        return nil
    }

    static func hasChinesePatch(in gameRoot: URL) -> Bool {
        let fm = FileManager.default
        guard let names = try? fm.contentsOfDirectory(atPath: gameRoot.path) else { return false }
        if hasChinesePatchFileNames(names) { return true }

        let hasRmtArc = names.contains { $0.lowercased() == "rmt.arc" }
        var iniURLs: [URL] = names.filter { $0.lowercased().hasSuffix(".ini") }.map { gameRoot.appendingPathComponent($0) }

        for name in names {
            let low = name.lowercased()
            if nonRootSubdirs.contains(low) && low != "rmt" { continue }
            let sub = gameRoot.appendingPathComponent(name)
            var isDir: ObjCBool = false
            guard fm.fileExists(atPath: sub.path, isDirectory: &isDir), isDir.boolValue,
                  let subNames = try? fm.contentsOfDirectory(atPath: sub.path) else { continue }
            if hasChinesePatchFileNames(subNames) { return true }
            if (low == "cn" || low == "chs" || low == "cht" || low == "zh" || low.contains("汉化") || low.contains("漢化")) &&
                subNames.contains(where: { chineseAssetExts.contains(($0 as NSString).pathExtension.lowercased()) }) {
                return true
            }
            if hasRmtArc && low == "rmt" && subNames.contains(where: { $0.lowercased().hasSuffix(".rmt") }) {
                return true
            }
            if low == "elfimage" || low == "data" {
                iniURLs.append(contentsOf: subNames.filter { $0.lowercased().hasSuffix(".ini") }.map { sub.appendingPathComponent($0) })
            }
            if low == "elfimage" && subNames.contains(where: { $0.lowercased() == "rmt.arc" }) {
                if let rmtName = subNames.first(where: { $0.lowercased() == "rmt" }) {
                    let rmtURL = sub.appendingPathComponent(rmtName)
                    if let rmtNames = try? fm.contentsOfDirectory(atPath: rmtURL.path),
                       rmtNames.contains(where: { $0.lowercased().hasSuffix(".rmt") }) {
                        return true
                    }
                }
            }
        }

        for ini in iniURLs {
            let text = readTextCandidates(ini).joined(separator: "\n").lowercased()
            if text.contains("codepage=936") || text.contains("cp=936") ||
                text.contains("encoding=gbk") || text.contains("encoding=cp936") ||
                text.contains("simhei") || text.contains("simsun") ||
                text.contains("microsoft yahei") || text.contains("黑体") ||
                text.contains("宋体") || text.contains("微软雅黑") {
                return true
            }
        }
        return false
    }

    private static func hasChinesePatchFileNames(_ names: [String]) -> Bool {
        for raw in names {
            let low = raw.lowercased()
            if chineseExactFiles.contains(low) { return true }
            let ext = (low as NSString).pathExtension
            guard chineseAssetExts.contains(ext) else { continue }
            let stem = (low as NSString).deletingPathExtension
            if stem.hasSuffix("_cn") || stem.hasSuffix("_chs") || stem.hasSuffix("_cht") ||
                stem == "mes_sc" || stem == "data_sc" || stem == "layer_sc" ||
                stem.hasSuffix("_tc") || stem.hasSuffix("_zh") || stem.hasSuffix("-cn") || stem.hasSuffix("-chs") ||
                (stem.hasSuffix("chs") && chineseChsStemExts.contains(ext)) ||
                low.contains("_cn_") || low.contains("_chs_") || low.contains("_cht_") ||
                low.hasPrefix("sourcehansanscn") || low.hasPrefix("notosanssc") ||
                low.hasPrefix("notoserifsc") || low.hasPrefix("wqy") ||
                low.contains("汉化") || low.contains("漢化") || low.contains("中文") ||
                low.contains("简中") || low.contains("繁中") || low.contains("简体") ||
                low.contains("繁體") || low.contains("繁体") {
                return true
            }
        }
        return false
    }

    private static func hasKisakuAiwinFiles(_ lowerSet: Set<String>) -> Bool {
        lowerSet.contains("mes.dat") || lowerSet.contains("pic.dat") || lowerSet.contains("seq.dat") ||
            lowerSet.contains("kisakudvd.ini") || lowerSet.contains("kisakudvd.exe") ||
            lowerSet.contains("script.arc") || lowerSet.contains("scriph.arc") ||
            lowerSet.contains(where: { $0.hasSuffix(".awd") || $0.hasSuffix(".awf") })
    }

    static func detectAi5GameID(in gameRoot: URL, knownEntry: ElfCatalogEntry?, sourceHints: [String] = []) -> String? {
        if let known = knownEntry, ai5EditionIDs[known.id] == nil {
            return known.ai5GameId ?? known.id
        }
        let fm = FileManager.default
        let names = (try? fm.contentsOfDirectory(atPath: gameRoot.path)) ?? []
        let lowerSet = Set(names.map { $0.lowercased() })
        let arcFiles = names.filter { $0.lowercased().hasSuffix(".arc") }.map { gameRoot.appendingPathComponent($0) }
        let iniTitles = extractIniTitles(in: gameRoot, names: names)
        let hintCorpus = normalizeForMatch(([gameRoot.lastPathComponent] + sourceHints + iniTitles).joined(separator: " "))

        let markerURL = gameRoot.appendingPathComponent(localAi5EditionMarker)
        let markerValue = try? String(contentsOf: markerURL, encoding: .utf8).trimmingCharacters(in: .whitespacesAndNewlines)

        if let known = knownEntry, let editionID = ai5EditionIDs[known.id] {
            if markerValue == editionID { return editionID }
            switch known.id {
            case "yuno":
                if lowerSet.contains("ai5eng.ini") || lowerSet.contains("ai5eng.exe") ||
                    iniTitles.contains(where: { $0.contains("The Girl that Chants Love") }) ||
                    hintCorpus.contains("yuno eng") || hintCorpus.contains("ai5eng") {
                    return "yuno-eng"
                }
            case "shangrlia":
                if lowerSet.contains(where: { $0.contains("shangrlia2") }) ||
                    hintCorpus.contains("shangrlia2") || hintCorpus.contains("shangrlia 2") ||
                    hintCorpus.contains("シャングリラ2") || hintCorpus.contains("ｼｬﾝｸﾞﾘﾗ2") {
                    return "shangrlia2"
                }
            case "doukyuusei2":
                if arcFiles.contains(where: { looksLikeDoukyuusei2DlArchive($0) }) ||
                    hintCorpus.contains("doukyuusei2 dl") || hintCorpus.contains("dmm") || hintCorpus.contains("復刻") {
                    return "doukyuusei2-dl"
                }
            case "kisaku":
                if arcFiles.contains(where: { looksLikeKisakuAnimArchive($0) }) {
                    return "kisaku-anim"
                }
                if hasKisakuAiwinFiles(lowerSet) {
                    return known.ai5GameId ?? known.id
                }
                if lowerSet.contains(where: { $0.hasSuffix(".g24") || $0.hasSuffix(".akb") || $0.hasSuffix(".gcc") }) ||
                    hintCorpus.contains("kisaku anim") ||
                    hintCorpus.contains("アニメーション") ||
                    (hintCorpus.contains("鬼作") && (hintCorpus.contains("アニメ") || hintCorpus.contains("完全版"))) {
                    return "kisaku-anim"
                }
            default:
                break
            }
            return known.ai5GameId ?? known.id
        }

        if lowerSet.contains("ai5eng.ini") || lowerSet.contains("ai5eng.exe") { return "yuno-eng" }
        if lowerSet.contains("syuusaku.ini") || lowerSet.contains("shuusaku.ini") ||
            lowerSet.contains("syuusaku.exe") || lowerSet.contains("shuusaku.exe") {
            return "shuusaku"
        }
        if lowerSet.contains("event.arc") && lowerSet.contains("every.arc") { return "kakyuusei" }
        if lowerSet.contains("voicemen.arc") || lowerSet.contains("voicegirls.arc") ||
            (lowerSet.contains("voice1.arc") && lowerSet.contains("voice2.arc") && lowerSet.contains("voice3.arc")) {
            return "refrain_blue"
        }
        if arcFiles.contains(where: { looksLikeDoukyuusei2DlArchive($0) }) { return "doukyuusei2-dl" }
        if lowerSet.contains("savedatsui3") || lowerSet.contains("aa_mj_voice.arc") ||
            (lowerSet.contains("ha_voice.arc") && lowerSet.contains("gcc.arc")) {
            return "datsuijan3"
        }
        if let matched = matchDirectory(gameRoot, detectedEngine: .ai5win, hints: sourceHints) {
            return detectAi5GameID(in: gameRoot, knownEntry: matched, sourceHints: sourceHints)
        }
        return nil
    }

    static func preserveLocalAi5Edition(in gameRoot: URL, entry: ElfCatalogEntry?, sourceHints: [String]) {
        guard let entry, let editionID = ai5EditionIDs[entry.id] else { return }
        let detected = detectAi5GameID(in: gameRoot, knownEntry: entry, sourceHints: sourceHints)
        let markerURL = gameRoot.appendingPathComponent(localAi5EditionMarker)
        if detected == editionID {
            try? editionID.write(to: markerURL, atomically: true, encoding: .utf8)
        } else {
            try? FileManager.default.removeItem(at: markerURL)
        }
    }

    static func matchDirectory(_ gameRoot: URL, detectedEngine: ElfEngine?, hints: [String] = []) -> ElfCatalogEntry? {
        let fm = FileManager.default
        let names = (try? fm.contentsOfDirectory(atPath: gameRoot.path)) ?? []
        let lowerSet = Set(names.map { $0.lowercased() })

        if lowerSet.contains("syuusaku.ini") || lowerSet.contains("shuusaku.ini") ||
            lowerSet.contains("syuusaku.exe") || lowerSet.contains("shuusaku.exe") {
            return byID["shuusaku"]
        }
        if lowerSet.contains("ai5eng.ini") || lowerSet.contains("ai5eng.exe") { return byID["yuno"] }
        if lowerSet.contains("event.arc") && lowerSet.contains("every.arc") { return byID["kakyuusei"] }
        if lowerSet.contains("voicemen.arc") || lowerSet.contains("voicegirls.arc") ||
            (lowerSet.contains("voice1.arc") && lowerSet.contains("voice2.arc") && lowerSet.contains("voice3.arc")) {
            return byID["refrain_blue"]
        }
        if lowerSet.contains("savedatsui3") || lowerSet.contains("aa_mj_voice.arc") ||
            (lowerSet.contains("ha_voice.arc") && lowerSet.contains("gcc.arc")) {
            return byID["datsuijan3"]
        }

        let iniTitles = extractIniTitles(in: gameRoot, names: names)
        var parts: [String] = []
        parts.append(contentsOf: iniTitles.map(normalizeForMatch))
        let folderName = gameRoot.lastPathComponent
        if !folderName.hasPrefix(".") {
            parts.append(normalizeForMatch(folderName))
        }
        parts.append(contentsOf: hints.map { normalizeForMatch(stripArchiveExtensions($0)) })
        let corpus = parts.filter { !$0.isEmpty }.joined(separator: " | ")
        guard !corpus.isEmpty else { return nil }
        let compactCorpus = corpus.replacingOccurrences(of: " ", with: "")

        var bestEntry: ElfCatalogEntry?
        var bestScore = 0
        for entry in entries {
            var score = 0
            if let detectedEngine, entry.engine == detectedEngine {
                score += 15
            }
            var keywords = [entry.id, entry.titleZh, entry.titleJa, entry.titleEn]
            keywords.append(contentsOf: entry.matchKeywords)
            var matchedKwScore = 0
            for rawKw in keywords {
                let kw = normalizeForMatch(rawKw)
                guard kw.count >= 2 else { continue }
                let isAscii = kw.unicodeScalars.allSatisfy { $0.value < 128 }
                let hit: Bool
                if isAscii {
                    hit = containsAsciiWord(corpus, kw)
                } else {
                    let compactKw = kw.replacingOccurrences(of: " ", with: "")
                    hit = corpus.contains(kw) || (compactKw.count >= 2 && compactCorpus.contains(compactKw))
                }
                if hit {
                    let kwScore = kw.count * 12 + (kw.contains(where: \.isNumber) ? 36 : 0)
                    matchedKwScore = max(matchedKwScore, kwScore)
                }
            }
            if matchedKwScore > 0 {
                let total = score + matchedKwScore
                if total > bestScore {
                    bestScore = total
                    bestEntry = entry
                }
            }
        }
        return bestScore >= 24 ? bestEntry : nil
    }

    private static func containsAsciiWord(_ corpus: String, _ kw: String) -> Bool {
        var searchStart = corpus.startIndex
        while let range = corpus.range(of: kw, range: searchStart..<corpus.endIndex) {
            let beforeOK = range.lowerBound == corpus.startIndex || !corpus[corpus.index(before: range.lowerBound)].isASCIIAlnum
            let afterOK = range.upperBound == corpus.endIndex || !corpus[range.upperBound].isASCIIAlnum
            if beforeOK && afterOK { return true }
            searchStart = corpus.index(after: range.lowerBound)
        }
        return false
    }

    static func normalizeForMatch(_ raw: String) -> String {
        var out = ""
        var pendingSpace = false
        for scalar in raw.unicodeScalars {
            let ch: Character
            switch scalar.value {
            case 0xFF01...0xFF5E:
                let mapped = UnicodeScalar(scalar.value - 0xFEE0)!
                ch = (mapped == "_" || mapped == "-") ? " " : Character(mapped)
            case 0x005F, 0x002D, 0x3000:
                ch = " "
            case 0x2169, 0x2179: ch = "x"
            case 0x2161, 0x2171: ch = "2"
            case 0x2162, 0x2172: ch = "3"
            case 0x2163, 0x2173: ch = "4"
            default:
                ch = Character(scalar)
            }
            if ch.isWhitespace {
                if !out.isEmpty { pendingSpace = true }
            } else {
                if pendingSpace { out.append(" "); pendingSpace = false }
                out.append(ch.lowercased())
            }
        }
        return out
    }

    private static func stripArchiveExtensions(_ raw: String) -> String {
        let exts: Set<String> = ["zip", "rar", "7z", "iso", "mdf", "bin", "img", "tar", "gz", "xz", "bz2"]
        var cur = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        while true {
            let ext = (cur as NSString).pathExtension.lowercased()
            if exts.contains(ext) {
                cur = (cur as NSString).deletingPathExtension
            } else {
                break
            }
        }
        return cur
    }

    // MARK: - Binary Format Probes

    private static func readBytes(_ url: URL, limit: Int) -> Data? {
        guard let fh = try? FileHandle(forReadingFrom: url) else { return nil }
        defer { try? fh.close() }
        return try? fh.read(upToCount: limit)
    }

    private static func fileSize(_ url: URL) -> Int64 {
        guard let attrs = try? FileManager.default.attributesOfItem(atPath: url.path),
              let num = attrs[.size] as? NSNumber else { return 0 }
        return num.int64Value
    }

    private static func readLe32(_ data: Data, _ offset: Int) -> UInt32 {
        UInt32(data[offset])
            | (UInt32(data[offset + 1]) << 8)
            | (UInt32(data[offset + 2]) << 16)
            | (UInt32(data[offset + 3]) << 24)
    }

    private static func readBe32(_ data: Data, _ offset: Int) -> UInt32 {
        (UInt32(data[offset]) << 24)
            | (UInt32(data[offset + 1]) << 16)
            | (UInt32(data[offset + 2]) << 8)
            | UInt32(data[offset + 3])
    }

    private static func looksLikeUtf16Le(_ data: Data) -> Bool {
        if data.count >= 2 && data[0] == 0xFF && data[1] == 0xFE { return true }
        if data.count < 4 || (data.count & 1) != 0 { return false }
        let pairs = min(data.count / 2, 128)
        var zeroHigh = 0
        var zeroLow = 0
        for i in 0..<pairs {
            let lo = data[i * 2]
            let hi = data[i * 2 + 1]
            if hi == 0 && lo >= 0x09 && lo <= 0x7E { zeroHigh += 1 }
            if lo == 0 && hi >= 0x09 && hi <= 0x7E { zeroLow += 1 }
        }
        return zeroHigh >= max(4, pairs / 3) && zeroLow == 0
    }

    private static func readTextCandidates(_ url: URL) -> [String] {
        let sz = fileSize(url)
        guard sz > 0, sz <= 128 * 1024,
              let data = try? Data(contentsOf: url) else { return [] }
        if data.count >= 2 && data[0] == 0xFF && data[1] == 0xFE {
            if let s = String(data: data.dropFirst(2), encoding: .utf16LittleEndian) { return [s] }
        }
        if looksLikeUtf16Le(data) {
            if let s = String(data: data, encoding: .utf16LittleEndian) { return [s] }
        }
        var out: [String] = []
        if let u = String(data: data, encoding: .utf8) {
            out.append(u.hasPrefix("\u{FEFF}") ? String(u.dropFirst()) : u)
        }
        if let s = String(data: data, encoding: String.Encoding(rawValue: CjkTextCodec.sjis)) { out.append(s) }
        if let g = String(data: data, encoding: String.Encoding(rawValue: CjkTextCodec.gbk)) { out.append(g) }
        return out
    }

    private static func extractIniTitles(in dir: URL, names: [String]) -> [String] {
        var titles: [String] = []
        for name in names where name.lowercased().hasSuffix(".ini") {
            let url = dir.appendingPathComponent(name)
            for text in readTextCandidates(url) {
                for rawLine in text.components(separatedBy: .newlines) {
                    let line = rawLine.trimmingCharacters(in: .whitespacesAndNewlines)
                    if line.isEmpty || line.hasPrefix(";") || line.hasPrefix("#") || line.hasPrefix("[") { continue }
                    guard let eq = line.firstIndex(of: "=") else { continue }
                    let key = line[..<eq].trimmingCharacters(in: .whitespaces).lowercased()
                    if key == "title" || key == "gametitle" || key == "windowtitle" || key == "gamename" || key == "apptitle" || key == "name" {
                        let val = line[line.index(after: eq)...].trimmingCharacters(in: CharacterSet.whitespaces.union(CharacterSet(charactersIn: "\"")))
                        if !val.isEmpty && !titles.contains(val) { titles.append(val) }
                    }
                }
            }
        }
        return titles
    }

    private static func looksLikeAi6Ini(_ url: URL) -> Bool {
        let len = fileSize(url)
        guard len > 0 && len <= 128 * 1024, let raw = try? Data(contentsOf: url) else { return false }
        let text: String
        if raw.count >= 2 && raw[0] == 0xFF && raw[1] == 0xFE {
            text = (String(data: raw.dropFirst(2), encoding: .utf16LittleEndian) ?? "").lowercased()
        } else if looksLikeUtf16Le(raw) {
            text = (String(data: raw, encoding: .utf16LittleEndian) ?? "").lowercased()
        } else {
            text = (String(data: raw, encoding: .isoLatin1) ?? "").lowercased()
        }
        return text.contains("[script]") && (text.contains("startup") || text.contains("encode") || text.contains("[layer]"))
    }

    private static func looksLikeAi6Script(_ url: URL) -> Bool {
        let len = fileSize(url)
        guard len >= 12 && len <= 16 * 1024 * 1024, let buf = readBytes(url, limit: Int(min(len, 512))) else { return false }
        let ckptCnt = Int64(readLe32(buf, 0))
        let base = 4 + ckptCnt * 4
        guard ckptCnt <= 65536 && base < len && base + 4 <= Int64(buf.count) else { return false }
        var p = Int(base)
        var ops = 0
        while p < buf.count && ops < 12 {
            let op = buf[p]; p += 1
            let valid = op <= 0x1D || (op >= 0x32 && op <= 0x43) || op >= 0xFA
            if !valid { return false }
            if op == 0x0A || op == 0x0B || op == 0x33 {
                while p < buf.count && buf[p] != 0 { p += 1 }
                if p >= buf.count { break }
                p += 1
            } else if op == 0x14 || op == 0x15 || op == 0x16 || op == 0x19 || op == 0x1A || op == 0x32 {
                if p + 4 > buf.count { break }
                p += 4
            } else if op == 0x1B {
                if p + 1 > buf.count { break }
                p += 1
            }
            ops += 1
        }
        return ops >= 3
    }

    private static func isValidAi6EntryName(_ buf: Data, off: Int, len: Int, obfMode: Int) -> Bool {
        var hasDot = false
        var hasNonSpace = false
        for k in 0..<len {
            let raw = Int(buf[off + k])
            let dec: Int
            switch obfMode {
            case 1: dec = (raw - (len - k + 1)) & 0xFF
            case 2: dec = (raw - (len - k)) & 0xFF
            default: dec = raw
            }
            if dec < 0x20 || dec == 0x7F { return false }
            if dec == 0x3C || dec == 0x3E || dec == 0x3A || dec == 0x22 || dec == 0x7C || dec == 0x3F || dec == 0x2A { return false }
            if dec != 0x20 { hasNonSpace = true }
            if dec == 0x2E { hasDot = true }
        }
        return hasNonSpace && hasDot
    }

    private static func isValidAi6FixedEntry(_ hdr: Data, entryOff: Int, obfMode: Int, le: Bool, hdrEnd: Int64, fileLen: Int64) -> Bool {
        guard entryOff + 272 <= hdr.count else { return false }
        var n = 0
        while n < 260 && hdr[entryOff + n] != 0 { n += 1 }
        guard n > 0 && isValidAi6EntryName(hdr, off: entryOff, len: n, obfMode: obfMode) else { return false }
        let packed = Int64(le ? readLe32(hdr, entryOff + 260) : readBe32(hdr, entryOff + 260))
        let offset = Int64(le ? readLe32(hdr, entryOff + 268) : readBe32(hdr, entryOff + 268))
        return packed > 0 ? (offset >= hdrEnd && offset <= fileLen && packed <= fileLen - offset) : (offset <= fileLen)
    }

    private static func isValidAi6VarEntry(_ vhdr: Data, entryOff: Int, idxEnd: Int64, obfMode: Int, le: Bool, fileLen: Int64) -> Int {
        guard entryOff + 14 <= vhdr.count else { return -1 }
        let n = Int(vhdr[entryOff])
        let entryBytes = 1 + n + 12
        guard n >= 1 && n <= 255 && entryOff + entryBytes <= vhdr.count && Int64(entryOff + entryBytes) <= idxEnd else { return -1 }
        var an = 0
        while an < n && vhdr[entryOff + 1 + an] != 0 { an += 1 }
        guard an > 0 && isValidAi6EntryName(vhdr, off: entryOff + 1, len: an, obfMode: obfMode) else { return -1 }
        let mOff = entryOff + 1 + n
        let packed = Int64(le ? readLe32(vhdr, mOff) : readBe32(vhdr, mOff))
        let offset = Int64(le ? readLe32(vhdr, mOff + 8) : readBe32(vhdr, mOff + 8))
        let ok = packed > 0 ? (offset >= idxEnd && offset <= fileLen && packed <= fileLen - offset) : (offset <= fileLen)
        return ok ? entryOff + entryBytes : -1
    }

    private static func looksLikeAi6Archive(_ url: URL) -> Bool? {
        let len = fileSize(url)
        guard len >= 18 else { return nil }
        if len >= 276, let hdr = readBytes(url, limit: Int(min(len, 4 + 272 * 2))) {
            let countU = Int64(readLe32(hdr, 0))
            let hdrEnd = 4 + countU * 272
            if countU >= 1 && countU <= 1_000_000 && hdrEnd <= len {
                let needSecond = countU >= 2
                for obfMode in [1, 2, 0] {
                    for le in [false, true] {
                        if !isValidAi6FixedEntry(hdr, entryOff: 4, obfMode: obfMode, le: le, hdrEnd: hdrEnd, fileLen: len) { continue }
                        if !needSecond || isValidAi6FixedEntry(hdr, entryOff: 4 + 272, obfMode: obfMode, le: le, hdrEnd: hdrEnd, fileLen: len) {
                            return true
                        }
                    }
                }
            }
        }
        if let vhdr = readBytes(url, limit: Int(min(len, 640))) {
            let idxSize = Int64(readLe32(vhdr, 0))
            let hdrEnd = 4 + idxSize
            if idxSize >= 14 && idxSize <= 32 * 1024 * 1024 && hdrEnd <= len && vhdr.count >= 18 {
                for obfMode in [2, 1, 0] {
                    for le in [false, true] {
                        let nextOff = isValidAi6VarEntry(vhdr, entryOff: 4, idxEnd: hdrEnd, obfMode: obfMode, le: le, fileLen: len)
                        if nextOff < 0 { continue }
                        if Int64(nextOff) >= hdrEnd || isValidAi6VarEntry(vhdr, entryOff: nextOff, idxEnd: hdrEnd, obfMode: obfMode, le: le, fileLen: len) >= 0 {
                            return true
                        }
                    }
                }
            }
        }
        return false
    }

    private static func looksLikeKisakuAnimArchive(_ url: URL) -> Bool {
        let len = fileSize(url)
        guard len >= 276, let hdr = readBytes(url, limit: Int(min(len, 4 + 272 * 2))) else { return false }
        let countU = Int64(readLe32(hdr, 0))
        let hdrEnd = 4 + countU * 272
        guard countU >= 1 && countU <= 1_000_000 && hdrEnd <= len else { return false }
        guard isValidAi6FixedEntry(hdr, entryOff: 4, obfMode: 1, le: false, hdrEnd: hdrEnd, fileLen: len) else { return false }
        return countU < 2 || isValidAi6FixedEntry(hdr, entryOff: 4 + 272, obfMode: 1, le: false, hdrEnd: hdrEnd, fileLen: len)
    }

    private static func looksLikeDoukyuusei2DlArchive(_ url: URL) -> Bool {
        let len = fileSize(url)
        guard len >= 43, let buf = readBytes(url, limit: Int(min(len, 4 + 39 * 2))) else { return false }
        let countU = Int64(readLe32(buf, 0))
        let hdrEnd = 4 + countU * 39
        guard countU >= 1 && countU <= 100_000 && hdrEnd <= len else { return false }
        func checkEntry(_ off: Int) -> Bool {
            guard off + 39 <= buf.count else { return false }
            var dec = Data(count: 39)
            for i in 0..<39 {
                let sboxIdx = (41 - Int(buf[off + i])) & 0xFF
                dec[i] = doukyuusei2DlSbox[sboxIdx]
            }
            guard dec[38] == 0 else { return false }
            let entryOff = Int64(readLe32(dec, 0))
            let entrySize = Int64(readLe32(dec, 4))
            if entrySize > 0 && (entryOff < hdrEnd || entryOff > len || entrySize > len - entryOff) { return false }
            if entrySize == 0 && entryOff > len { return false }
            var nlen = 0
            while nlen < 30 && dec[8 + nlen] != 0 { nlen += 1 }
            return nlen > 0 && isValidAi6EntryName(dec, off: 8, len: nlen, obfMode: 0)
        }
        return checkEntry(4) && (countU < 2 || checkEntry(4 + 39))
    }

    private static func looksLikeAi5Archive(_ url: URL) -> Bool {
        if looksLikeDoukyuusei2DlArchive(url) { return true }
        let len = fileSize(url)
        guard len >= 24, let buf = readBytes(url, limit: Int(min(len, 4 + 0x318))) else { return false }
        let countU = Int64(readLe32(buf, 0))
        guard countU >= 1 && countU <= 200_000 else { return false }
        let avail = buf.count - 4
        for nameLen in [0x0C, 0x10, 0x14, 0x18, 0x1E, 0x20, 0x100] {
            let esz = nameLen + 8
            let hdrEnd = 4 + countU * Int64(esz)
            if hdrEnd > len { continue }
            if countU >= 2 && avail >= esz * 2 {
                let nameKey = buf[4 + nameLen - 1]
                var nameOk = true
                var hasChar = false
                for j in 0..<nameLen {
                    let dec = buf[4 + j] ^ nameKey
                    if dec == 0 { break }
                    if dec < 0x20 || dec == 0x7F { nameOk = false; break }
                    hasChar = true
                }
                if !nameOk || !hasChar { continue }
                let a0 = Int64(readLe32(buf, 4 + nameLen))
                let b0 = Int64(readLe32(buf, 4 + nameLen + 4))
                let a1 = Int64(readLe32(buf, 4 + esz + nameLen))
                let b1 = Int64(readLe32(buf, 4 + esz + nameLen + 4))
                for offsetFirst in [false, true] {
                    let rawOff0 = offsetFirst ? a0 : b0
                    let rawSz0 = offsetFirst ? b0 : a0
                    let rawOff1 = offsetFirst ? a1 : b1
                    let rawSz1 = offsetFirst ? b1 : a1
                    let offKey = rawOff0 ^ hdrEnd
                    let off1 = rawOff1 ^ offKey
                    if off1 < hdrEnd || off1 > len { continue }
                    let sz0 = off1 - hdrEnd
                    let szKey = rawSz0 ^ sz0
                    let sz1 = rawSz1 ^ szKey
                    if off1 + sz1 <= len {
                        if countU == 2 && off1 + sz1 == len { return true }
                        if countU >= 3 && avail >= esz * 3 {
                            let rawOff2 = Int64(readLe32(buf, 4 + esz * 2 + nameLen + (offsetFirst ? 0 : 4)))
                            let off2 = rawOff2 ^ offKey
                            if off2 == off1 + sz1 && off2 <= len { return true }
                        }
                    }
                }
            } else if countU == 1 && avail >= esz {
                if buf[4 + nameLen - 1] != 0 { continue }
                let a = Int64(readLe32(buf, 4 + nameLen))
                let b = Int64(readLe32(buf, 4 + nameLen + 4))
                if (b == hdrEnd && b + a == len) || (a == hdrEnd && a + b == len) { return true }
            }
        }
        return false
    }
}

struct CoverImageView: View {
    let gameID: String
    let accent: Color
    var maxPixelDimension: CGFloat = 480

    @State private var image: UIImage?

    init(gameID: String, accent: Color, maxPixelDimension: CGFloat = 480) {
        self.gameID = gameID
        self.accent = accent
        self.maxPixelDimension = maxPixelDimension
        _image = State(initialValue: ElfCatalog.cachedCoverImage(gameID: gameID))
    }

    var body: some View {
        Group {
            if let image {
                Image(uiImage: image)
                    .resizable()
                    .aspectRatio(contentMode: .fill)
            } else {
                ZStack {
                    accent.opacity(0.18)
                    Image(systemName: "gamecontroller.fill")
                        .font(.title)
                        .foregroundColor(accent)
                }
            }
        }
        .task(id: gameID) {
            if let cached = ElfCatalog.cachedCoverImage(gameID: gameID) {
                image = cached
                return
            }
            let loaded = await ElfCatalog.loadCoverImageAsync(gameID: gameID, maxPixelDimension: maxPixelDimension)
            if !Task.isCancelled {
                image = loaded
            }
        }
    }
}

private extension Character {
    var isASCIIAlnum: Bool {
        guard let ascii = asciiValue else { return false }
        return (0x30...0x39).contains(ascii) || (0x41...0x5A).contains(ascii) || (0x61...0x7A).contains(ascii)
    }
}
