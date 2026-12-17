import SwiftUI

struct RuntimeGameMenuView: View {
    let record: InstalledGameRecord
    let engine: ElfEngine
    let initialState: RuntimeHUDState
    let onToggleVirtualPad: () -> Bool
    let onScreenshot: () -> Void
    let onDismiss: () -> Void
    let onExitGame: () -> Void

    @State private var skipActive: Bool
    @State private var autoActive: Bool
    @State private var speedMult: Int
    @State private var virtualPadEnabled: Bool
    @State private var showTouchGuide = false
    @State private var showExitConfirm = false
    @State private var showTitleConfirm = false

    init(
        record: InstalledGameRecord,
        engine: ElfEngine,
        initialState: RuntimeHUDState,
        virtualPadEnabled: Bool,
        onToggleVirtualPad: @escaping () -> Bool,
        onScreenshot: @escaping () -> Void,
        onDismiss: @escaping () -> Void,
        onExitGame: @escaping () -> Void
    ) {
        self.record = record
        self.engine = engine
        self.initialState = initialState
        self.onToggleVirtualPad = onToggleVirtualPad
        self.onScreenshot = onScreenshot
        self.onDismiss = onDismiss
        self.onExitGame = onExitGame
        _skipActive = State(initialValue: initialState.skipActive)
        _autoActive = State(initialValue: initialState.autoActive)
        _speedMult = State(initialValue: initialState.speedMult)
        _virtualPadEnabled = State(initialValue: virtualPadEnabled)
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
