import CoreHaptics
import GameController
import Photos
import SwiftUI
import UIKit

final class RuntimeGameSession {
    let record: InstalledGameRecord
    let engine: ElfEngine

    private weak var gameWindow: UIWindow?
    private weak var overlay: RuntimeGamepadView?
    private var detached = false
    private var skipActive = false
    private var autoActive = false
    private var speedMult = 1
    private var moviePlaying = false

    init(record: InstalledGameRecord, engine: ElfEngine) {
        self.record = record
        self.engine = engine
    }

    func attach(to window: UIWindow) {
        let install = { [weak self] in
            guard let self, !self.detached,
                  let root = window.rootViewController,
                  let hostView = root.view else { return }
            self.gameWindow = window
            self.overlay?.teardown()
            self.overlay?.removeFromSuperview()

            let view = RuntimeGamepadView(
                host: root,
                record: self.record,
                engine: self.engine,
                stateProvider: { [weak self] in
                    RuntimeHUDState(
                        skipActive: self?.skipActive ?? false,
                        autoActive: self?.autoActive ?? false,
                        speedMult: self?.speedMult ?? 1,
                        moviePlaying: self?.moviePlaying ?? false
                    )
                }
            )
            view.frame = hostView.bounds
            view.autoresizingMask = [.flexibleWidth, .flexibleHeight]
            hostView.addSubview(view)
            hostView.bringSubviewToFront(view)
            self.overlay = view
        }
        if Thread.isMainThread {
            install()
        } else {
            DispatchQueue.main.async(execute: install)
        }
    }

    func detach() {
        detached = true
        let overlayToClean = overlay
        overlay = nil
        gameWindow = nil
        let cleanup = {
            overlayToClean?.teardown()
            overlayToClean?.removeFromSuperview()
        }
        if Thread.isMainThread {
            cleanup()
        } else {
            DispatchQueue.main.async(execute: cleanup)
        }
    }

    func tick() {
        ensureOverlayOnTop()
        overlay?.pollFrame()
    }

    private func ensureOverlayOnTop() {
        guard Thread.isMainThread, !detached, let window = gameWindow,
              let root = window.rootViewController,
              let hostView = root.view else { return }
        guard let overlay else {
            attach(to: window)
            return
        }
        if overlay.superview !== hostView {
            overlay.removeFromSuperview()
            overlay.frame = hostView.bounds
            hostView.addSubview(overlay)
        } else if hostView.subviews.last !== overlay {
            hostView.bringSubviewToFront(overlay)
        }
        if overlay.frame != hostView.bounds {
            overlay.frame = hostView.bounds
        }
    }

    func updateState(skipActive: Bool, autoActive: Bool, speed: Int, moviePlaying: Bool) {
        self.skipActive = skipActive
        self.autoActive = autoActive
        self.speedMult = max(1, min(4, speed))
        self.moviePlaying = moviePlaying
        overlay?.syncRuntimeVisibility(moviePlaying: moviePlaying)
    }
}

struct RuntimeHUDState {
    var skipActive: Bool
    var autoActive: Bool
    var speedMult: Int
    var moviePlaying: Bool
}

final class RuntimeGamepadView: UIView {
    private weak var host: UIViewController?
    private let record: InstalledGameRecord
    private let engine: ElfEngine
    private let stateProvider: () -> RuntimeHUDState

    private var profile: GamepadProfile
    private var controls: [PadControlView] = []
    private let menuButton = UIButton(type: .system)
    private let screenshotButton = UIButton(type: .system)
    private var floatingScreenshotEnabled = GameSettingsStore.isFloatingScreenshotEnabled()
    private let cursorView = UIView()
    private var cursorPoint = CGPoint(x: 0.5, y: 0.5)
    private var cursorVisible = false
    private var movieHidden = false

    private enum ActiveInput: Hashable {
        case key(Int32)
        case mouse(Int32)
    }

    private var inputSources: [String: Set<ActiveInput>] = [:]
    private var heldInputs: Set<ActiveInput> = []
    private var pressedSources: Set<String> = []
    private var latchedSources: Set<String> = []
    private var virtualSticks: [String: (PadAxisMode, CGPoint)] = [:]

    private weak var activeController: GCController?
    private var hapticEngine: CHHapticEngine?
    private var lastTickTime = CACurrentMediaTime()
    private var lastWheelTime = 0.0
    private var menuPresented = false
    private var isTornDown = false
    private var isExiting = false
    private var menuDismissDelegate: MenuDismissDelegate?

    init(
        host: UIViewController,
        record: InstalledGameRecord,
        engine: ElfEngine,
        stateProvider: @escaping () -> RuntimeHUDState
    ) {
        self.host = host
        self.record = record
        self.engine = engine
        self.stateProvider = stateProvider
        self.profile = GamepadProfiles.load(for: record.id)
        super.init(frame: host.view.bounds)

        isMultipleTouchEnabled = true
        backgroundColor = .clear

        cursorView.bounds = CGRect(x: 0, y: 0, width: 14, height: 14)
        cursorView.layer.cornerRadius = 7
        cursorView.layer.borderWidth = 2
        cursorView.layer.borderColor = UIColor.white.cgColor
        cursorView.backgroundColor = UIColor.black.withAlphaComponent(0.65)
        cursorView.isUserInteractionEnabled = false
        cursorView.isHidden = true
        addSubview(cursorView)

        menuButton.setImage(UIImage(systemName: "ellipsis"), for: .normal)
        menuButton.tintColor = .white
        menuButton.backgroundColor = UIColor.black.withAlphaComponent(0.58)
        menuButton.layer.cornerRadius = 18
        menuButton.accessibilityLabel = hubText("runtime.menu_title")
        menuButton.addTarget(self, action: #selector(openQuickMenu), for: .touchUpInside)
        let dragMenu = UIPanGestureRecognizer(target: self, action: #selector(dragMenuButton(_:)))
        menuButton.addGestureRecognizer(dragMenu)
        addSubview(menuButton)

        screenshotButton.setImage(UIImage(systemName: "camera.fill"), for: .normal)
        screenshotButton.tintColor = .white
        screenshotButton.backgroundColor = UIColor.black.withAlphaComponent(0.52)
        screenshotButton.layer.cornerRadius = 21
        screenshotButton.accessibilityLabel = hubText("runtime.screenshot")
        screenshotButton.addTarget(self, action: #selector(tapFloatingScreenshot), for: .touchUpInside)
        let dragShot = UIPanGestureRecognizer(target: self, action: #selector(dragScreenshotButton(_:)))
        screenshotButton.addGestureRecognizer(dragShot)
        screenshotButton.isHidden = !floatingScreenshotEnabled
        addSubview(screenshotButton)

        rebuildControls()
        attachPhysicalControllers()

        NotificationCenter.default.addObserver(
            self,
            selector: #selector(controllerDidConnect(_:)),
            name: .GCControllerDidConnect,
            object: nil
        )
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(controllerDidDisconnect(_:)),
            name: .GCControllerDidDisconnect,
            object: nil
        )
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(releaseAllInputs),
            name: UIApplication.willResignActiveNotification,
            object: nil
        )
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(appDidEnterBackground),
            name: UIApplication.didEnterBackgroundNotification,
            object: nil
        )
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(appDidBecomeActive),
            name: UIApplication.didBecomeActiveNotification,
            object: nil
        )
    }

    required init?(coder: NSCoder) { nil }

    deinit {
        NotificationCenter.default.removeObserver(self)
        hapticEngine?.stop(completionHandler: nil)
        hapticEngine = nil
    }

    func teardown() {
        guard !isTornDown else { return }
        isTornDown = true
        menuPresented = false
        menuDismissDelegate = nil
        NotificationCenter.default.removeObserver(self)
        releaseAllInputs()
        hapticEngine?.stop(completionHandler: nil)
        hapticEngine = nil
        if let presented = host?.presentedViewController {
            presented.dismiss(animated: false, completion: nil)
        }
    }

    override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? {
        let hit = super.hitTest(point, with: event)
        return hit === self ? nil : hit
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        let safe = bounds.inset(by: safeAreaInsets)
        if menuButton.frame.isEmpty {
            menuButton.frame = CGRect(x: safe.midX - 24, y: safe.minY + 6, width: 48, height: 36)
        } else {
            clampMenuButton(in: safe)
        }
        layoutScreenshotButton(in: safe)
        for ctrl in controls {
            let spec = ctrl.spec
            let side = min(104, 46 * spec.scale * profile.scale)
            let width = spec.shape == .pill ? side * 1.5 : side
            let cx = max(safe.minX + width / 2, min(safe.maxX - width / 2, safe.minX + safe.width * spec.x))
            let cy = max(safe.minY + side / 2, min(safe.maxY - side / 2, safe.minY + safe.height * spec.y))
            ctrl.frame = CGRect(x: cx - width / 2, y: cy - side / 2, width: width, height: side)
            ctrl.layer.cornerRadius = spec.shape == .square ? 10 : side / 2
        }
        layoutCursor()
    }

    private func clampMenuButton(in safe: CGRect) {
        let hw = menuButton.bounds.width / 2
        let hh = menuButton.bounds.height / 2
        guard safe.width > menuButton.bounds.width, safe.height > menuButton.bounds.height else { return }
        menuButton.center = CGPoint(
            x: max(safe.minX + hw, min(safe.maxX - hw, menuButton.center.x)),
            y: max(safe.minY + hh, min(safe.maxY - hh, menuButton.center.y))
        )
    }

    @objc private func dragMenuButton(_ pan: UIPanGestureRecognizer) {
        let delta = pan.translation(in: self)
        menuButton.center = CGPoint(x: menuButton.center.x + delta.x, y: menuButton.center.y + delta.y)
        clampMenuButton(in: bounds.inset(by: safeAreaInsets))
        pan.setTranslation(.zero, in: self)
    }

    private func layoutScreenshotButton(in safe: CGRect) {
        let side: CGFloat = 42
        guard safe.width > side, safe.height > side else { return }
        if screenshotButton.frame.isEmpty {
            let saved = GameSettingsStore.floatingScreenshotPosition()
            let nx = CGFloat(saved?.x ?? 0.05)
            let ny = CGFloat(saved?.y ?? 0.35)
            let cx = max(safe.minX + side / 2, min(safe.maxX - side / 2, safe.minX + safe.width * nx))
            let cy = max(safe.minY + side / 2, min(safe.maxY - side / 2, safe.minY + safe.height * ny))
            screenshotButton.frame = CGRect(x: cx - side / 2, y: cy - side / 2, width: side, height: side)
        } else {
            clampScreenshotButton(in: safe)
        }
        syncFloatingScreenshotVisibility()
    }

    private func clampScreenshotButton(in safe: CGRect) {
        let hw = screenshotButton.bounds.width / 2
        let hh = screenshotButton.bounds.height / 2
        guard safe.width > screenshotButton.bounds.width, safe.height > screenshotButton.bounds.height else { return }
        screenshotButton.center = CGPoint(
            x: max(safe.minX + hw, min(safe.maxX - hw, screenshotButton.center.x)),
            y: max(safe.minY + hh, min(safe.maxY - hh, screenshotButton.center.y))
        )
    }

    @objc private func dragScreenshotButton(_ pan: UIPanGestureRecognizer) {
        let delta = pan.translation(in: self)
        screenshotButton.center = CGPoint(x: screenshotButton.center.x + delta.x, y: screenshotButton.center.y + delta.y)
        let safe = bounds.inset(by: safeAreaInsets)
        clampScreenshotButton(in: safe)
        pan.setTranslation(.zero, in: self)
        if pan.state == .ended || pan.state == .cancelled, safe.width > 1, safe.height > 1 {
            let nx = Double((screenshotButton.center.x - safe.minX) / safe.width)
            let ny = Double((screenshotButton.center.y - safe.minY) / safe.height)
            GameSettingsStore.setFloatingScreenshotPosition(x: nx, y: ny)
        }
    }

    @objc private func tapFloatingScreenshot() {
        takeCleanScreenshot()
    }

    private func syncFloatingScreenshotVisibility() {
        screenshotButton.isHidden = !floatingScreenshotEnabled || movieHidden || menuPresented
    }

    func setFloatingScreenshotEnabled(_ enabled: Bool) {
        floatingScreenshotEnabled = enabled
        syncFloatingScreenshotVisibility()
        setNeedsLayout()
    }

    func syncRuntimeVisibility(moviePlaying: Bool) {
        guard moviePlaying != movieHidden else { return }
        movieHidden = moviePlaying
        DispatchQueue.main.async { [weak self] in
            guard let self else { return }
            self.controls.forEach { $0.isHidden = self.movieHidden }
            self.syncFloatingScreenshotVisibility()
            self.layoutCursor()
        }
    }

    func reloadProfile() {
        profile = GamepadProfiles.load(for: record.id)
        rebuildControls()
    }

    func toggleVirtualPad() {
        profile.touchEnabled.toggle()
        let targetID: String? = GamepadProfiles.hasOverride(for: record.id) ? record.id : nil
        GamepadProfiles.save(profile, for: targetID)
        rebuildControls()
    }

    func toggleAbxyLayout() {
        profile.virtualNintendoLayout.toggle()
        let targetID: String? = GamepadProfiles.hasOverride(for: record.id) ? record.id : nil
        GamepadProfiles.save(profile, for: targetID)
        rebuildControls()
        showToast(profile.virtualNintendoLayout ? hubText("pad.layout_bayx") : hubText("pad.layout_abxy"))
    }

    private func rebuildControls() {
        releaseAllInputs()
        controls.forEach { $0.removeFromSuperview() }
        guard profile.touchEnabled else {
            controls = []
            return
        }
        controls = profile.effectiveControls().map { spec in
            let view = PadControlView(spec: spec, opacity: profile.opacity) { [weak self] vector in
                guard let self else { return }
                let src = "touch:\(spec.id.uuidString)"
                if let axis = spec.axis {
                    if let vector {
                        self.virtualSticks[src] = (axis, vector)
                    } else {
                        self.virtualSticks.removeValue(forKey: src)
                        self.setSourceInputs(src, [])
                    }
                } else {
                    self.triggerAction(source: src, action: spec.action, down: vector != nil)
                }
            }
            insertSubview(view, belowSubview: menuButton)
            return view
        }
        controls.forEach { $0.isHidden = movieHidden }
        setNeedsLayout()
    }

    // MARK: - Engine Injection Helpers

    private func canvasSize() -> CGSize {
        var w: Int32 = 0
        var h: Int32 = 0
        switch engine {
        case .ai6win: _ = ai6_get_canvas_size(&w, &h)
        case .ai5win: _ = ai5_get_canvas_size(&w, &h)
        }
        if w <= 0 || h <= 0 {
            w = Int32(max(320, record.entry.width))
            h = Int32(max(240, record.entry.height))
        }
        return CGSize(width: CGFloat(w), height: CGFloat(h))
    }

    private func cursorLogicalPixels() -> (Int32, Int32) {
        let sz = canvasSize()
        return (
            Int32((cursorPoint.x * (sz.width - 1)).rounded()),
            Int32((cursorPoint.y * (sz.height - 1)).rounded())
        )
    }

    private func layoutCursor() {
        let sz = canvasSize()
        let fit = min(bounds.width / sz.width, bounds.height / sz.height)
        cursorView.center = CGPoint(
            x: bounds.midX + (cursorPoint.x - 0.5) * sz.width * fit,
            y: bounds.midY + (cursorPoint.y - 0.5) * sz.height * fit
        )
        cursorView.isHidden = !cursorVisible || movieHidden
    }

    private func injectPointerMove() {
        let (x, y) = cursorLogicalPixels()
        switch engine {
        case .ai6win: ai6_inject_pointer_move(x, y)
        case .ai5win: ai5_inject_pointer_move(x, y)
        }
    }

    private func injectWheel(_ deltaY: Int32) {
        switch engine {
        case .ai6win: ai6_inject_mouse_wheel(deltaY)
        case .ai5win: ai5_inject_mouse_wheel(deltaY)
        }
    }

    private func sendInput(_ input: ActiveInput, down: Bool) {
        let pressed: Int32 = down ? 1 : 0
        switch input {
        case .key(let keycode):
            switch engine {
            case .ai6win: ai6_inject_key(keycode, pressed)
            case .ai5win: ai5_cmd_send_key(keycode, pressed)
            }
        case .mouse(let button):
            let (x, y) = cursorLogicalPixels()
            switch engine {
            case .ai6win: ai6_inject_mouse_button(button, pressed, x, y)
            case .ai5win: ai5_inject_mouse_button(button, pressed, x, y)
            }
        }
    }

    private func setSourceInputs(_ source: String, _ inputs: Set<ActiveInput>) {
        guard (inputSources[source] ?? []) != inputs else { return }
        inputSources[source] = inputs.isEmpty ? nil : inputs
        let next = inputSources.values.reduce(into: Set<ActiveInput>()) { $0.formUnion($1) }
        for removed in heldInputs.subtracting(next) {
            sendInput(removed, down: false)
        }
        for added in next.subtracting(heldInputs) {
            sendInput(added, down: true)
        }
        heldInputs = next
    }

    @objc func releaseAllInputs() {
        inputSources.removeAll()
        pressedSources.removeAll()
        latchedSources.removeAll()
        virtualSticks.removeAll()
        for input in heldInputs {
            sendInput(input, down: false)
        }
        heldInputs.removeAll()
    }

    private func triggerAction(source: String, action: PadAction, down: Bool) {
        if down {
            guard pressedSources.insert(source).inserted else { return }
            if source.hasPrefix("gc:"), action.kind != .none { triggerRumble() }
        } else {
            guard pressedSources.remove(source) != nil else { return }
        }

        switch action.kind {
        case .none:
            setSourceInputs(source, [])
        case .menu:
            if down { openQuickMenu() }
        case .toggleTouch:
            if down { toggleVirtualPad() }
        case .toggleCursor:
            if down {
                cursorVisible.toggle()
                layoutCursor()
            }
        case .screenshot:
            if down { takeCleanScreenshot() }
        case .toggleAbxy:
            if down { toggleAbxyLayout() }
        case .backlog:
            if down {
                if engine == .ai6win { ai6_cmd_open_backlog() }
                else { injectWheel(2) }
            }
        case .autoMode:
            if down, engine == .ai6win { ai6_cmd_toggle_auto() }
        case .quickSave:
            if down, engine == .ai6win { ai6_cmd_quick_save() }
        case .quickLoad:
            if down, engine == .ai6win { ai6_cmd_quick_load() }
        case .wheel:
            if down { injectWheel(action.code == 0 ? 2 : action.code) }
        case .skip:
            if action.toggle {
                if down {
                    switch engine {
                    case .ai6win: ai6_cmd_toggle_skip()
                    case .ai5win: ai5_cmd_toggle_skip()
                    }
                }
            } else {
                switch engine {
                case .ai6win: ai6_cmd_set_skip(down ? 1 : 0)
                case .ai5win: ai5_cmd_set_skip(down ? 1 : 0)
                }
            }
        case .key:
            if action.toggle {
                guard down else { return }
                if latchedSources.remove(source) != nil {
                    setSourceInputs(source, [])
                } else {
                    latchedSources.insert(source)
                    setSourceInputs(source, [.key(action.code)])
                }
            } else {
                setSourceInputs(source, down ? [.key(action.code)] : [])
            }
        case .mouse:
            let btn = action.code == 0 ? ElfSdlKey.mouseLeft : action.code
            setSourceInputs(source, down ? [.mouse(btn)] : [])
        }
    }

    // MARK: - Frame Polling (Virtual Sticks + Physical GCController)

    func pollFrame() {
        let now = CACurrentMediaTime()
        let dt = min(0.05, max(0.001, now - lastTickTime))
        lastTickTime = now
        guard !menuPresented else { return }

        var cursorDelta = CGPoint.zero

        for (src, (mode, vec)) in virtualSticks {
            applyAxis(source: src, mode: mode, vec: vec, dt: dt, now: now, cursorDelta: &cursorDelta)
        }

        if profile.controllerEnabled, let gp = activeController?.extendedGamepad {
            let lVec = deadzoneVector(x: CGFloat(gp.leftThumbstick.xAxis.value), y: CGFloat(-gp.leftThumbstick.yAxis.value))
            let rVec = deadzoneVector(x: CGFloat(gp.rightThumbstick.xAxis.value), y: CGFloat(-gp.rightThumbstick.yAxis.value))
            let dVec = CGPoint(x: CGFloat(gp.dpad.xAxis.value), y: CGFloat(-gp.dpad.yAxis.value))

            applyAxis(source: "gc:lstick", mode: profile.leftStick, vec: lVec, dt: dt, now: now, cursorDelta: &cursorDelta)
            applyAxis(source: "gc:rstick", mode: profile.rightStick, vec: rVec, dt: dt, now: now, cursorDelta: &cursorDelta)
            applyAxis(source: "gc:dpad", mode: profile.dpadMode, vec: dVec, dt: dt, now: now, cursorDelta: &cursorDelta)

            let aPressed = profile.swapFaceButtons ? gp.buttonB.isPressed : gp.buttonA.isPressed
            let bPressed = profile.swapFaceButtons ? gp.buttonA.isPressed : gp.buttonB.isPressed
            let xPressed = profile.swapFaceButtons ? gp.buttonY.isPressed : gp.buttonX.isPressed
            let yPressed = profile.swapFaceButtons ? gp.buttonX.isPressed : gp.buttonY.isPressed

            let states: [(String, Bool)] = [
                ("A", aPressed),
                ("B", bPressed),
                ("X", xPressed),
                ("Y", yPressed),
                ("L1", gp.leftShoulder.isPressed),
                ("R1", gp.rightShoulder.isPressed),
                ("L2", gp.leftTrigger.value > 0.35),
                ("R2", gp.rightTrigger.value > 0.35),
                ("L3", gp.leftThumbstickButton?.isPressed ?? false),
                ("R3", gp.rightThumbstickButton?.isPressed ?? false),
                ("Menu", gp.buttonMenu.isPressed),
                ("Options", gp.buttonOptions?.isPressed ?? false)
            ]
            for (slot, isDown) in states {
                triggerAction(source: "gc:\(slot)", action: profile.binding(for: slot), down: isDown)
            }
        }

        if cursorDelta != .zero {
            cursorVisible = true
            cursorPoint.x = max(0, min(1, cursorPoint.x + cursorDelta.x))
            cursorPoint.y = max(0, min(1, cursorPoint.y + cursorDelta.y))
            injectPointerMove()
            layoutCursor()
        }
    }

    private func deadzoneVector(x: CGFloat, y: CGFloat) -> CGPoint {
        let dz = CGFloat(profile.deadZone)
        let mag = hypot(x, y)
        guard mag > dz else { return .zero }
        let scaled = (mag - dz) / max(0.01, 1 - dz)
        return CGPoint(x: x / mag * scaled, y: y / mag * scaled)
    }

    private func applyAxis(
        source: String,
        mode: PadAxisMode,
        vec: CGPoint,
        dt: Double,
        now: Double,
        cursorDelta: inout CGPoint
    ) {
        switch mode {
        case .none:
            setSourceInputs(source, [])
        case .cursor:
            let speed = 0.72 * profile.cursorSpeed * dt
            cursorDelta.x += vec.x * CGFloat(speed)
            cursorDelta.y += vec.y * CGFloat(speed)
        case .arrows:
            var keys: Set<ActiveInput> = []
            if vec.x < -0.35 { keys.insert(.key(ElfSdlKey.left)) }
            if vec.x > 0.35 { keys.insert(.key(ElfSdlKey.right)) }
            if vec.y < -0.35 { keys.insert(.key(ElfSdlKey.up)) }
            if vec.y > 0.35 { keys.insert(.key(ElfSdlKey.down)) }
            setSourceInputs(source, keys)
        case .wasd:
            var keys: Set<ActiveInput> = []
            if vec.x < -0.35 { keys.insert(.key(ElfSdlKey.a)) }
            if vec.x > 0.35 { keys.insert(.key(ElfSdlKey.d)) }
            if vec.y < -0.35 { keys.insert(.key(ElfSdlKey.w)) }
            if vec.y > 0.35 { keys.insert(.key(ElfSdlKey.s)) }
            setSourceInputs(source, keys)
        case .wheel:
            if abs(vec.y) > 0.45 && now - lastWheelTime >= 0.14 {
                lastWheelTime = now
                injectWheel(vec.y < 0 ? 2 : -2)
            }
        }
    }

    // MARK: - Physical Controllers & CoreHaptics

    private func attachPhysicalControllers() {
        activeController = GCController.controllers().first { $0.extendedGamepad != nil }
        prepareHaptics()
    }

    @objc private func controllerDidConnect(_ note: Notification) {
        if activeController == nil, let ctrl = note.object as? GCController, ctrl.extendedGamepad != nil {
            activeController = ctrl
            prepareHaptics()
        }
    }

    @objc private func controllerDidDisconnect(_ note: Notification) {
        if let ctrl = note.object as? GCController, ctrl === activeController {
            activeController = GCController.controllers().first { $0.extendedGamepad != nil && $0 !== ctrl }
            prepareHaptics()
        }
    }

    @objc private func appDidEnterBackground() {
        HubScreenAwake.handleAppBackground()
    }

    @objc private func appDidBecomeActive() {
        guard !isTornDown, !isExiting else { return }
        HubScreenAwake.applyEnabled(HubScreenAwake.isEnabled)
        guard profile.rumbleEnabled else { return }
        if let engine = hapticEngine {
            try? engine.start()
        } else {
            prepareHaptics()
        }
    }

    private func prepareHaptics() {
        hapticEngine?.stop(completionHandler: nil)
        hapticEngine = nil
        guard !isTornDown, profile.rumbleEnabled, let haptics = activeController?.haptics,
              let engine = haptics.createEngine(withLocality: .default) else { return }
        engine.isAutoShutdownEnabled = true
        engine.resetHandler = { [weak self, weak engine] in
            guard let self, !self.isTornDown, let engine, self.hapticEngine === engine else { return }
            try? engine.start()
        }
        try? engine.start()
        hapticEngine = engine
    }

    private func triggerRumble() {
        guard !isTornDown, profile.rumbleEnabled, let hapticEngine else { return }
        let intensity = CHHapticEventParameter(parameterID: .hapticIntensity, value: 0.35)
        let sharpness = CHHapticEventParameter(parameterID: .hapticSharpness, value: 0.3)
        let event = CHHapticEvent(eventType: .hapticTransient, parameters: [intensity, sharpness], relativeTime: 0)
        if let pattern = try? CHHapticPattern(events: [event], parameters: []),
           let player = try? hapticEngine.makePlayer(with: pattern) {
            do {
                try player.start(atTime: CHHapticTimeImmediate)
            } catch {
                try? hapticEngine.start()
                try? player.start(atTime: CHHapticTimeImmediate)
            }
        }
    }

    // MARK: - Quick Menu & Screenshots

    @objc private func openQuickMenu() {
        guard !isTornDown, !isExiting, let host, host.presentedViewController == nil else { return }
        releaseAllInputs()
        menuPresented = true
        syncFloatingScreenshotVisibility()

        weak var weakPanel: UIViewController?
        let restoreGame: () -> Void = { [weak self, weak window] in
            guard let self, !self.isTornDown, !self.isExiting else { return }
            self.menuPresented = false
            self.syncFloatingScreenshotVisibility()
            guard let win = window else { return }
            win.makeKeyAndVisible()
            if #available(iOS 16.0, *) {
                win.rootViewController?.setNeedsUpdateOfSupportedInterfaceOrientations()
            }
        }

        let menuView = RuntimeGameMenuView(
            record: record,
            engine: engine,
            initialState: stateProvider(),
            virtualPadEnabled: profile.touchEnabled,
            virtualNintendoLayout: profile.virtualNintendoLayout,
            floatingScreenshotEnabled: floatingScreenshotEnabled,
            onToggleVirtualPad: { [weak self] in
                self?.toggleVirtualPad()
                return self?.profile.touchEnabled ?? false
            },
            onToggleAbxyLayout: { [weak self] in
                self?.toggleAbxyLayout()
                return self?.profile.virtualNintendoLayout ?? false
            },
            onToggleFloatingScreenshot: { [weak self] enabled in
                self?.setFloatingScreenshotEnabled(enabled)
            },
            onScreenshot: { [weak self] in
                self?.takeCleanScreenshot()
            },
            onDismiss: { [weak self] in
                self?.menuDismissDelegate = nil
                weakPanel?.dismiss(animated: true, completion: restoreGame)
            },
            onExitGame: { [weak self] in
                self?.isExiting = true
                self?.menuPresented = false
                self?.menuDismissDelegate = nil
                weakPanel?.dismiss(animated: false, completion: nil)
            }
        )
        .environment(\.locale, HubLanguage.current.locale)

        let controller = LandscapeHostingController(rootView: menuView)
        weakPanel = controller
        controller.modalPresentationStyle = .formSheet
        let dismissDelegate = MenuDismissDelegate { [weak self] in
            self?.menuDismissDelegate = nil
            restoreGame()
        }
        menuDismissDelegate = dismissDelegate
        controller.presentationController?.delegate = dismissDelegate
        host.present(controller, animated: true)
    }

    func takeCleanScreenshot() {
        HubPaths.ensureBaseDirectories()
        let fmt = DateFormatter()
        fmt.locale = Locale(identifier: "en_US_POSIX")
        fmt.dateFormat = "yyyyMMdd_HHmmss_SSS"
        let fileName = "\(HubPaths.sanitizeSlug(record.id))_\(fmt.string(from: Date())).bmp"
        let dest = HubPaths.screenshotsDir.appendingPathComponent(fileName)

        switch engine {
        case .ai6win: ai6_cmd_save_screenshot(dest.path)
        case .ai5win: ai5_cmd_save_screenshot(dest.path)
        }

        showToast(hubText("runtime.screenshot_saved"))

        if UserDefaults.standard.bool(forKey: GameSettingsStore.saveScreenshotToPhotosKey) {
            DispatchQueue.global(qos: .utility).async {
                let deadline = Date().addingTimeInterval(3.0)
                var readyImage: UIImage?
                while Date() < deadline {
                    if let data = try? Data(contentsOf: dest), data.count >= 54 {
                        let declaredSize = Int(data[2])
                            | (Int(data[3]) << 8)
                            | (Int(data[4]) << 16)
                            | (Int(data[5]) << 24)
                        if declaredSize > 0 && data.count >= declaredSize, let img = UIImage(data: data) {
                            readyImage = img
                            break
                        }
                    }
                    Thread.sleep(forTimeInterval: 0.1)
                }
                guard let img = readyImage else { return }
                PHPhotoLibrary.requestAuthorization(for: .addOnly) { status in
                    guard status == .authorized || status == .limited else { return }
                    PHPhotoLibrary.shared().performChanges {
                        PHAssetChangeRequest.creationRequestForAsset(from: img)
                    }
                }
            }
        }
    }

    private func showToast(_ text: String) {
        let label = UILabel()
        label.text = "  \(text)  "
        label.font = .systemFont(ofSize: 13, weight: .semibold)
        label.textColor = .white
        label.backgroundColor = UIColor.black.withAlphaComponent(0.75)
        label.layer.cornerRadius = 14
        label.clipsToBounds = true
        label.sizeToFit()
        let safe = bounds.inset(by: safeAreaInsets)
        label.frame = CGRect(
            x: safe.midX - (label.bounds.width + 16) / 2,
            y: safe.minY + 48,
            width: label.bounds.width + 16,
            height: 28
        )
        label.alpha = 0
        addSubview(label)
        UIView.animate(withDuration: 0.2, animations: { label.alpha = 1 }) { _ in
            UIView.animate(withDuration: 0.25, delay: 1.5, options: [], animations: { label.alpha = 0 }) { _ in
                label.removeFromSuperview()
            }
        }
    }
}

private final class MenuDismissDelegate: NSObject, UIAdaptivePresentationControllerDelegate {
    private let onDismiss: () -> Void

    init(onDismiss: @escaping () -> Void) {
        self.onDismiss = onDismiss
    }

    func presentationControllerDidDismiss(_ presentationController: UIPresentationController) {
        onDismiss()
    }
}

private final class PadControlView: UIView {
    let spec: PadControl
    private let onInput: (CGPoint?) -> Void
    private let label = UILabel()
    private let knob = UIView()
    private var activeTouch: UITouch?

    init(spec: PadControl, opacity: Double, onInput: @escaping (CGPoint?) -> Void) {
        self.spec = spec
        self.onInput = onInput
        super.init(frame: .zero)

        backgroundColor = UIColor.black.withAlphaComponent(0.35 * opacity)
        layer.borderWidth = 1.5
        layer.borderColor = UIColor.white.withAlphaComponent(0.55 * opacity).cgColor

        if spec.axis != nil {
            knob.backgroundColor = UIColor.white.withAlphaComponent(0.45 * opacity)
            knob.isUserInteractionEnabled = false
            addSubview(knob)
        } else {
            label.text = spec.title
            label.font = .systemFont(ofSize: 13, weight: .bold)
            label.textColor = UIColor.white.withAlphaComponent(0.92 * opacity)
            label.textAlignment = .center
            label.isUserInteractionEnabled = false
            addSubview(label)
        }
    }

    required init?(coder: NSCoder) { nil }

    override func layoutSubviews() {
        super.layoutSubviews()
        label.frame = bounds.insetBy(dx: 4, dy: 2)
        if spec.axis != nil {
            let kSize = min(bounds.width, bounds.height) * 0.42
            knob.bounds = CGRect(x: 0, y: 0, width: kSize, height: kSize)
            knob.layer.cornerRadius = kSize / 2
            if activeTouch == nil {
                knob.center = CGPoint(x: bounds.midX, y: bounds.midY)
            }
        }
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard activeTouch == nil, let touch = touches.first else { return }
        activeTouch = touch
        alpha = 1.0
        if spec.axis != nil {
            updateStick(for: touch)
        } else {
            onInput(.zero)
        }
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let activeTouch, touches.contains(activeTouch), spec.axis != nil else { return }
        updateStick(for: activeTouch)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let activeTouch, touches.contains(activeTouch) else { return }
        endTouch()
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let activeTouch, touches.contains(activeTouch) else { return }
        endTouch()
    }

    private func updateStick(for touch: UITouch) {
        let center = CGPoint(x: bounds.midX, y: bounds.midY)
        let loc = touch.location(in: self)
        let radius = max(12, min(bounds.width, bounds.height) * 0.42)
        let dx = loc.x - center.x
        let dy = loc.y - center.y
        let dist = hypot(dx, dy)
        let clampedDist = min(dist, radius)
        let nx = dist > 0.001 ? (dx / dist) * (clampedDist / radius) : 0
        let ny = dist > 0.001 ? (dy / dist) * (clampedDist / radius) : 0
        knob.center = CGPoint(x: center.x + nx * radius, y: center.y + ny * radius)
        onInput(CGPoint(x: nx, y: ny))
    }

    private func endTouch() {
        activeTouch = nil
        knob.center = CGPoint(x: bounds.midX, y: bounds.midY)
        onInput(nil)
    }
}
