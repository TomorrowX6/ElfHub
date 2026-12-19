import Foundation

enum ElfSdlKey {
    static let returnKey: Int32 = 13
    static let escape: Int32 = 27
    static let backspace: Int32 = 8
    static let tab: Int32 = 9
    static let space: Int32 = 32
    static let a: Int32 = 97
    static let d: Int32 = 100
    static let s: Int32 = 115
    static let w: Int32 = 119
    static let x: Int32 = 120
    static let z: Int32 = 122

    static let scancodeMask: Int32 = 0x4000_0000
    static let f1: Int32 = scancodeMask | 58
    static let f2: Int32 = scancodeMask | 59
    static let f3: Int32 = scancodeMask | 60
    static let f4: Int32 = scancodeMask | 61
    static let f5: Int32 = scancodeMask | 62
    static let f6: Int32 = scancodeMask | 63
    static let pageUp: Int32 = scancodeMask | 75
    static let pageDown: Int32 = scancodeMask | 78
    static let right: Int32 = scancodeMask | 79
    static let left: Int32 = scancodeMask | 80
    static let down: Int32 = scancodeMask | 81
    static let up: Int32 = scancodeMask | 82
    static let lctrl: Int32 = scancodeMask | 224
    static let lshift: Int32 = scancodeMask | 225
    static let lalt: Int32 = scancodeMask | 226

    static let mouseLeft: Int32 = 1
    static let mouseMiddle: Int32 = 2
    static let mouseRight: Int32 = 3

    struct NamedKey: Identifiable, Hashable {
        let code: Int32
        let label: String
        var id: Int32 { code }
    }

    static let commonKeys: [NamedKey] = [
        NamedKey(code: returnKey, label: "Enter"),
        NamedKey(code: space, label: "Space"),
        NamedKey(code: escape, label: "Esc"),
        NamedKey(code: lctrl, label: "Ctrl"),
        NamedKey(code: lshift, label: "Shift"),
        NamedKey(code: lalt, label: "Alt"),
        NamedKey(code: backspace, label: "Backspace"),
        NamedKey(code: tab, label: "Tab"),
        NamedKey(code: up, label: "Up"),
        NamedKey(code: down, label: "Down"),
        NamedKey(code: left, label: "Left"),
        NamedKey(code: right, label: "Right"),
        NamedKey(code: pageUp, label: "Page Up"),
        NamedKey(code: pageDown, label: "Page Down"),
        NamedKey(code: z, label: "Z"),
        NamedKey(code: x, label: "X"),
        NamedKey(code: w, label: "W"),
        NamedKey(code: a, label: "A"),
        NamedKey(code: s, label: "S"),
        NamedKey(code: d, label: "D"),
        NamedKey(code: f1, label: "F1"),
        NamedKey(code: f2, label: "F2"),
        NamedKey(code: f5, label: "F5")
    ]

    static func label(for code: Int32) -> String {
        commonKeys.first { $0.code == code }?.label ?? "Key(\(code))"
    }
}

struct PadAction: Codable, Hashable, Sendable {
    enum Kind: String, Codable, CaseIterable, Identifiable, Sendable {
        case none
        case key
        case mouse
        case wheel
        case skip
        case autoMode
        case backlog
        case quickSave
        case quickLoad
        case menu
        case toggleTouch
        case toggleCursor
        case screenshot
        case toggleAbxy

        var id: String { rawValue }

        var titleKey: String {
            switch self {
            case .none: return "pad.action.none"
            case .key: return "pad.action.key"
            case .mouse: return "pad.action.mouse"
            case .wheel: return "pad.action.wheel"
            case .skip: return "pad.action.skip"
            case .autoMode: return "pad.action.auto"
            case .backlog: return "pad.action.backlog"
            case .quickSave: return "pad.action.quicksave"
            case .quickLoad: return "pad.action.quickload"
            case .menu: return "pad.action.menu"
            case .toggleTouch: return "pad.action.toggle_touch"
            case .toggleCursor: return "pad.action.toggle_cursor"
            case .screenshot: return "pad.action.screenshot"
            case .toggleAbxy: return "pad.action.toggle_abxy"
            }
        }
    }

    var kind: Kind = .none
    var code: Int32 = 0
    var toggle = false

    static func key(_ code: Int32, toggle: Bool = false) -> PadAction {
        PadAction(kind: .key, code: code, toggle: toggle)
    }

    static func mouse(_ button: Int32) -> PadAction {
        PadAction(kind: .mouse, code: button, toggle: false)
    }

    static func wheel(_ delta: Int32) -> PadAction {
        PadAction(kind: .wheel, code: delta, toggle: false)
    }
}

enum PadAxisMode: String, Codable, CaseIterable, Identifiable, Sendable {
    case none
    case cursor
    case arrows
    case wasd
    case wheel

    var id: String { rawValue }

    var titleKey: String {
        switch self {
        case .none: return "pad.axis.none"
        case .cursor: return "pad.axis.cursor"
        case .arrows: return "pad.axis.arrows"
        case .wasd: return "pad.axis.wasd"
        case .wheel: return "pad.axis.wheel"
        }
    }
}

struct PadControl: Codable, Identifiable, Hashable, Sendable {
    enum Shape: String, Codable, CaseIterable, Identifiable, Sendable {
        case round, square, pill
        var id: String { rawValue }
    }

    enum FaceSlot: String, Codable, CaseIterable, Hashable, Sendable {
        case a, b, x, y

        var paired: FaceSlot {
            switch self {
            case .a: return .b
            case .b: return .a
            case .x: return .y
            case .y: return .x
            }
        }
    }

    var id = UUID()
    var title: String
    var x: Double
    var y: Double
    var scale: Double = 1.0
    var visible: Bool = true
    var shape: Shape = .round
    var action: PadAction = PadAction()
    var axis: PadAxisMode?
    var faceSlot: FaceSlot? = nil

    var resolvedFaceSlot: FaceSlot? {
        if let faceSlot { return faceSlot }
        guard axis == nil else { return nil }
        switch title.trimmingCharacters(in: .whitespacesAndNewlines).uppercased() {
        case "A": return .a
        case "B": return .b
        case "X": return .x
        case "Y": return .y
        default: return nil
        }
    }
}

struct GamepadProfile: Codable, Equatable, Sendable {
    var touchEnabled: Bool = false
    var controllerEnabled: Bool = true
    var opacity: Double = 0.78
    var scale: Double = 1.0
    var cursorSpeed: Double = 1.0
    var deadZone: Double = 0.18
    var leftStick: PadAxisMode = .cursor
    var rightStick: PadAxisMode = .wheel
    var dpadMode: PadAxisMode = .arrows
    var swapFaceButtons: Bool = false
    var virtualNintendoLayout: Bool = false
    var rumbleEnabled: Bool = true
    var controls: [PadControl] = GamepadProfile.vnMousePreset
    var bindings: [String: PadAction] = GamepadProfile.defaultBindings

    private enum CodingKeys: String, CodingKey {
        case touchEnabled, controllerEnabled, opacity, scale, cursorSpeed, deadZone
        case leftStick, rightStick, dpadMode, swapFaceButtons, virtualNintendoLayout
        case rumbleEnabled, controls, bindings
    }

    init() {}

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        touchEnabled = try c.decodeIfPresent(Bool.self, forKey: .touchEnabled) ?? false
        controllerEnabled = try c.decodeIfPresent(Bool.self, forKey: .controllerEnabled) ?? true
        opacity = try c.decodeIfPresent(Double.self, forKey: .opacity) ?? 0.78
        scale = try c.decodeIfPresent(Double.self, forKey: .scale) ?? 1.0
        cursorSpeed = try c.decodeIfPresent(Double.self, forKey: .cursorSpeed) ?? 1.0
        deadZone = try c.decodeIfPresent(Double.self, forKey: .deadZone) ?? 0.18
        leftStick = try c.decodeIfPresent(PadAxisMode.self, forKey: .leftStick) ?? .cursor
        rightStick = try c.decodeIfPresent(PadAxisMode.self, forKey: .rightStick) ?? .wheel
        dpadMode = try c.decodeIfPresent(PadAxisMode.self, forKey: .dpadMode) ?? .arrows
        swapFaceButtons = try c.decodeIfPresent(Bool.self, forKey: .swapFaceButtons) ?? false
        virtualNintendoLayout = try c.decodeIfPresent(Bool.self, forKey: .virtualNintendoLayout) ?? false
        rumbleEnabled = try c.decodeIfPresent(Bool.self, forKey: .rumbleEnabled) ?? true
        controls = try c.decodeIfPresent([PadControl].self, forKey: .controls) ?? GamepadProfile.vnMousePreset
        bindings = try c.decodeIfPresent([String: PadAction].self, forKey: .bindings) ?? GamepadProfile.defaultBindings
    }

    static let physicalSlots: [String] = [
        "A", "B", "X", "Y", "L1", "R1", "L2", "R2", "L3", "R3", "Menu", "Options"
    ]

    static let defaultBindings: [String: PadAction] = [
        "A": .mouse(ElfSdlKey.mouseLeft),
        "B": .mouse(ElfSdlKey.mouseRight),
        "X": .key(ElfSdlKey.space),
        "Y": .key(ElfSdlKey.returnKey),
        "L1": .wheel(2),
        "R1": .wheel(-2),
        "L2": .key(ElfSdlKey.escape),
        "R2": PadAction(kind: .skip, code: 0, toggle: true),
        "L3": PadAction(kind: .toggleCursor),
        "R3": PadAction(kind: .screenshot),
        "Menu": PadAction(kind: .menu),
        "Options": PadAction(kind: .backlog)
    ]

    static var vnMousePreset: [PadControl] {
        [
            PadControl(title: "Skip", x: 0.84, y: 0.22, shape: .pill, action: PadAction(kind: .skip, toggle: true)),
            PadControl(title: "Esc", x: 0.93, y: 0.22, shape: .round, action: .key(ElfSdlKey.escape)),
            PadControl(title: "L", x: 0.86, y: 0.80, scale: 1.15, shape: .round, action: .mouse(ElfSdlKey.mouseLeft)),
            PadControl(title: "R", x: 0.94, y: 0.67, scale: 1.05, shape: .round, action: .mouse(ElfSdlKey.mouseRight)),
            PadControl(title: "Log", x: 0.78, y: 0.80, shape: .pill, action: PadAction(kind: .backlog)),
            PadControl(title: "＋", x: 0.12, y: 0.78, scale: 1.55, shape: .round, axis: .cursor)
        ]
    }

    static var rpgDungeonPreset: [PadControl] {
        [
            PadControl(title: "Esc", x: 0.93, y: 0.22, shape: .round, action: .key(ElfSdlKey.escape)),
            PadControl(title: "Skip", x: 0.83, y: 0.22, shape: .pill, action: PadAction(kind: .skip, toggle: true)),
            PadControl(title: "A", x: 0.86, y: 0.85, scale: 1.10, shape: .round, action: .key(ElfSdlKey.returnKey), faceSlot: .a),
            PadControl(title: "B", x: 0.94, y: 0.73, scale: 1.05, shape: .round, action: .key(ElfSdlKey.escape), faceSlot: .b),
            PadControl(title: "X", x: 0.78, y: 0.73, scale: 1.05, shape: .round, action: .key(ElfSdlKey.space), faceSlot: .x),
            PadControl(title: "Y", x: 0.86, y: 0.61, scale: 1.05, shape: .round, action: .mouse(ElfSdlKey.mouseLeft), faceSlot: .y),
            PadControl(title: "＋", x: 0.13, y: 0.77, scale: 1.65, shape: .square, axis: .arrows)
        ]
    }

    static var emptyPreset: [PadControl] { [] }

    /// Resolves face-button display titles and actions for ABXY (Xbox) vs BAYX (Nintendo) layout.
    func effectiveControl(_ control: PadControl) -> PadControl {
        if control.action.kind == .toggleAbxy {
            var shown = control
            shown.title = virtualNintendoLayout ? "BAYX" : "ABXY"
            return shown
        }
        guard virtualNintendoLayout,
              control.visible,
              let slot = control.resolvedFaceSlot,
              let paired = controls.first(where: { $0.visible && $0.resolvedFaceSlot == slot.paired }) else {
            return control
        }
        var shown = control
        shown.title = paired.title
        shown.action = paired.action
        return shown
    }

    func effectiveControls() -> [PadControl] {
        controls.filter(\.visible).map { effectiveControl($0) }
    }

    func binding(for slot: String) -> PadAction {
        bindings[slot] ?? PadAction()
    }
}

enum GamepadProfiles {
    private static func storageKey(_ gameID: String?) -> String {
        if let gameID {
            return "hub.gamepad.game." + HubPaths.sanitizeSlug(gameID)
        }
        return "hub.gamepad.global"
    }

    static func hasOverride(for gameID: String) -> Bool {
        UserDefaults.standard.data(forKey: storageKey(gameID)) != nil
    }

    static func load(for gameID: String?) -> GamepadProfile {
        if let data = UserDefaults.standard.data(forKey: storageKey(gameID)),
           let profile = try? JSONDecoder().decode(GamepadProfile.self, from: data) {
            return profile
        }
        if gameID != nil {
            return load(for: nil)
        }
        return GamepadProfile()
    }

    static func save(_ profile: GamepadProfile, for gameID: String?) {
        if let data = try? JSONEncoder().encode(profile) {
            UserDefaults.standard.set(data, forKey: storageKey(gameID))
        }
    }

    static func resetOverride(for gameID: String) {
        UserDefaults.standard.removeObject(forKey: storageKey(gameID))
    }
}
