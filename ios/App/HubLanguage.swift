import CoreFoundation
import Foundation

enum HubLanguage: String, CaseIterable, Identifiable {
    static let storageKey = "hub.language"

    case system
    case english = "en"
    case japanese = "ja"
    case simplifiedChinese = "zh-Hans"

    var id: String { rawValue }

    var titleKey: String {
        switch self {
        case .system: return "language.system"
        case .english: return "language.en"
        case .japanese: return "language.ja"
        case .simplifiedChinese: return "language.zh"
        }
    }

    var nativeLabel: String {
        switch self {
        case .system: return hubText("language.system")
        case .english: return "English"
        case .japanese: return "日本語"
        case .simplifiedChinese: return "简体中文"
        }
    }

    static var current: HubLanguage {
        HubLanguage(rawValue: UserDefaults.standard.string(forKey: storageKey) ?? "") ?? .system
    }

    func resolved(preferredLanguages: [String] = Locale.preferredLanguages) -> HubLanguage {
        guard self == .system else { return self }
        for language in preferredLanguages {
            switch Locale(identifier: language).languageCode {
            case "zh": return .simplifiedChinese
            case "ja": return .japanese
            case "en": return .english
            default: continue
            }
        }
        return .english
    }

    var locale: Locale {
        Locale(identifier: resolved().rawValue)
    }

    private static let bundleCacheLock = NSLock()
    private static var bundleCache: [String: Bundle] = [:]

    private static func localizedBundle(for lang: String, in bundle: Bundle) -> Bundle {
        let key = "\(bundle.bundlePath)|\(lang)"
        bundleCacheLock.lock()
        if let cached = bundleCache[key] {
            bundleCacheLock.unlock()
            return cached
        }
        bundleCacheLock.unlock()

        let lprojURL = bundle.url(forResource: lang, withExtension: "lproj")
            ?? bundle.url(forResource: "en", withExtension: "lproj")
        let resolvedBundle = lprojURL.flatMap(Bundle.init(url:)) ?? bundle

        bundleCacheLock.lock()
        bundleCache[key] = resolvedBundle
        bundleCacheLock.unlock()
        return resolvedBundle
    }

    func text(_ key: String, arguments: [CVarArg] = [], bundle: Bundle = .main) -> String {
        let lang = resolved().rawValue
        let localizedBundle = Self.localizedBundle(for: lang, in: bundle)
        let format = localizedBundle.localizedString(forKey: key, value: key, table: nil)
        return arguments.isEmpty ? format : String(format: format, locale: locale, arguments: arguments)
    }
}

func hubText(_ key: String, _ arguments: CVarArg...) -> String {
    HubLanguage.current.text(key, arguments: arguments)
}

enum CjkTextCodec {
    static let gbk = CFStringConvertEncodingToNSStringEncoding(CFStringEncoding(CFStringEncodings.GBK_95.rawValue))
    static let sjis = String.Encoding.shiftJIS.rawValue
    private static let gb18030 = CFStringConvertEncodingToNSStringEncoding(CFStringEncoding(CFStringEncodings.GB_18030_2000.rawValue))
    private static let cp932 = CFStringConvertEncodingToNSStringEncoding(CFStringConvertWindowsCodepageToEncoding(932))

    private static func isAsciiLetter(_ b: UInt8) -> Bool {
        (0x41...0x5A).contains(b) || (0x61...0x7A).contains(b)
    }

    private static func isCp1252PunctOrAccented(_ b: UInt8) -> Bool {
        b == 0x85 || (0x91...0x94).contains(b) || b == 0x96 || b == 0x97 || b == 0x99 ||
            b == 0xA9 || b == 0xAE || b == 0xB0 ||
            ((0xC0...0xFF).contains(b) && b != 0xD7 && b != 0xF7)
    }

    static func looksLikeCp1252(_ rawBytes: [UInt8], sjisStrict: String?, gbkStrict: String?) -> Bool {
        var highCount = 0
        var hasAdjacentHigh = false
        var asciiLetters = 0
        var allIsolated = true
        for i in rawBytes.indices {
            let b = rawBytes[i]
            if b < 0x80 {
                if isAsciiLetter(b) { asciiLetters += 1 }
                continue
            }
            highCount += 1
            let prev: Int = i > 0 ? Int(rawBytes[i - 1]) : -1
            let next: Int = i + 1 < rawBytes.count ? Int(rawBytes[i + 1]) : -1
            if prev >= 0x80 || next >= 0x80 {
                hasAdjacentHigh = true
                allIsolated = false
            }
            if !isCp1252PunctOrAccented(b) {
                allIsolated = false
            }
        }
        guard highCount > 0 else { return false }
        if sjisStrict == nil && gbkStrict == nil {
            return allIsolated || (asciiLetters >= 2 && !hasAdjacentHigh)
        }
        if !hasAdjacentHigh && allIsolated && asciiLetters >= 2 {
            if let sjisCandidate = sjisStrict {
                let hasKana = sjisCandidate.unicodeScalars.contains {
                    (0x3041...0x309F).contains($0.value) || (0x30A1...0x30FF).contains($0.value)
                }
                if !hasKana { return true }
            } else {
                return true
            }
        }
        return false
    }

    static func lossyIconvDecode(_ data: Data, encoding: String) -> String? {
        data.withUnsafeBytes { (raw: UnsafeRawBufferPointer) -> String? in
            guard let ptr = raw.bindMemory(to: UInt8.self).baseAddress else { return "" }
            guard let decoded = elfhub_decode_legacy_text(ptr, data.count, encoding) else { return nil }
            defer { free(decoded) }
            return String(cString: decoded)
        }
    }

    static func decodeBestCjkText(_ data: Data, preferGbkOnTie: Bool = true) -> String {
        if let utf8 = String(data: data, encoding: .utf8) {
            return utf8
        }
        let bytes = Array(data)
        let sjisStrict = String(data: data, encoding: String.Encoding(rawValue: sjis))
            ?? String(data: data, encoding: String.Encoding(rawValue: cp932))
        let gbkStrict = String(data: data, encoding: String.Encoding(rawValue: gbk))
            ?? String(data: data, encoding: String.Encoding(rawValue: gb18030))

        if looksLikeCp1252(bytes, sjisStrict: sjisStrict, gbkStrict: gbkStrict),
           let cp1252 = String(data: data, encoding: .windowsCP1252) {
            return cp1252
        }

        let japanese = sjisStrict
            ?? lossyIconvDecode(data, encoding: "SHIFT_JIS")
            ?? "\u{FFFD}"
        let chinese = gbkStrict
            ?? lossyIconvDecode(data, encoding: "GBK")
            ?? "\u{FFFD}"

        func score(_ text: String) -> Int {
            text.unicodeScalars.reduce(0) { acc, scalar in
                switch scalar.value {
                case 0xFFFD: return acc - 25
                case 0x3041...0x309F, 0x30A1...0x30FF: return acc + 4
                case 0xFF61...0xFF9F: return acc - 6
                case 0xFF01...0xFF5E: return acc + 2
                case 0x4E00...0x9FFF: return acc + 1
                default: return acc
                }
            }
        }

        let sjisScore = score(japanese) + (sjisStrict != nil ? 4 : 0)
        let gbkScore = score(chinese) + (gbkStrict != nil ? 4 : 0)
        if sjisScore > gbkScore { return japanese }
        if gbkScore > sjisScore { return chinese }
        return preferGbkOnTie ? chinese : japanese
    }

    static func repairSjisAsGbkMojibake(_ text: String) -> String {
        guard !text.isEmpty, text.unicodeScalars.contains(where: { $0.value >= 0x80 }) else {
            return text
        }
        let hasKana = text.unicodeScalars.contains {
            (0x3041...0x309F).contains($0.value) || (0x30A1...0x30FF).contains($0.value)
        }
        if hasKana { return text }
        guard let gbkBytes = text.data(using: String.Encoding(rawValue: gbk)),
              let sjis = String(data: gbkBytes, encoding: String.Encoding(rawValue: sjis))
                ?? String(data: gbkBytes, encoding: String.Encoding(rawValue: cp932)) else {
            return text
        }
        let sjisKana = sjis.unicodeScalars.filter {
            (0x3041...0x309F).contains($0.value) || (0x30A1...0x30FF).contains($0.value)
        }.count
        let sjisHalfWidth = sjis.unicodeScalars.filter { (0xFF61...0xFF9F).contains($0.value) }.count
        if sjisKana >= 2 && sjisHalfWidth == 0 && !sjis.contains("\u{FFFD}") {
            return sjis
        }
        return text
    }

    static func normalizeArchiveRelativePath(_ rawBytes: Data) -> String? {
        let decoded = repairSjisAsGbkMojibake(decodeBestCjkText(rawBytes, preferGbkOnTie: false))
        guard !decoded.isEmpty, !decoded.contains("\0") else { return nil }
        let unified = decoded.replacingOccurrences(of: "\\", with: "/")
        var cleaned = unified
        while cleaned.hasPrefix("/") { cleaned.removeFirst() }
        if cleaned.count >= 2 {
            let second = cleaned[cleaned.index(after: cleaned.startIndex)]
            if second == ":" { return nil }
        }
        let segments = cleaned.split(separator: "/", omittingEmptySubsequences: true)
        var safe: [String] = []
        for seg in segments {
            let s = String(seg)
            if s == "." { continue }
            if s == ".." { return nil }
            safe.append(s)
        }
        guard !safe.isEmpty else { return nil }
        return safe.joined(separator: "/")
    }
}
