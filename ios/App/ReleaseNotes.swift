import Foundation
import SwiftUI

enum ReleaseNotes {
    struct Line: Sendable, Equatable {
        let content: String
        var heading = false
        var marker: String?
        var code = false
    }

    private static func fenceDelimiter(_ start: Substring) -> Substring? {
        guard let first = start.first, first == "`" || first == "~" else { return nil }
        let delimiter = start.prefix { $0 == first }
        guard delimiter.count >= 3, first == "~" || !start[delimiter.endIndex...].contains("`") else {
            return nil
        }
        return delimiter
    }

    private static func indentation(_ text: Substring, from column: Int = 0) -> (rest: Substring, column: Int) {
        var column = column
        let prefix = text.prefix { $0 == " " || $0 == "\t" }
        for character in prefix {
            column += character == "\t" ? 4 - column % 4 : 1
        }
        return (text[prefix.endIndex...], column)
    }

    static func lines(_ notes: String, sectionTitle: String? = nil) -> [Line] {
        var result: [Line] = []
        var fence: (delimiter: Substring, marker: String?, maxIndent: Int)?
        var code: [Substring] = []
        for raw in notes.split(omittingEmptySubsequences: false, whereSeparator: \.isNewline) {
            let (start, indent) = indentation(raw)
            if let opening = fence {
                if indent <= opening.maxIndent, start.hasPrefix(opening.delimiter),
                   start.drop(while: { $0 == opening.delimiter.first }).allSatisfy(\.isWhitespace) {
                    result.append(Line(content: code.joined(separator: "\n"), marker: opening.marker, code: true))
                    code.removeAll()
                    fence = nil
                } else {
                    code.append(raw)
                }
                continue
            }
            if indent <= 3, let delimiter = fenceDelimiter(start) {
                fence = (delimiter, nil, 3)
                continue
            }
            let text = raw.trimmingCharacters(in: .whitespaces)
            guard !text.isEmpty else { continue }
            let hashes = text.prefix { $0 == "#" }
            if (1...6).contains(hashes.count), text.dropFirst(hashes.count).first?.isWhitespace == true {
                let title = text.dropFirst(hashes.count).trimmingCharacters(in: .whitespaces)
                if result.isEmpty && title == sectionTitle { continue }
                result.append(Line(content: title, heading: true))
                continue
            }

            let token = text.prefix { !$0.isWhitespace }
            let digits = token.dropLast()
            let marker: String?
            if token == "-" || token == "*" || token == "+" {
                marker = "•"
            } else if (token.last == "." || token.last == ")"), (1...9).contains(digits.count),
                      digits.allSatisfy({ $0.isASCII && $0.isNumber }) {
                marker = String(token)
            } else {
                marker = nil
            }
            if let marker, token.endIndex < text.endIndex {
                let label = String(raw.prefix(while: \.isWhitespace)) + marker
                let remainder = text[token.endIndex...]
                let markerEnd = indent + token.count
                let (content, contentColumn) = indentation(remainder, from: markerEnd)
                if contentColumn - markerEnd <= 4, let delimiter = fenceDelimiter(content) {
                    fence = (delimiter, label, contentColumn + 3)
                } else {
                    result.append(Line(content: remainder.trimmingCharacters(in: .whitespaces), marker: label))
                }
            } else {
                result.append(Line(content: text))
            }
        }
        if let opening = fence {
            result.append(Line(content: code.joined(separator: "\n"), marker: opening.marker, code: true))
        }
        return result
    }

    // Keep the whole note, including list labels, in one selectable Text.
    static func formatted(_ lines: [Line]) -> AttributedString {
        var result = AttributedString()
        for (index, line) in lines.enumerated() {
            if index > 0 { result.append(AttributedString(line.heading ? "\n\n" : "\n")) }
            if let marker = line.marker { result.append(AttributedString(marker + " ")) }
            if line.code {
                var code = AttributedString(line.content)
                code.inlinePresentationIntent = .code
                result.append(code)
            } else {
                result.append(inline(line.content, heading: line.heading))
            }
        }
        return result
    }

    static func inline(_ source: String, heading: Bool = false) -> AttributedString {
        guard let parsed = try? AttributedString(markdown: source, options: .init(
            interpretedSyntax: .inlineOnlyPreservingWhitespace
        )) else { return AttributedString(source) }

        // Release text is remote. Keep inline styling and http(s) web links only.
        var result = AttributedString()
        for run in parsed.runs {
            var span = AttributedString(String(parsed[run.range].characters))
            var intent = run.inlinePresentationIntent ?? []
            if heading { intent.insert(.stronglyEmphasized) }
            if !intent.isEmpty { span.inlinePresentationIntent = intent }
            if let link = run.link, let scheme = link.scheme?.lowercased(),
               (scheme == "https" || scheme == "http"), link.host?.isEmpty == false {
                span.link = link
            }
            result.append(span)
        }
        return result
    }
}

struct ReleaseNotesView: View {
    let notes: String
    var sectionTitle: String?
    var fallback = ""

    var body: some View {
        let lines = ReleaseNotes.lines(notes, sectionTitle: sectionTitle)
        Text(lines.isEmpty ? AttributedString(fallback) : ReleaseNotes.formatted(lines))
            .lineSpacing(4)
    }
}
