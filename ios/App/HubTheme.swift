import SwiftUI
import UIKit

enum HubAppearance: String, CaseIterable, Identifiable {
    static let storageKey = "hub.appearance"

    case system, light, dark

    var id: String { rawValue }

    var colorScheme: ColorScheme? {
        switch self {
        case .system: return nil
        case .light: return .light
        case .dark: return .dark
        }
    }

    var interfaceStyle: UIUserInterfaceStyle {
        switch self {
        case .system: return .unspecified
        case .light: return .light
        case .dark: return .dark
        }
    }

    var titleKey: String {
        switch self {
        case .system: return "appearance.system"
        case .light: return "appearance.light"
        case .dark: return "appearance.dark"
        }
    }

    static var current: HubAppearance {
        HubAppearance(rawValue: UserDefaults.standard.string(forKey: storageKey) ?? "") ?? .system
    }
}

struct HubPaletteTokens {
    let background: UIColor
    let surface: UIColor
    let variant: UIColor
    let primary: UIColor
    let onPrimary: UIColor
    let primaryChip: UIColor
    let primaryChipBackground: UIColor
}

enum HubPalette: String, CaseIterable, Identifiable {
    case indigo, sakura, ocean, forest, amber, violet, custom

    static let storageKey = "hub.palette"
    static let customHexKey = "hub.customPaletteHex"
    static let defaultCustomHex = "#3F51B5"

    var id: String { rawValue }

    var titleKey: String {
        switch self {
        case .indigo: return "palette.indigo"
        case .sakura: return "palette.sakura"
        case .ocean: return "palette.ocean"
        case .forest: return "palette.forest"
        case .amber: return "palette.amber"
        case .violet: return "palette.violet"
        case .custom: return "palette.custom"
        }
    }

    static var current: HubPalette {
        let raw = UserDefaults.standard.string(forKey: storageKey) ?? HubPalette.indigo.rawValue
        return HubPalette(rawValue: raw) ?? .indigo
    }

    static var currentCustomHex: String {
        let raw = UserDefaults.standard.string(forKey: customHexKey) ?? defaultCustomHex
        return parseHex(raw).map(formatHex) ?? defaultCustomHex
    }

    static func currentTokens(isDark: Bool) -> HubPaletteTokens {
        current.tokens(isDark: isDark, customHex: currentCustomHex)
    }

    func tokens(isDark: Bool, customHex: String = HubPalette.currentCustomHex) -> HubPaletteTokens {
        switch self {
        case .indigo:
            return isDark
                ? HubPaletteTokens(
                    background: Self.rgb(0x0E1014), surface: Self.rgb(0x181B21), variant: Self.rgb(0x242832),
                    primary: Self.rgb(0xA9B6FF), onPrimary: Self.rgb(0x0F1A5C),
                    primaryChip: Self.rgb(0xC3CCFF), primaryChipBackground: Self.rgb(0x2B3568))
                : HubPaletteTokens(
                    background: Self.rgb(0xF3F4F8), surface: Self.rgb(0xFFFFFF), variant: Self.rgb(0xECEEF5),
                    primary: Self.rgb(0x3F51B5), onPrimary: Self.rgb(0xFFFFFF),
                    primaryChip: Self.rgb(0x2F3FA6), primaryChipBackground: Self.rgb(0xE4E7F8))
        case .sakura:
            return isDark
                ? HubPaletteTokens(
                    background: Self.rgb(0x140F12), surface: Self.rgb(0x1F181C), variant: Self.rgb(0x2D2228),
                    primary: Self.rgb(0xFFAFD0), onPrimary: Self.rgb(0x5E0D34),
                    primaryChip: Self.rgb(0xFFD8E7), primaryChipBackground: Self.rgb(0x56203B))
                : HubPaletteTokens(
                    background: Self.rgb(0xFAF2F5), surface: Self.rgb(0xFFFFFF), variant: Self.rgb(0xF4E6EC),
                    primary: Self.rgb(0xC43E78), onPrimary: Self.rgb(0xFFFFFF),
                    primaryChip: Self.rgb(0x9A2258), primaryChipBackground: Self.rgb(0xFBDCE9))
        case .ocean:
            return isDark
                ? HubPaletteTokens(
                    background: Self.rgb(0x0D1318), surface: Self.rgb(0x161F27), variant: Self.rgb(0x212E3A),
                    primary: Self.rgb(0x8AD0FF), onPrimary: Self.rgb(0x00344F),
                    primaryChip: Self.rgb(0xC7E7FF), primaryChipBackground: Self.rgb(0x123B58))
                : HubPaletteTokens(
                    background: Self.rgb(0xF0F6FA), surface: Self.rgb(0xFFFFFF), variant: Self.rgb(0xE3EEF5),
                    primary: Self.rgb(0x0277BD), onPrimary: Self.rgb(0xFFFFFF),
                    primaryChip: Self.rgb(0x01579B), primaryChipBackground: Self.rgb(0xD7ECFB))
        case .forest:
            return isDark
                ? HubPaletteTokens(
                    background: Self.rgb(0x0E1411), surface: Self.rgb(0x17201B), variant: Self.rgb(0x223029),
                    primary: Self.rgb(0x8EDDB5), onPrimary: Self.rgb(0x003822),
                    primaryChip: Self.rgb(0xC0F3D8), primaryChipBackground: Self.rgb(0x14422E))
                : HubPaletteTokens(
                    background: Self.rgb(0xF1F7F4), surface: Self.rgb(0xFFFFFF), variant: Self.rgb(0xE3EFE9),
                    primary: Self.rgb(0x287A56), onPrimary: Self.rgb(0xFFFFFF),
                    primaryChip: Self.rgb(0x185B3E), primaryChipBackground: Self.rgb(0xD5EFE2))
        case .amber:
            return isDark
                ? HubPaletteTokens(
                    background: Self.rgb(0x15120D), surface: Self.rgb(0x201B14), variant: Self.rgb(0x30271C),
                    primary: Self.rgb(0xFFB95C), onPrimary: Self.rgb(0x482900),
                    primaryChip: Self.rgb(0xFFE0B2), primaryChipBackground: Self.rgb(0x53360B))
                : HubPaletteTokens(
                    background: Self.rgb(0xFAF5EE), surface: Self.rgb(0xFFFFFF), variant: Self.rgb(0xF3E9DC),
                    primary: Self.rgb(0xA66000), onPrimary: Self.rgb(0xFFFFFF),
                    primaryChip: Self.rgb(0x7C4500), primaryChipBackground: Self.rgb(0xFCE5C5))
        case .violet:
            return isDark
                ? HubPaletteTokens(
                    background: Self.rgb(0x120F17), surface: Self.rgb(0x1C1824), variant: Self.rgb(0x292336),
                    primary: Self.rgb(0xD2BCFF), onPrimary: Self.rgb(0x3A1970),
                    primaryChip: Self.rgb(0xEADDFF), primaryChipBackground: Self.rgb(0x462B78))
                : HubPaletteTokens(
                    background: Self.rgb(0xF5F2FA), surface: Self.rgb(0xFFFFFF), variant: Self.rgb(0xECE5F6),
                    primary: Self.rgb(0x6E46B8), onPrimary: Self.rgb(0xFFFFFF),
                    primaryChip: Self.rgb(0x512DA8), primaryChipBackground: Self.rgb(0xE6DCFB))
        case .custom:
            let seed = Self.parseHex(customHex) ?? Self.rgb(0x3F51B5)
            return Self.deriveCustomTokens(seed: seed, isDark: isDark)
        }
    }

    static func parseHex(_ raw: String) -> UIColor? {
        var cleaned = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if cleaned.hasPrefix("#") { cleaned.removeFirst() }
        if cleaned.count == 3 {
            cleaned = cleaned.map { "\($0)\($0)" }.joined()
        }
        guard cleaned.count == 6, let value = UInt32(cleaned, radix: 16) else { return nil }
        return rgb(value)
    }

    static func formatHex(_ color: UIColor) -> String {
        var r: CGFloat = 0, g: CGFloat = 0, b: CGFloat = 0, a: CGFloat = 0
        guard color.getRed(&r, green: &g, blue: &b, alpha: &a) else { return defaultCustomHex }
        return String(
            format: "#%02X%02X%02X",
            Int(round(max(0, min(1, r)) * 255)),
            Int(round(max(0, min(1, g)) * 255)),
            Int(round(max(0, min(1, b)) * 255))
        )
    }

    static func rgb(_ value: UInt32) -> UIColor {
        UIColor(
            red: CGFloat((value >> 16) & 255) / 255,
            green: CGFloat((value >> 8) & 255) / 255,
            blue: CGFloat(value & 255) / 255,
            alpha: 1
        )
    }

    private static func deriveCustomTokens(seed: UIColor, isDark: Bool) -> HubPaletteTokens {
        var h: CGFloat = 0, s: CGFloat = 0, v: CGFloat = 0, a: CGFloat = 0
        seed.getHue(&h, saturation: &s, brightness: &v, alpha: &a)
        let isNeutral = s < 0.08
        let tintSat = isNeutral ? s : max(0.30, min(0.85, s))

        if !isDark {
            let primary = tuneLightPrimary(hue: h, rawSat: s, rawVal: v, original: seed)
            let onPrimary = contrastOn(primary)
            let hueTint = UIColor(hue: h, saturation: tintSat, brightness: 0.90, alpha: 1)
            let bg = blend(rgb(0xF5F6F9), hueTint, ratio: isNeutral ? 0.02 : 0.06)
            let surface = UIColor.white
            let variant = blend(rgb(0xECEEF3), hueTint, ratio: isNeutral ? 0.04 : 0.12)
            let chipBg = blend(.white, primary, ratio: 0.17)
            let chipFg = blend(primary, .black, ratio: 0.24)
            return HubPaletteTokens(
                background: bg, surface: surface, variant: variant,
                primary: primary, onPrimary: onPrimary,
                primaryChip: chipFg, primaryChipBackground: chipBg
            )
        } else {
            let darkPrimarySat = isNeutral ? s : max(0.28, min(0.54, s))
            let primary = UIColor(hue: h, saturation: darkPrimarySat, brightness: 0.92, alpha: 1)
            let onPrimary = UIColor(hue: h, saturation: isNeutral ? s : max(0.45, min(0.85, s)), brightness: 0.28, alpha: 1)
            let darkHue = UIColor(hue: h, saturation: isNeutral ? 0 : 0.48, brightness: 0.26, alpha: 1)
            let bg = blend(rgb(0x0E1014), darkHue, ratio: isNeutral ? 0.02 : 0.18)
            let surface = blend(rgb(0x181B21), darkHue, ratio: isNeutral ? 0.03 : 0.20)
            let variant = blend(rgb(0x242832), darkHue, ratio: isNeutral ? 0.04 : 0.24)
            let chipBg = blend(rgb(0x1A1E26), primary, ratio: 0.28)
            let chipFg = blend(primary, .white, ratio: 0.42)
            return HubPaletteTokens(
                background: bg, surface: surface, variant: variant,
                primary: primary, onPrimary: onPrimary,
                primaryChip: chipFg, primaryChipBackground: chipBg
            )
        }
    }

    private static func tuneLightPrimary(hue: CGFloat, rawSat: CGFloat, rawVal: CGFloat, original: UIColor) -> UIColor {
        if contrastRatio(original, .white) >= 4.2 && rawVal >= 0.20 {
            return original
        }
        var targetV = min(rawVal, 0.72)
        let targetS = rawSat < 0.08 ? rawSat : max(rawSat, 0.45)
        for _ in 0..<8 {
            let candidate = UIColor(hue: hue, saturation: targetS, brightness: max(0.18, targetV), alpha: 1)
            if contrastRatio(candidate, .white) >= 4.2 { return candidate }
            targetV -= 0.08
        }
        return UIColor(hue: hue, saturation: targetS, brightness: 0.24, alpha: 1)
    }

    private static func relativeLuminance(_ color: UIColor) -> CGFloat {
        var r: CGFloat = 0, g: CGFloat = 0, b: CGFloat = 0, a: CGFloat = 0
        color.getRed(&r, green: &g, blue: &b, alpha: &a)
        func linear(_ c: CGFloat) -> CGFloat {
            c <= 0.03928 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4)
        }
        return 0.2126 * linear(r) + 0.7152 * linear(g) + 0.0722 * linear(b)
    }

    private static func contrastRatio(_ c1: UIColor, _ c2: UIColor) -> CGFloat {
        let l1 = relativeLuminance(c1)
        let l2 = relativeLuminance(c2)
        return (max(l1, l2) + 0.05) / (min(l1, l2) + 0.05)
    }

    private static func contrastOn(_ bg: UIColor) -> UIColor {
        relativeLuminance(bg) > 0.45 ? .black : .white
    }

    private static func blend(_ base: UIColor, _ tint: UIColor, ratio: CGFloat) -> UIColor {
        var r1: CGFloat = 0, g1: CGFloat = 0, b1: CGFloat = 0, a1: CGFloat = 0
        var r2: CGFloat = 0, g2: CGFloat = 0, b2: CGFloat = 0, a2: CGFloat = 0
        base.getRed(&r1, green: &g1, blue: &b1, alpha: &a1)
        tint.getRed(&r2, green: &g2, blue: &b2, alpha: &a2)
        let t = max(0, min(1, ratio))
        return UIColor(
            red: r1 * (1 - t) + r2 * t,
            green: g1 * (1 - t) + g2 * t,
            blue: b1 * (1 - t) + b2 * t,
            alpha: 1
        )
    }
}

enum HubTheme {
    private static func dynamic(_ selector: @escaping (HubPaletteTokens) -> UIColor) -> Color {
        Color(UIColor { traits in
            selector(HubPalette.currentTokens(isDark: traits.userInterfaceStyle == .dark))
        })
    }

    static let background = dynamic(\.background)
    static let surface = dynamic(\.surface)
    static let variant = dynamic(\.variant)
    static let primary = dynamic(\.primary)
    static let onPrimary = dynamic(\.onPrimary)
    static let primaryChip = dynamic(\.primaryChip)
    static let primaryChipBackground = dynamic(\.primaryChipBackground)
    static let primaryText = Color(UIColor.label)
    static let secondary = Color(UIColor.secondaryLabel)
    static let danger = Color(UIColor.systemRed)
    static let success = Color(UIColor.systemGreen)
    static let warning = Color(UIColor.systemOrange)

    static func accentColor(hex: String) -> Color {
        Color(HubPalette.parseHex(hex) ?? HubPalette.rgb(0x3F51B5))
    }

    static func applyWindowTransition() {
        guard let scene = UIApplication.shared.connectedScenes
            .compactMap({ $0 as? UIWindowScene })
            .first(where: { $0.activationState == .foregroundActive }),
              let window = scene.windows.first(where: { $0.isKeyWindow && $0.windowLevel == .normal })
                ?? scene.windows.first(where: { $0.windowLevel == .normal }) else {
            return
        }
        let style = HubAppearance.current.interfaceStyle
        if let snapshot = window.snapshotView(afterScreenUpdates: false) {
            snapshot.frame = window.bounds
            snapshot.isUserInteractionEnabled = false
            window.addSubview(snapshot)
            window.overrideUserInterfaceStyle = style
            applyNavigationBarAppearance()
            UIView.animate(withDuration: 0.24, delay: 0, options: [.curveEaseInOut, .allowUserInteraction]) {
                snapshot.alpha = 0
            } completion: { _ in
                snapshot.removeFromSuperview()
            }
        } else {
            window.overrideUserInterfaceStyle = style
            applyNavigationBarAppearance()
        }
    }

    static func applyNavigationBarAppearance() {
        let appearance = UINavigationBarAppearance()
        appearance.configureWithDefaultBackground()
        appearance.backgroundColor = UIColor { traits in
            HubPalette.currentTokens(isDark: traits.userInterfaceStyle == .dark).background.withAlphaComponent(0.95)
        }
        UINavigationBar.appearance().standardAppearance = appearance
        UINavigationBar.appearance().scrollEdgeAppearance = appearance
        UINavigationBar.appearance().tintColor = UIColor { traits in
            HubPalette.currentTokens(isDark: traits.userInterfaceStyle == .dark).primary
        }
        UITableView.appearance().backgroundColor = UIColor { traits in
            HubPalette.currentTokens(isDark: traits.userInterfaceStyle == .dark).background
        }
    }
}

private struct HubThemeRevisionKey: EnvironmentKey {
    static let defaultValue = 0
}

extension EnvironmentValues {
    var hubThemeRevision: Int {
        get { self[HubThemeRevisionKey.self] }
        set { self[HubThemeRevisionKey.self] = newValue }
    }
}

struct HubAppearanceModifier: ViewModifier {
    @AppStorage(HubAppearance.storageKey) private var appearanceRaw = HubAppearance.system.rawValue
    @AppStorage(HubPalette.storageKey) private var paletteRaw = HubPalette.indigo.rawValue
    @AppStorage(HubPalette.customHexKey) private var customHex = HubPalette.defaultCustomHex
    @State private var revision = 0

    private var appearance: HubAppearance {
        HubAppearance(rawValue: appearanceRaw) ?? .system
    }

    func body(content: Content) -> some View {
        content
            .preferredColorScheme(appearance.colorScheme)
            .accentColor(HubTheme.primary)
            .environment(\.hubThemeRevision, revision)
            .onAppear {
                HubTheme.applyNavigationBarAppearance()
                applyStyleWithoutAnimation()
            }
            .onChange(of: appearanceRaw) { _ in
                revision += 1
                HubTheme.applyWindowTransition()
            }
            .onChange(of: paletteRaw) { _ in
                revision += 1
                HubTheme.applyWindowTransition()
            }
            .onChange(of: customHex) { _ in
                revision += 1
                HubTheme.applyWindowTransition()
            }
    }

    private func applyStyleWithoutAnimation() {
        let style = appearance.interfaceStyle
        for scene in UIApplication.shared.connectedScenes {
            guard let windowScene = scene as? UIWindowScene else { continue }
            for window in windowScene.windows where window.windowLevel == .normal {
                window.overrideUserInterfaceStyle = style
            }
        }
    }
}

struct HubCardModifier: ViewModifier {
    func body(content: Content) -> some View {
        content
            .padding(16)
            .background(
                RoundedRectangle(cornerRadius: 16, style: .continuous)
                    .fill(HubTheme.surface)
            )
            .overlay(
                RoundedRectangle(cornerRadius: 16, style: .continuous)
                    .strokeBorder(Color.primary.opacity(0.06), lineWidth: 1)
            )
    }
}

extension View {
    func hubCard() -> some View {
        modifier(HubCardModifier())
    }
}

struct ActivityShareSheet: UIViewControllerRepresentable {
    let items: [Any]

    func makeUIViewController(context: Context) -> UIActivityViewController {
        UIActivityViewController(activityItems: items, applicationActivities: nil)
    }

    func updateUIViewController(_ uiViewController: UIActivityViewController, context: Context) {}
}
