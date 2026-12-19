import SwiftUI

struct GamepadEditorView: View {
    let gameID: String?
    var onSave: (() -> Void)? = nil

    @State private var profile = GamepadProfile()
    @State private var usesOverride = false
    @State private var selectedID: UUID?
    @State private var loaded = false
    @State private var isDraggingControl = false

    var body: some View {
        Form {
            if let gameID {
                Section {
                    Toggle(hubText("pad.per_game_override"), isOn: $usesOverride)
                        .onChange(of: usesOverride) { enabled in
                            if enabled {
                                GamepadProfiles.save(profile, for: gameID)
                            } else {
                                GamepadProfiles.resetOverride(for: gameID)
                                profile = GamepadProfiles.load(for: nil)
                            }
                            onSave?()
                        }
                }
            }

            Group {
                Section(hubText("pad.section_virtual")) {
                    Toggle(hubText("pad.show_virtual"), isOn: $profile.touchEnabled)

                    Picker(hubText("pad.virtual_face_layout"), selection: $profile.virtualNintendoLayout) {
                        Text(hubText("pad.layout_abxy")).tag(false)
                        Text(hubText("pad.layout_bayx")).tag(true)
                    }
                    .pickerStyle(.segmented)

                    VStack(alignment: .leading) {
                        HStack {
                            Text(hubText("pad.opacity"))
                            Spacer()
                            Text("\(Int(profile.opacity * 100))%").foregroundColor(HubTheme.secondary)
                        }
                        Slider(value: $profile.opacity, in: 0.2...1.0, step: 0.05)
                    }

                    VStack(alignment: .leading) {
                        HStack {
                            Text(hubText("pad.scale"))
                            Spacer()
                            Text(String(format: "%.1fx", profile.scale)).foregroundColor(HubTheme.secondary)
                        }
                        Slider(value: $profile.scale, in: 0.6...1.5, step: 0.1)
                    }

                    Menu(hubText("pad.presets")) {
                        Button(hubText("pad.preset_vn")) {
                            profile.controls = GamepadProfile.vnMousePreset
                            selectedID = nil
                        }
                        Button(hubText("pad.preset_rpg")) {
                            profile.controls = GamepadProfile.rpgDungeonPreset
                            selectedID = nil
                        }
                        Button(hubText("pad.preset_empty")) {
                            profile.controls = GamepadProfile.emptyPreset
                            selectedID = nil
                        }
                    }

                    layoutPreviewCanvas

                    HStack {
                        Button(hubText("pad.add_button")) {
                            let ctrl = PadControl(title: "A", x: 0.5, y: 0.5, action: .key(ElfSdlKey.returnKey))
                            profile.controls.append(ctrl)
                            selectedID = ctrl.id
                        }
                        Spacer()
                        Button(hubText("pad.add_stick")) {
                            let ctrl = PadControl(title: "＋", x: 0.22, y: 0.72, scale: 1.5, axis: .cursor)
                            profile.controls.append(ctrl)
                            selectedID = ctrl.id
                        }
                    }

                    if let sel = selectedID, let idx = profile.controls.firstIndex(where: { $0.id == sel }) {
                        controlEditor(control: $profile.controls[idx])
                        Button(hubText("pad.remove_control"), role: .destructive) {
                            profile.controls.removeAll { $0.id == sel }
                            selectedID = nil
                        }
                    }
                }

                Section(hubText("pad.section_controller")) {
                    Toggle(hubText("pad.enable_controller"), isOn: $profile.controllerEnabled)
                    Toggle(hubText("pad.swap_face"), isOn: $profile.swapFaceButtons)
                    Toggle(hubText("pad.rumble"), isOn: $profile.rumbleEnabled)

                    Picker(hubText("pad.left_stick"), selection: $profile.leftStick) {
                        ForEach(PadAxisMode.allCases) { mode in
                            Text(hubText(mode.titleKey)).tag(mode)
                        }
                    }
                    Picker(hubText("pad.right_stick"), selection: $profile.rightStick) {
                        ForEach(PadAxisMode.allCases) { mode in
                            Text(hubText(mode.titleKey)).tag(mode)
                        }
                    }
                    Picker(hubText("pad.dpad"), selection: $profile.dpadMode) {
                        ForEach(PadAxisMode.allCases) { mode in
                            Text(hubText(mode.titleKey)).tag(mode)
                        }
                    }

                    VStack(alignment: .leading) {
                        HStack {
                            Text(hubText("pad.cursor_speed"))
                            Spacer()
                            Text(String(format: "%.1fx", profile.cursorSpeed)).foregroundColor(HubTheme.secondary)
                        }
                        Slider(value: $profile.cursorSpeed, in: 0.4...2.5, step: 0.1)
                    }

                    ForEach(GamepadProfile.physicalSlots, id: \.self) { slot in
                        NavigationLink {
                            SlotBindingEditor(
                                slot: slot,
                                action: Binding(
                                    get: { profile.binding(for: slot) },
                                    set: { profile.bindings[slot] = $0; persist() }
                                )
                            )
                        } label: {
                            HStack {
                                Text(slot).font(.headline)
                                Spacer()
                                Text(actionSummary(profile.binding(for: slot)))
                                    .foregroundColor(HubTheme.secondary)
                            }
                        }
                    }
                }
            }
            .disabled(gameID != nil && !usesOverride)
        }
        .navigationTitle(hubText("pad.title"))
        .onAppear {
            guard !loaded else { return }
            profile = GamepadProfiles.load(for: gameID)
            usesOverride = gameID.map(GamepadProfiles.hasOverride(for:)) ?? false
            DispatchQueue.main.async {
                loaded = true
            }
        }
        .onChange(of: profile) { _ in
            guard loaded, !isDraggingControl else { return }
            persist()
        }
    }

    private func persist() {
        if let gameID {
            if usesOverride {
                GamepadProfiles.save(profile, for: gameID)
                onSave?()
            }
        } else {
            GamepadProfiles.save(profile, for: nil)
            onSave?()
        }
    }

    private var layoutPreviewCanvas: some View {
        GeometryReader { geo in
            ZStack {
                RoundedRectangle(cornerRadius: 12)
                    .fill(Color.black.opacity(0.85))
                Text(hubText("pad.drag_hint"))
                    .font(.caption2)
                    .foregroundColor(.white.opacity(0.45))

                ForEach($profile.controls) { $ctrl in
                    let side = min(56, 26 * ctrl.scale * profile.scale)
                    let width = ctrl.shape == .pill ? side * 1.45 : side
                    let isSelected = selectedID == ctrl.id
                    let shownTitle = profile.effectiveControl(ctrl).title
                    ZStack {
                        RoundedRectangle(cornerRadius: ctrl.shape == .square ? 6 : side / 2)
                            .fill(isSelected ? HubTheme.primary.opacity(0.85) : Color.white.opacity(0.24 * profile.opacity))
                            .overlay(
                                RoundedRectangle(cornerRadius: ctrl.shape == .square ? 6 : side / 2)
                                    .stroke(isSelected ? Color.white : Color.white.opacity(0.55), lineWidth: isSelected ? 2 : 1)
                            )
                        Text(shownTitle)
                            .font(.system(size: 10, weight: .bold))
                            .foregroundColor(.white)
                            .lineLimit(1)
                    }
                    .frame(width: width, height: side)
                    .position(
                        x: max(width / 2, min(geo.size.width - width / 2, geo.size.width * ctrl.x)),
                        y: max(side / 2, min(geo.size.height - side / 2, geo.size.height * ctrl.y))
                    )
                    .gesture(
                        DragGesture(minimumDistance: 0)
                            .onChanged { value in
                                isDraggingControl = true
                                selectedID = ctrl.id
                                ctrl.x = Double(max(0.05, min(0.95, value.location.x / max(1, geo.size.width))))
                                ctrl.y = Double(max(0.10, min(0.90, value.location.y / max(1, geo.size.height))))
                            }
                            .onEnded { _ in
                                isDraggingControl = false
                                persist()
                            }
                    )
                }
            }
        }
        .frame(height: 180)
        .listRowInsets(EdgeInsets(top: 8, leading: 8, bottom: 8, trailing: 8))
    }

    @ViewBuilder
    private func controlEditor(control: Binding<PadControl>) -> some View {
        TextField(hubText("pad.control_label"), text: control.title)
        Picker(hubText("pad.control_shape"), selection: control.shape) {
            Text(hubText("pad.shape_round")).tag(PadControl.Shape.round)
            Text(hubText("pad.shape_square")).tag(PadControl.Shape.square)
            Text(hubText("pad.shape_pill")).tag(PadControl.Shape.pill)
        }
        if control.wrappedValue.axis != nil {
            Picker(hubText("pad.axis_mode"), selection: Binding(
                get: { control.wrappedValue.axis ?? .cursor },
                set: { control.wrappedValue.axis = $0 }
            )) {
                ForEach(PadAxisMode.allCases) { mode in
                    Text(hubText(mode.titleKey)).tag(mode)
                }
            }
        } else {
            ActionPickerFields(action: control.action)
        }
    }

    private func actionSummary(_ action: PadAction) -> String {
        switch action.kind {
        case .key: return ElfSdlKey.label(for: action.code)
        case .mouse:
            if action.code == ElfSdlKey.mouseRight { return hubText("pad.mouse_right") }
            return hubText("pad.mouse_left")
        case .wheel: return action.code >= 0 ? hubText("pad.wheel_up") : hubText("pad.wheel_down")
        default: return hubText(action.kind.titleKey)
        }
    }
}

private struct SlotBindingEditor: View {
    let slot: String
    @Binding var action: PadAction

    var body: some View {
        Form {
            ActionPickerFields(action: $action)
        }
        .navigationTitle(slot)
    }
}

private struct ActionPickerFields: View {
    @Binding var action: PadAction

    var body: some View {
        Picker(hubText("pad.action_type"), selection: $action.kind) {
            ForEach(PadAction.Kind.allCases) { kind in
                Text(hubText(kind.titleKey)).tag(kind)
            }
        }
        .onChange(of: action.kind) { newKind in
            switch newKind {
            case .key:
                if !ElfSdlKey.commonKeys.contains(where: { $0.code == action.code }) {
                    action.code = ElfSdlKey.returnKey
                }
            case .mouse:
                if action.code != ElfSdlKey.mouseLeft && action.code != ElfSdlKey.mouseRight {
                    action.code = ElfSdlKey.mouseLeft
                }
                action.toggle = false
            case .wheel:
                if action.code != 2 && action.code != -2 {
                    action.code = 2
                }
                action.toggle = false
            case .skip:
                action.code = 0
            default:
                action.code = 0
                action.toggle = false
            }
        }
        if action.kind == .key {
            Picker(hubText("pad.key_select"), selection: $action.code) {
                ForEach(ElfSdlKey.commonKeys) { k in
                    Text(k.label).tag(k.code)
                }
            }
            Toggle(hubText("pad.toggle_mode"), isOn: $action.toggle)
        } else if action.kind == .mouse {
            Picker(hubText("pad.mouse_button"), selection: $action.code) {
                Text(hubText("pad.mouse_left")).tag(ElfSdlKey.mouseLeft)
                Text(hubText("pad.mouse_right")).tag(ElfSdlKey.mouseRight)
            }
        } else if action.kind == .wheel {
            Picker(hubText("pad.wheel_dir"), selection: $action.code) {
                Text(hubText("pad.wheel_up")).tag(Int32(2))
                Text(hubText("pad.wheel_down")).tag(Int32(-2))
            }
        } else if action.kind == .skip {
            Toggle(hubText("pad.toggle_mode"), isOn: $action.toggle)
        }
    }
}

struct TouchGuideView: View {
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationView {
            List {
                Section(hubText("guide.touch_section")) {
                    guideRow(icon: "hand.tap", title: hubText("guide.single_tap"), detail: hubText("guide.single_tap_desc"))
                    guideRow(icon: "hand.draw", title: hubText("guide.drag"), detail: hubText("guide.drag_desc"))
                    guideRow(icon: "hand.point.up.left.and.text", title: hubText("guide.two_finger_tap"), detail: hubText("guide.two_finger_tap_desc"))
                    guideRow(icon: "arrow.up.and.down", title: hubText("guide.two_finger_scroll"), detail: hubText("guide.two_finger_scroll_desc"))
                    guideRow(icon: "forward.fill", title: hubText("guide.long_press"), detail: hubText("guide.long_press_desc"))
                }
                Section(hubText("guide.menu_section")) {
                    guideRow(icon: "ellipsis.circle", title: hubText("guide.quick_menu"), detail: hubText("guide.quick_menu_desc"))
                    guideRow(icon: "gamecontroller", title: hubText("guide.controller"), detail: hubText("guide.controller_desc"))
                }
            }
            .navigationTitle(hubText("guide.title"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button(hubText("common.done")) { dismiss() }
                }
            }
        }
        .navigationViewStyle(.stack)
    }

    private func guideRow(icon: String, title: String, detail: String) -> some View {
        HStack(alignment: .top, spacing: 12) {
            Image(systemName: icon)
                .font(.title3)
                .foregroundColor(HubTheme.primary)
                .frame(width: 28)
            VStack(alignment: .leading, spacing: 4) {
                Text(title).font(.headline)
                Text(detail).font(.subheadline).foregroundColor(HubTheme.secondary)
            }
        }
        .padding(.vertical, 4)
    }
}
