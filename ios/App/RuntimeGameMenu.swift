import SwiftUI

struct RuntimeGameMenuView: View {
    let record: InstalledGameRecord
    let engine: ElfEngine
    let initialState: RuntimeHUDState
    let onToggleVirtualPad: () -> Bool
    let onToggleAbxyLayout: () -> Bool
    let onToggleFloatingScreenshot: (Bool) -> Void
    let onScreenshot: () -> Void
    let onDismiss: () -> Void
    let onExitGame: () -> Void

    @AppStorage(HubScreenAwake.storageKey) private var keepScreenOn = true
    @State private var skipActive: Bool
    @State private var autoActive: Bool
    @State private var speedMult: Int
    @State private var virtualPadEnabled: Bool
    @State private var virtualNintendoLayout: Bool
    @State private var floatingScreenshotEnabled: Bool
    @State private var mixer: AudioMixerSettings
    @State private var showTouchGuide = false
    @State private var showExitConfirm = false
    @State private var showTitleConfirm = false

    init(
        record: InstalledGameRecord,
        engine: ElfEngine,
        initialState: RuntimeHUDState,
        virtualPadEnabled: Bool,
        virtualNintendoLayout: Bool,
        floatingScreenshotEnabled: Bool,
        onToggleVirtualPad: @escaping () -> Bool,
        onToggleAbxyLayout: @escaping () -> Bool,
        onToggleFloatingScreenshot: @escaping (Bool) -> Void,
        onScreenshot: @escaping () -> Void,
        onDismiss: @escaping () -> Void,
        onExitGame: @escaping () -> Void
    ) {
        self.record = record
        self.engine = engine
        self.initialState = initialState
        self.onToggleVirtualPad = onToggleVirtualPad
        self.onToggleAbxyLayout = onToggleAbxyLayout
        self.onToggleFloatingScreenshot = onToggleFloatingScreenshot
        self.onScreenshot = onScreenshot
        self.onDismiss = onDismiss
        self.onExitGame = onExitGame
        _skipActive = State(initialValue: initialState.skipActive)
        _autoActive = State(initialValue: initialState.autoActive)
        _speedMult = State(initialValue: initialState.speedMult)
        _virtualPadEnabled = State(initialValue: virtualPadEnabled)
        _virtualNintendoLayout = State(initialValue: virtualNintendoLayout)
        _floatingScreenshotEnabled = State(initialValue: floatingScreenshotEnabled)
        _mixer = State(initialValue: AudioMixerStore.load(for: record.id))
    }

    var body: some View {
        NavigationView {
            List {
                Section(hubText("runtime.section_playback")) {
                    HStack(spacing: 12) {
                        quickTile(
                            title: hubText("runtime.skip"),
                            icon: "forward.fill",
                            active: skipActive
                        ) {
                            switch engine {
                            case .ai6win: ai6_cmd_toggle_skip()
                            case .ai5win: ai5_cmd_toggle_skip()
                            }
                            skipActive.toggle()
                        }

                        if engine == .ai6win {
                            quickTile(
                                title: hubText("runtime.auto"),
                                icon: "play.circle.fill",
                                active: autoActive
                            ) {
                                ai6_cmd_toggle_auto()
                                autoActive.toggle()
                            }
                        }

                        quickTile(
                            title: hubText("runtime.virtual_pad"),
                            icon: "gamecontroller.fill",
                            active: virtualPadEnabled
                        ) {
                            virtualPadEnabled = onToggleVirtualPad()
                        }

                        quickTile(
                            title: hubText("runtime.screenshot"),
                            icon: "camera.fill",
                            active: false
                        ) {
                            onDismiss()
                            DispatchQueue.main.asyncAfter(deadline: .now() + 0.25) {
                                onScreenshot()
                            }
                        }
                    }
                    .listRowInsets(EdgeInsets(top: 10, leading: 12, bottom: 10, trailing: 12))

                    if engine == .ai6win {
                        VStack(alignment: .leading, spacing: 8) {
                            Text(hubText("runtime.speed")).font(.subheadline)
                            Picker(hubText("runtime.speed"), selection: $speedMult) {
                                ForEach(1...4, id: \.self) { mult in
                                    Text("\(mult)x").tag(mult)
                                }
                            }
                            .pickerStyle(.segmented)
                            .onChange(of: speedMult) { newVal in
                                ai6_cmd_set_speed(Int32(newVal))
                            }
                        }
                        .padding(.vertical, 4)
                    }

                    Toggle(hubText("settings.keep_screen_on"), isOn: $keepScreenOn)
                        .onChange(of: keepScreenOn) { enabled in
                            HubScreenAwake.applyEnabled(enabled)
                        }

                    Toggle(hubText("runtime.floating_screenshot"), isOn: $floatingScreenshotEnabled)
                        .onChange(of: floatingScreenshotEnabled) { enabled in
                            GameSettingsStore.setFloatingScreenshotEnabled(enabled)
                            onToggleFloatingScreenshot(enabled)
                        }

                    if virtualPadEnabled {
                        HStack {
                            Text(hubText("pad.virtual_face_layout"))
                            Spacer()
                            Button(virtualNintendoLayout ? hubText("pad.layout_bayx") : hubText("pad.layout_abxy")) {
                                virtualNintendoLayout = onToggleAbxyLayout()
                            }
                            .buttonStyle(.bordered)
                        }
                    }
                }

                Section(hubText("runtime.section_audio")) {
                    audioBusRow(
                        title: hubText("audio.master"),
                        volume: $mixer.master,
                        muted: $mixer.masterMuted
                    )
                    audioBusRow(
                        title: hubText("audio.bgm"),
                        volume: $mixer.bgm,
                        muted: $mixer.bgmMuted
                    )
                    audioBusRow(
                        title: hubText("audio.se"),
                        volume: $mixer.se,
                        muted: $mixer.seMuted
                    )
                    audioBusRow(
                        title: hubText("audio.voice"),
                        volume: $mixer.voice,
                        muted: $mixer.voiceMuted
                    )
                    Button {
                        mixer = .default
                        persistAndApplyMixer()
                    } label: {
                        Label(hubText("audio.reset"), systemImage: "arrow.counterclockwise")
                    }
                    .disabled(mixer == .default)
                }

                if engine == .ai6win {
                    Section(hubText("runtime.section_ai6_actions")) {
                        Button {
                            ai6_cmd_open_backlog()
                            onDismiss()
                        } label: {
                            Label(hubText("runtime.backlog"), systemImage: "text.alignleft")
                        }
                        Button {
                            ai6_cmd_quick_save()
                            onDismiss()
                        } label: {
                            Label(hubText("runtime.quick_save"), systemImage: "bolt.fill")
                        }
                        Button {
                            ai6_cmd_quick_load()
                            onDismiss()
                        } label: {
                            Label(hubText("runtime.quick_load"), systemImage: "arrow.counterclockwise")
                        }
                        Button {
                            ai6_cmd_open_save()
                            onDismiss()
                        } label: {
                            Label(hubText("runtime.save"), systemImage: "square.and.arrow.down")
                        }
                        Button {
                            ai6_cmd_open_load()
                            onDismiss()
                        } label: {
                            Label(hubText("runtime.load"), systemImage: "folder")
                        }
                        Button {
                            ai6_cmd_open_config()
                            onDismiss()
                        } label: {
                            Label(hubText("runtime.config"), systemImage: "slider.horizontal.3")
                        }
                    }
                }

                Section(hubText("runtime.section_system")) {
                    Button {
                        showTouchGuide = true
                    } label: {
                        Label(hubText("guide.title"), systemImage: "hand.tap")
                    }

                    if engine == .ai6win {
                        Button {
                            showTitleConfirm = true
                        } label: {
                            Label(hubText("runtime.return_title"), systemImage: "house")
                        }
                    }

                    Button(role: .destructive) {
                        showExitConfirm = true
                    } label: {
                        Label(hubText("runtime.exit_game"), systemImage: "xmark.circle")
                    }
                }
            }
            .navigationTitle(record.entry.localizedTitle())
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button(hubText("runtime.resume")) { onDismiss() }
                }
            }
            .sheet(isPresented: $showTouchGuide) {
                TouchGuideView()
            }
            .alert(hubText("runtime.return_title_confirm"), isPresented: $showTitleConfirm) {
                Button(hubText("common.cancel"), role: .cancel) {}
                Button(hubText("runtime.return_title"), role: .destructive) {
                    ai6_cmd_return_title()
                    onDismiss()
                }
            }
            .alert(hubText("runtime.exit_confirm"), isPresented: $showExitConfirm) {
                Button(hubText("common.cancel"), role: .cancel) {}
                Button(hubText("runtime.exit_game"), role: .destructive) {
                    switch engine {
                    case .ai6win: ai6_cmd_quit()
                    case .ai5win: ai5_cmd_quit()
                    }
                    onExitGame()
                }
            }
        }
        .navigationViewStyle(.stack)
    }

    private func persistAndApplyMixer() {
        AudioMixerStore.save(mixer, for: record.id)
        AudioMixerStore.apply(mixer)
    }

    private func audioBusRow(title: String, volume: Binding<Int>, muted: Binding<Bool>) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 10) {
                Button {
                    muted.wrappedValue.toggle()
                    persistAndApplyMixer()
                } label: {
                    Image(systemName: muted.wrappedValue ? "speaker.slash.fill" : "speaker.wave.2.fill")
                        .foregroundColor(muted.wrappedValue ? HubTheme.danger : HubTheme.primary)
                        .frame(width: 24)
                }
                .buttonStyle(.plain)
                .accessibilityLabel(muted.wrappedValue ? hubText("audio.unmute") : hubText("audio.mute"))

                Text(title)
                    .font(.subheadline)
                Spacer()
                Text(muted.wrappedValue ? hubText("audio.muted") : "\(volume.wrappedValue)%")
                    .font(.caption.monospacedDigit())
                    .foregroundColor(muted.wrappedValue ? HubTheme.danger : HubTheme.secondary)
            }
            Slider(
                value: Binding(
                    get: { Double(volume.wrappedValue) },
                    set: { newValue in
                        let rounded = Int((newValue / 5.0).rounded()) * 5
                        if volume.wrappedValue != rounded {
                            volume.wrappedValue = rounded
                            persistAndApplyMixer()
                        }
                    }
                ),
                in: 0...100,
                step: 5
            )
            .disabled(muted.wrappedValue)
        }
        .padding(.vertical, 2)
    }

    private func quickTile(title: String, icon: String, active: Bool, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            VStack(spacing: 6) {
                Image(systemName: icon)
                    .font(.headline)
                Text(title)
                    .font(.caption2.bold())
                    .lineLimit(1)
            }
            .frame(maxWidth: .infinity)
            .padding(.vertical, 10)
            .foregroundColor(active ? HubTheme.onPrimary : HubTheme.primaryText)
            .background(
                RoundedRectangle(cornerRadius: 12, style: .continuous)
                    .fill(active ? HubTheme.primary : HubTheme.variant)
            )
        }
        .buttonStyle(.plain)
    }
}
