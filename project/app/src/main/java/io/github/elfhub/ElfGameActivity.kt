package io.github.elfhub

import android.animation.Animator
import android.animation.AnimatorListenerAdapter
import android.app.AlertDialog
import android.app.Dialog
import android.content.Context
import android.content.Intent
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.hardware.input.InputManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.os.SystemClock
import android.util.Log
import android.util.TypedValue
import android.view.ContextThemeWrapper
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.view.WindowInsets
import android.view.WindowManager
import android.view.animation.DecelerateInterpolator
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import org.libsdl.app.SDLActivity
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Dual-engine SDL2 runtime activity running in the isolated `:game` process.
 * Loads either `libai6_engine.so` (AI6WIN) or `libai5_engine.so` (AI5WIN) based on EXTRA_ENGINE.
 * Provides ElfHub's floating in-game quick menu, VirtualGamepadView (with 3D Exploration D-Pad preset),
 * physical Bluetooth/USB gamepad routing, developer debug HUD, and crash report integration.
 */
class ElfGameActivity : SDLActivity() {
    companion object {
        private const val TAG = "ElfGameActivity"
        const val EXTRA_GAME_ID = "EXTRA_GAME_ID"
        const val EXTRA_GAME_DIR = "EXTRA_GAME_DIR"
        const val EXTRA_SAVE_DIR = "EXTRA_SAVE_DIR"
        const val EXTRA_ENGINE = "EXTRA_ENGINE"
        const val EXTRA_ENCODING = "EXTRA_ENCODING"
        const val EXTRA_AI5_GAME_ID = "EXTRA_AI5_GAME_ID"
        const val EXTRA_GAME_TITLE = "EXTRA_GAME_TITLE"
        const val EXTRA_GAME_FONT = "EXTRA_GAME_FONT"

        @JvmStatic
        fun appendDeveloperEngineArgs(args: MutableList<String>, config: DeveloperConfig.Config) {
            args.addAll(DeveloperConfig.parseExtraArgs(config.extraEngineArgs))
        }
    }

    private data class LaunchConfig(
        val gameId: String,
        val gameDir: String,
        val saveDir: String,
        val engineMode: ElfEngine,
        val encoding: String,
        val ai5GameId: String,
        val hasExplicitAi5GameId: Boolean,
        val gameTitle: String,
        val customFontPath: String
    )

    private val launchConfigLock = Any()
    @Volatile
    private var launchConfig: LaunchConfig? = null

    private val gameId: String get() = launchConfig?.gameId.orEmpty()
    private val gameDir: String get() = launchConfig?.gameDir.orEmpty()
    private val saveDir: String get() = launchConfig?.saveDir.orEmpty()
    private val engineMode: ElfEngine get() = launchConfig?.engineMode ?: ElfEngine.AI6WIN
    private val encoding: String get() = launchConfig?.encoding ?: AppSettings.ENCODING_AUTO
    private val ai5GameId: String get() = launchConfig?.ai5GameId.orEmpty()
    private val gameTitle: String get() = launchConfig?.gameTitle.orEmpty()

    private val mainHandler = Handler(Looper.getMainLooper())
    private val highRefreshRate by lazy { HighRefreshRate.WindowController(this) }
    private var gamepadView: VirtualGamepadView? = null
    private var cursorOverlay: VirtualCursorOverlayView? = null
    private var floatingOverlay: ElfFloatingOverlay? = null
    private var aiTranslatorOverlay: FloatingTranslatorOverlay? = null
    private var developerDebugHud: DeveloperDebugHud? = null
    private var gamepadConfigDialog: AlertDialog? = null
    private var touchGuideDialog: AlertDialog? = null
    private var exitConfirmDialog: Dialog? = null
    private var currentGamepadProfile: GamepadProfile = GamepadProfile()
    private var backInvokedCallback: Any? = null
    private var inputDeviceListener: InputManager.InputDeviceListener? = null
    private var surfaceLayoutListener: View.OnLayoutChangeListener? = null
    private var backHandledInCurrentGesture = false
    private var lastBackDispatchMs = 0L
    private var lastForegroundTransitionMs = 0L
    private var skipLatched = false
    private var autoLatched = false
    @Volatile private var screenshotInFlight = false
    @Volatile private var exitRequested = false

    private val fullscreenFollowUpRunnable = Runnable {
        if (!isFinishing && !isDestroyed && hasWindowFocus() && !hasActiveOverlayDialog()) {
            applyImmersiveFullscreen(scheduleFollowUps = false)
        }
    }

    private val insetsRehideRunnable = Runnable {
        if (!isFinishing && !isDestroyed && hasWindowFocus() && !hasActiveOverlayDialog()) {
            applyImmersiveFullscreen(scheduleFollowUps = false)
        }
    }

    private val fallbackFinishRunnable = Runnable {
        if (!isFinishing && !isDestroyed) {
            finish()
        }
    }

    override fun shouldStartFullscreen(): Boolean = true

    override fun setOrientationBis(w: Int, h: Int, resizable: Boolean, hint: String?) {
        // Keep ElfGameActivity locked to sensorLandscape regardless of SDL_WINDOW_RESIZABLE.
        requestedOrientation = android.content.pm.ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
    }

    override fun attachBaseContext(newBase: Context) {
        super.attachBaseContext(AppSettings.wrapThemeContext(newBase))
    }

    private fun ensureLaunchConfig(src: Intent? = intent): LaunchConfig {
        launchConfig?.let { return it }
        synchronized(launchConfigLock) {
            launchConfig?.let { return it }
            val rawGameDir = src?.getStringExtra(EXTRA_GAME_DIR)?.trim().orEmpty()
            val rawGameId = src?.getStringExtra(EXTRA_GAME_ID)?.trim().orEmpty()
            val rawEngine = ElfEngine.fromId(src?.getStringExtra(EXTRA_ENGINE))
            val fallbackGame = if (rawGameDir.isEmpty() && rawGameId.isNotEmpty()) {
                runCatching { GameList.findInstalledById(this, rawGameId) }.getOrNull()
            } else {
                null
            }

            val resolvedGameDir = rawGameDir.ifEmpty { fallbackGame?.gameRoot?.absolutePath.orEmpty() }
            val resolvedGameId = rawGameId.ifEmpty { File(resolvedGameDir).name.ifBlank { "elf_game" } }
            val catalogEntry = GameCatalog.findById(resolvedGameId)
            val resolvedEngine = rawEngine
                ?: fallbackGame?.effectiveEngine(this)
                ?: catalogEntry?.engine
                ?: ElfEngine.AI6WIN
            val resolvedSaveDir = src?.getStringExtra(EXTRA_SAVE_DIR)?.trim()?.takeIf { it.isNotEmpty() }
                ?: AppStorage.gameSaveDirPath(this, resolvedGameId).absolutePath
            val rawEncoding = src?.getStringExtra(EXTRA_ENCODING)?.trim()
            val resolvedEncoding = if (!rawEncoding.isNullOrEmpty()) {
                AppSettings.normalizeEncoding(rawEncoding)
            } else {
                fallbackGame?.effectiveEncoding(this) ?: AppSettings.getGameEncodingOverride(this, resolvedGameId)
            }
            val rawAi5Id = src?.getStringExtra(EXTRA_AI5_GAME_ID)?.trim()
            val hasExplicitAi5 = !rawAi5Id.isNullOrEmpty()
            val resolvedAi5Id = if (resolvedEngine == ElfEngine.AI5WIN) {
                if (hasExplicitAi5) {
                    rawAi5Id!!
                } else {
                    fallbackGame?.ai5GameId
                        ?: fallbackGame?.entry?.ai5GameId
                        ?: catalogEntry?.ai5GameId
                        ?: catalogEntry?.id
                        ?: ""
                }
            } else {
                ""
            }
            val resolvedTitle = src?.getStringExtra(EXTRA_GAME_TITLE)?.trim()?.takeIf { it.isNotEmpty() }
                ?: fallbackGame?.entry?.localizedTitle(this)
                ?: ElfRuntimeUtils.entryFor(this, resolvedGameId).localizedTitle(this)
            val resolvedCustomFont = if (src != null && src.hasExtra(EXTRA_GAME_FONT)) {
                src.getStringExtra(EXTRA_GAME_FONT)?.trim().orEmpty()
            } else {
                GameFontSettings.resolveFont(this, resolvedGameId)?.absolutePath.orEmpty()
            }

            val cfg = LaunchConfig(
                gameId = resolvedGameId,
                gameDir = resolvedGameDir,
                saveDir = resolvedSaveDir,
                engineMode = resolvedEngine,
                encoding = resolvedEncoding,
                ai5GameId = resolvedAi5Id,
                hasExplicitAi5GameId = hasExplicitAi5,
                gameTitle = resolvedTitle,
                customFontPath = resolvedCustomFont
            )
            launchConfig = cfg
            return cfg
        }
    }

    override fun getLibraries(): Array<String> {
        val eng = ensureLaunchConfig(intent).engineMode
        return when (eng) {
            ElfEngine.AI6WIN -> arrayOf("SDL2", "ai6_engine")
            ElfEngine.AI5WIN -> arrayOf("SDL2", "ai5_engine")
        }
    }

    override fun getMainSharedObject(): String {
        val eng = ensureLaunchConfig(intent).engineMode
        val libName = when (eng) {
            ElfEngine.AI6WIN -> "libai6_engine.so"
            ElfEngine.AI5WIN -> "libai5_engine.so"
        }
        return applicationInfo.nativeLibraryDir + "/" + libName
    }

    override fun getArguments(): Array<String> {
        val cfg = launchConfig ?: ensureLaunchConfig(intent)
        if (cfg.saveDir.isNotEmpty()) {
            runCatching {
                val sd = File(cfg.saveDir)
                sd.mkdirs()
                sd.parentFile?.let { AppStorage.ensureNoMedia(it) }
            }
        }
        val devCfg = DeveloperConfig.load(this)
        val fontPath = ElfRuntimeUtils.resolveFontPath(this, cfg.customFontPath)
        val crashLogPath = File(getExternalFilesDir(null) ?: filesDir, "crash.log").absolutePath
        runCatching { SDLActivity.nativeSetenv("ELFHUB_CRASH_LOG_PATH", crashLogPath) }
        if (devCfg.fullLogEnabled) {
            runCatching {
                val fullLogPath = DeveloperLogger.fullLogFile(this).absolutePath
                SDLActivity.nativeSetenv("ELFHUB_FULL_LOG_PATH", fullLogPath)
            }
        }
        if (devCfg.sdlVerboseLog) {
            runCatching { SDLActivity.nativeSetenv("SDL_EVENT_LOGGING", "1") }
        }
        when (devCfg.vsyncOverride) {
            DeveloperConfig.VSYNC_ON -> runCatching { SDLActivity.nativeSetenv("SDL_RENDER_VSYNC", "1") }
            DeveloperConfig.VSYNC_OFF -> runCatching { SDLActivity.nativeSetenv("SDL_RENDER_VSYNC", "0") }
        }
        if (devCfg.audioDriverOverride != DeveloperConfig.AUDIO_AUTO) {
            runCatching { SDLActivity.nativeSetenv("SDL_AUDIODRIVER", devCfg.audioDriverOverride) }
        }
        runCatching {
            SDLActivity.nativeSetenv("SDL_VIDEO_ALLOW_SCREENSAVER", if (devCfg.keepScreenOn) "0" else "1")
        }
        val args = mutableListOf(
            "--game-dir", cfg.gameDir,
            "--save-dir", cfg.saveDir,
            "--font", fontPath,
            "--encoding", cfg.encoding
        )
        if (cfg.engineMode == ElfEngine.AI6WIN) {
            val catalogEntry = GameCatalog.findById(cfg.gameId)
            val savedMult = AppSettings.getGameSpeedMult(this, cfg.gameId)
            if (cfg.gameId.isNotEmpty()) {
                args += "--game-id"
                args += cfg.gameId
            }
            if (catalogEntry != null) {
                args += "--width"
                args += catalogEntry.width.toString()
                args += "--height"
                args += catalogEntry.height.toString()
            }
            args += "--speed"
            args += savedMult.toString()
        } else if (cfg.engineMode == ElfEngine.AI5WIN) {
            val effectiveAi5Id = if (cfg.hasExplicitAi5GameId || cfg.gameDir.isEmpty()) {
                cfg.ai5GameId
            } else {
                GameCatalog.detectAi5GameId(File(cfg.gameDir), GameCatalog.findById(cfg.gameId), cfg.encoding)
                    ?: cfg.ai5GameId
            }
            if (effectiveAi5Id.isNotEmpty()) {
                args += "--game-id"
                args += effectiveAi5Id
            }
            args += "--controller-disable"
        }
        appendDeveloperEngineArgs(args, devCfg)
        DeveloperLogger.logIfEnabled(
            this,
            TAG,
            "INFO",
            "Launch engine=${cfg.engineMode.id} gameId=${cfg.gameId} font=$fontPath args=${args.joinToString(" ")}"
        )
        return args.toTypedArray()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        ErrorReportKit.installUncaughtExceptionHandler(this)
        ErrorReportKit.ensureSeenBaselineInitialized(this, offsetMs = -1000L)
        val cfg = ensureLaunchConfig(intent)
        ElfEngineBridge.setActiveEngine(cfg.engineMode)
        ElfEngineBridge.setActiveGameId(cfg.gameId)
        ElfEngineBridge.setActiveGameDir(cfg.gameDir)
        super.onCreate(savedInstanceState)

        ElfEngineBridge.markEngineReady(!mBrokenLibraries)
        if (mBrokenLibraries) {
            return
        }
        AudioMixerDialog.loadAndApply(this, gameId)
        GamepadBridge.invalidateCanvasSizeCache()
        GamepadBridge.surfaceProvider = { mSurface }
        lastForegroundTransitionMs = SystemClock.uptimeMillis()
        applyImmersiveFullscreen(scheduleFollowUps = true)
        installWindowInsetsWatcher()
        highRefreshRate.apply()
        applyKeepScreenOn()
        AppSettings.setRunningGameIdSync(this, gameId)

        attachOverlays()
        registerModernBackCallback()
        registerControllerDisconnectListener()
    }

    private fun registerControllerDisconnectListener() {
        val im = getSystemService(Context.INPUT_SERVICE) as? InputManager ?: return
        if (inputDeviceListener != null) return
        val listener = object : InputManager.InputDeviceListener {
            override fun onInputDeviceAdded(deviceId: Int) {
                GamepadBridge.invalidateDeviceCaps(deviceId)
            }
            override fun onInputDeviceChanged(deviceId: Int) {
                GamepadBridge.invalidateDeviceCaps(deviceId)
            }
            override fun onInputDeviceRemoved(deviceId: Int) {
                GamepadBridge.onAndroidControllerRemoved(deviceId)
            }
        }
        inputDeviceListener = listener
        runCatching { im.registerInputDeviceListener(listener, mainHandler) }
    }

    private fun unregisterControllerDisconnectListener() {
        val listener = inputDeviceListener ?: return
        inputDeviceListener = null
        val im = getSystemService(Context.INPUT_SERVICE) as? InputManager ?: return
        runCatching { im.unregisterInputDeviceListener(listener) }
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        val incomingId = intent?.getStringExtra(EXTRA_GAME_ID)?.takeIf { it.isNotBlank() }
        if (incomingId != null && incomingId != gameId) {
            AppSettings.setRunningGameIdSync(this, gameId)
            Toast.makeText(
                this,
                GamepadBridge.tr(
                    this,
                    "《$gameTitle》仍在后台运行，请先退出当前游戏后再启动其他游戏",
                    "「$gameTitle」が実行中です。終了してから他のゲームを起動してください",
                    "\"$gameTitle\" is still running. Exit it before launching another game."
                ),
                Toast.LENGTH_LONG
            ).show()
        }
    }

    internal fun applyKeepScreenOn() {
        val win = window ?: return
        GameScreenOn.applyFromSettings(this, win)
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        highRefreshRate.apply()
        applyKeepScreenOn()
    }

    override fun onStart() {
        super.onStart()
        lastForegroundTransitionMs = SystemClock.uptimeMillis()
        applyImmersiveFullscreen(scheduleFollowUps = true)
        highRefreshRate.startListening()
        applyKeepScreenOn()
    }

    override fun onResume() {
        super.onResume()
        lastForegroundTransitionMs = SystemClock.uptimeMillis()
        applyImmersiveFullscreen(scheduleFollowUps = true)
        highRefreshRate.apply()
        applyKeepScreenOn()
        AudioMixerDialog.loadAndApply(this, gameId)
        floatingOverlay?.syncVisibility()
        floatingOverlay?.refreshSpeedBadge()
        syncSkipAndAutoFromNative()
        reloadGamepadProfile()
        aiTranslatorOverlay?.onActivityResume()
    }

    override fun onStop() {
        highRefreshRate.stopListening()
        super.onStop()
    }

    override fun onPause() {
        aiTranslatorOverlay?.onActivityPause()
        cancelFullscreenFollowUps()
        resetSkipAndAutoLatches(notifyNative = !exitRequested)
        releaseAllRuntimeInputs()
        val sd = saveDir
        if (sd.isNotBlank()) {
            WebDavSaveSync.triggerBackgroundUploadAsync(this, File(sd))
        }
        super.onPause()
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        lastForegroundTransitionMs = SystemClock.uptimeMillis()
        applyImmersiveFullscreen(scheduleFollowUps = true)
        highRefreshRate.apply()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) {
            if (!isFinishing && !isDestroyed) {
                lastForegroundTransitionMs = SystemClock.uptimeMillis()
                applyImmersiveFullscreen(scheduleFollowUps = true)
                highRefreshRate.apply()
                applyKeepScreenOn()
                window?.decorView?.post {
                    if (!isFinishing && !isDestroyed && hasWindowFocus()) {
                        applyKeepScreenOn()
                    }
                }
                syncSkipAndAutoFromNative()
            }
        } else {
            cancelFullscreenFollowUps()
            // Preserve skip/cursor latches while an in-game dialog (floating menu, etc.) temporarily takes focus.
            releaseAllRuntimeInputs(clearToggleLatches = false)
        }
    }

    internal fun syncSkipAndAutoFromNative() {
        if (engineMode != ElfEngine.AI6WIN || !ElfEngineBridge.isEngineReady()) return
        val state = ElfEngineBridge.getAi6SkipAutoStateSafe()
        if (state < 0) return
        val nativeSkip = (state and ElfEngineBridge.AI6_STATE_SKIP_BIT) != 0
        val nativeAuto = (state and ElfEngineBridge.AI6_STATE_AUTO_BIT) != 0
        skipLatched = nativeSkip
        autoLatched = nativeAuto
        GamepadBridge.syncCtrlSkipLatchVisual(nativeSkip)
        floatingOverlay?.setSkipLatched(nativeSkip)
        floatingOverlay?.setAutoLatched(nativeAuto)
        gamepadView?.setCtrlToggleLatched(nativeSkip)
    }

    private fun resetSkipAndAutoLatches(notifyNative: Boolean) {
        if (engineMode == ElfEngine.AI6WIN) {
            if (notifyNative) {
                ElfEngineBridge.setAi6SkipSafe(false)
                ElfEngineBridge.setAi6AutoSafe(false)
            }
            skipLatched = false
            autoLatched = false
            GamepadBridge.syncCtrlSkipLatchVisual(false)
            floatingOverlay?.setSkipLatched(false)
            floatingOverlay?.setAutoLatched(false)
            gamepadView?.setCtrlToggleLatched(false)
            return
        }
        if (GamepadBridge.isCtrlSkipLatched() || skipLatched) {
            GamepadBridge.setCtrlSkipLatched(false, notifyNative = notifyNative)
        }
        skipLatched = false
        if (autoLatched) {
            autoLatched = false
            floatingOverlay?.setAutoLatched(false)
            if (notifyNative) {
                ElfEngineBridge.toggleAutoSafe()
            }
        }
    }

    private fun releaseAllRuntimeInputs(clearToggleLatches: Boolean = true) {
        if (exitRequested) {
            gamepadView?.releaseAllInputs(notifyNative = false, clearToggleLatches = true)
            GamepadBridge.clearLocalVirtualInputState(clearToggleLatches = true)
            ElfEngineBridge.resetMouseButtons(notifyNative = false)
        } else {
            val gp = gamepadView
            if (gp != null) {
                gp.releaseAllInputs(notifyNative = true, clearToggleLatches = clearToggleLatches)
            } else {
                runCatching { GamepadBridge.nativeClearVirtualInputs(clearToggleLatches = clearToggleLatches) }
            }
            ElfEngineBridge.resetMouseButtons(notifyNative = true)
        }
    }

    override fun onDestroy() {
        highRefreshRate.stopListening()
        cancelFullscreenFollowUps()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            runCatching { window?.decorView?.setOnApplyWindowInsetsListener(null) }
        }
        runCatching { window?.decorView?.removeCallbacks(fallbackFinishRunnable) }
        unregisterModernBackCallback()
        unregisterControllerDisconnectListener()
        surfaceLayoutListener?.let { listener ->
            runCatching { mSurface?.removeOnLayoutChangeListener(listener) }
        }
        surfaceLayoutListener = null
        GamepadBridge.surfaceProvider = null
        GamepadBridge.onEmulatorCommand = null
        GamepadBridge.onCtrlToggleChanged = null
        GamepadBridge.onCursorUpdated = null
        GamepadBridge.invalidateCanvasSizeCache()
        cursorOverlay?.hide()
        cursorOverlay = null
        if (exitRequested) {
            gamepadView?.releaseAllInputs(notifyNative = false)
            GamepadBridge.clearLocalVirtualInputState()
        } else {
            gamepadView?.releaseAllInputs(notifyNative = false)
            runCatching { GamepadBridge.nativeClearVirtualInputs() }
        }
        ElfEngineBridge.resetMouseButtons(notifyNative = false)
        try { if (exitConfirmDialog?.isShowing == true) exitConfirmDialog?.dismiss() } catch (_: Throwable) {}
        exitConfirmDialog = null
        try { if (gamepadConfigDialog?.isShowing == true) gamepadConfigDialog?.dismiss() } catch (_: Throwable) {}
        gamepadConfigDialog = null
        try { if (touchGuideDialog?.isShowing == true) touchGuideDialog?.dismiss() } catch (_: Throwable) {}
        touchGuideDialog = null
        developerDebugHud?.detach()
        developerDebugHud = null
        val aiCacheFlushThread = aiTranslatorOverlay?.destroy()
        aiTranslatorOverlay = null
        floatingOverlay?.detach()
        AppSettings.clearRunningGameIdSync(this)
        // Wake the per-game hub (main process) so its play button switches back to "Start Game"
        // without polling when :game finishes tearing down after the hub has already resumed.
        try {
            sendBroadcast(Intent(ElfRuntimeUtils.ACTION_GAME_PROCESS_EXITED).setPackage(packageName))
        } catch (_: Throwable) {
        }
        GamepadBridge.flushPendingSaves()
        exitRequested = true
        ElfEngineBridge.requestQuitSafe()
        ElfEngineBridge.markEngineReady(false)
        ElfEngineBridge.setActiveGameDir(null)
        GamepadBridge.resetIniResolutionCache()
        if (!mBrokenLibraries) {
            runCatching { SDLActivity.nativeSendQuit() }
        }
        val sdlThread = mSDLThread
        if (sdlThread != null && sdlThread.isAlive) {
            runCatching { sdlThread.join(1200L) }
        }
        if (sdlThread != null && sdlThread.isAlive) {
            Log.w(TAG, "SDL thread still alive after 1200ms; terminating :game process directly")
            if (aiCacheFlushThread != null && aiCacheFlushThread.isAlive) {
                runCatching { aiCacheFlushThread.join(1000L) }
            }
            GamepadBridge.flushPendingSaves()
            Process.killProcess(Process.myPid())
            return
        }
        try {
            super.onDestroy()
        } finally {
            if (aiCacheFlushThread != null && aiCacheFlushThread.isAlive) {
                runCatching { aiCacheFlushThread.join(1000L) }
            }
            GamepadBridge.flushPendingSaves()
            Process.killProcess(Process.myPid())
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        if (ErrorReportKit.handleActivityResult(this, requestCode, resultCode, data)) {
            return
        }
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
    }

    private fun hasActiveOverlayDialog(): Boolean =
        exitConfirmDialog?.isShowing == true ||
            gamepadConfigDialog?.isShowing == true ||
            touchGuideDialog?.isShowing == true ||
            floatingOverlay?.isMenuShowing() == true

    private fun cancelFullscreenFollowUps() {
        mainHandler.removeCallbacks(fullscreenFollowUpRunnable)
        mainHandler.removeCallbacks(insetsRehideRunnable)
    }

    private fun scheduleInsetsRehide(delayMs: Long) {
        mainHandler.removeCallbacks(insetsRehideRunnable)
        mainHandler.postDelayed(insetsRehideRunnable, delayMs)
    }

    private fun installWindowInsetsWatcher() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return
        val decor = window?.decorView ?: return
        decor.setOnApplyWindowInsetsListener { v, insets ->
            val result = v.onApplyWindowInsets(insets)
            val imeVisible = insets.isVisible(WindowInsets.Type.ime())
            val barsVisible = insets.isVisible(WindowInsets.Type.statusBars()) ||
                insets.isVisible(WindowInsets.Type.navigationBars())
            if (barsVisible && !imeVisible && !isFinishing && !isDestroyed && hasWindowFocus() && !hasActiveOverlayDialog()) {
                val sinceTransition = SystemClock.uptimeMillis() - lastForegroundTransitionMs
                val delayMs = if (sinceTransition in 0L..1800L) 80L else 2000L
                scheduleInsetsRehide(delayMs)
            }
            result
        }
    }

    internal fun reapplyImmersiveFullscreen(scheduleFollowUps: Boolean = true) {
        if (isFinishing || isDestroyed) return
        lastForegroundTransitionMs = SystemClock.uptimeMillis()
        applyImmersiveFullscreen(scheduleFollowUps)
    }

    private fun applyImmersiveFullscreen(scheduleFollowUps: Boolean = false) {
        if (isFinishing || isDestroyed) return
        val win = window ?: return
        SDLActivity.applyWindowFullscreenStyle(win, true)
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) {
            @Suppress("DEPRECATION")
            val insets = win.decorView.rootWindowInsets
            @Suppress("DEPRECATION")
            val hasStaleInsets = insets != null && (
                insets.systemWindowInsetTop > 0 ||
                    insets.systemWindowInsetBottom > 0 ||
                    insets.systemWindowInsetLeft > 0 ||
                    insets.systemWindowInsetRight > 0
                )
            if (hasStaleInsets) {
                @Suppress("DEPRECATION")
                val flags = View.SYSTEM_UI_FLAG_FULLSCREEN or
                    View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                    View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                    View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or
                    View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION or
                    View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                @Suppress("DEPRECATION")
                run {
                    // Reset cached mSystemUiVisibility so Android 8-10 actually dispatches re-hide.
                    win.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                    win.decorView.systemUiVisibility = flags
                }
            }
        }
        findViewById<View>(android.R.id.content)?.let { content ->
            if (content.paddingLeft != 0 || content.paddingTop != 0 || content.paddingRight != 0 || content.paddingBottom != 0) {
                content.setPadding(0, 0, 0, 0)
            }
        }
        mLayout?.let { layout ->
            if (layout.paddingLeft != 0 || layout.paddingTop != 0 || layout.paddingRight != 0 || layout.paddingBottom != 0) {
                layout.setPadding(0, 0, 0, 0)
            }
        }
        if (scheduleFollowUps) {
            mainHandler.removeCallbacks(fullscreenFollowUpRunnable)
            mainHandler.post(fullscreenFollowUpRunnable)
            mainHandler.postDelayed(fullscreenFollowUpRunnable, 150L)
            mainHandler.postDelayed(fullscreenFollowUpRunnable, 450L)
        }
    }

    private fun registerModernBackCallback() {
        if (Build.VERSION.SDK_INT >= 33 && backInvokedCallback == null) {
            val cb = OnBackInvokedCallback {
                handleGameBackPressed()
            }
            onBackInvokedDispatcher.registerOnBackInvokedCallback(
                OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                cb
            )
            backInvokedCallback = cb
        }
    }

    private fun unregisterModernBackCallback() {
        if (Build.VERSION.SDK_INT >= 33) {
            val cb = backInvokedCallback as? OnBackInvokedCallback ?: return
            try {
                onBackInvokedDispatcher.unregisterOnBackInvokedCallback(cb)
            } catch (_: Throwable) {
            }
            backInvokedCallback = null
        }
    }

    private fun handleGameBackPressed() {
        if (exitRequested || isFinishing || isDestroyed) return
        if (exitConfirmDialog?.isShowing == true) return
        val now = SystemClock.uptimeMillis()
        if (now - lastBackDispatchMs < 350L) return
        lastBackDispatchMs = now
        // Back opens the ElfHub Floating Menu overlay (which includes Exit to ElfHub)
        if (floatingOverlay?.isMenuShowing() == true) {
            showExitConfirmDialog()
        } else {
            floatingOverlay?.openMainMenu() ?: showExitConfirmDialog()
        }
    }

    private fun playScreenshotShutterFlash() {
        if (isFinishing || isDestroyed) return
        val decor = window?.decorView as? ViewGroup ?: return
        val flashView = View(this).apply {
            setBackgroundColor(Color.WHITE)
            alpha = 0.38f
            isClickable = false
            isFocusable = false
            isFocusableInTouchMode = false
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        }
        decor.addView(
            flashView,
            ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        )
        flashView.animate()
            .alpha(0f)
            .setDuration(180L)
            .setListener(object : AnimatorListenerAdapter() {
                private var removed = false
                private fun cleanup() {
                    if (removed) return
                    removed = true
                    runCatching { (flashView.parent as? ViewGroup)?.removeView(flashView) }
                }
                override fun onAnimationEnd(animation: Animator) = cleanup()
                override fun onAnimationCancel(animation: Animator) = cleanup()
            })
            .start()
    }

    internal fun captureCleanScreenshot() {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            runOnUiThread { captureCleanScreenshot() }
            return
        }
        if (isFinishing || isDestroyed || screenshotInFlight) return
        screenshotInFlight = true

        floatingOverlay?.dismissTrackedDialogs()
        val prevGamepadVis = gamepadView?.visibility
        val prevCursorVis = cursorOverlay?.visibility
        floatingOverlay?.setTemporarilyHidden(true)
        gamepadView?.visibility = View.INVISIBLE
        cursorOverlay?.visibility = View.INVISIBLE
        aiTranslatorOverlay?.setTemporarilyHidden(true)
        developerDebugHud?.setTemporarilyHidden(true)

        fun restoreOverlays() {
            floatingOverlay?.setTemporarilyHidden(false)
            if (prevGamepadVis != null) gamepadView?.visibility = prevGamepadVis
            if (prevCursorVis != null) cursorOverlay?.visibility = prevCursorVis
            aiTranslatorOverlay?.setTemporarilyHidden(false)
            developerDebugHud?.setTemporarilyHidden(false)
            screenshotInFlight = false
        }

        mainHandler.postDelayed({
            if (isFinishing || isDestroyed) {
                screenshotInFlight = false
                return@postDelayed
            }
            try {
                captureScreenshot()
                playScreenshotShutterFlash()
            } finally {
                mainHandler.postDelayed({
                    if (!isFinishing && !isDestroyed) {
                        restoreOverlays()
                    } else {
                        screenshotInFlight = false
                    }
                }, 100L)
            }
        }, 80L)
    }

    private fun captureScreenshot() {
        if (engineMode == ElfEngine.AI5WIN) {
            val shotDir = File(saveDir, "Screenshots").absolutePath
            ElfEngineBridge.sendSdlKeySafe(ElfEngineBridge.SDLK_F10, true)
            ElfEngineBridge.sendSdlKeySafe(ElfEngineBridge.SDLK_F10, false)
            Toast.makeText(
                this,
                GamepadBridge.tr(
                    this,
                    "已触发截图（保存于 $shotDir）",
                    "スクリーンショットを保存しました（$shotDir）",
                    "Screenshot saved to $shotDir"
                ),
                Toast.LENGTH_SHORT
            ).show()
            return
        }
        val dir = AppStorage.screenshotsDir(this)
        val ts = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val safeId = gameId.replace(Regex("[^A-Za-z0-9._-]"), "_")
        val outFile = File(dir, "${safeId}_$ts.bmp")
        val rc = ElfEngineBridge.saveScreenshotSafe(outFile.absolutePath)
        val msg = if (rc == 0) {
            getString(R.string.ingame_screenshot_saved, outFile.name)
        } else {
            getString(R.string.ingame_screenshot_failed)
        }
        Toast.makeText(this, msg, Toast.LENGTH_SHORT).show()
    }

    private fun showExitConfirmDialog() {
        if (exitRequested || isFinishing || isDestroyed) return
        if (exitConfirmDialog?.isShowing == true) return

        val uiCtx = ContextThemeWrapper(
            AppSettings.wrapThemeContext(this),
            AppSettings.resolveThemeRes(this)
        )
        fun dp(v: Int): Int = UiKit.dpInt(uiCtx, v)

        val dialog = Dialog(this)
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE)
        exitConfirmDialog = dialog

        val dm = uiCtx.resources.displayMetrics
        val cardWidth = dp(332).coerceAtMost((dm.widthPixels - dp(48)).coerceAtLeast(dp(260)))
        val cardRadius = uiCtx.resources.getDimension(R.dimen.ui_radius_dialog)

        val card = LinearLayout(uiCtx).apply {
            orientation = LinearLayout.VERTICAL
            val padH = dp(24)
            setPadding(padH, dp(22), padH, dp(20))
            elevation = dp(20).toFloat()
            background = GradientDrawable().apply {
                cornerRadius = cardRadius
                setColor(UiKit.surfaceDialogColor(uiCtx))
                setStroke(dp(1), uiCtx.getColor(R.color.ui_outline))
            }
            clipToOutline = true
            isClickable = true
        }

        val titleView = TextView(uiCtx).apply {
            text = uiCtx.getString(R.string.game_exit_title)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 19f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(uiCtx.getColor(R.color.ui_text_primary))
        }
        card.addView(titleView, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))

        val messageView = TextView(uiCtx).apply {
            text = uiCtx.getString(R.string.game_exit_message)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 14.5f)
            setTextColor(uiCtx.getColor(R.color.ui_text_secondary))
            setLineSpacing(dp(3).toFloat(), 1.18f)
        }
        val msgScroll = ScrollView(uiCtx).apply {
            addView(messageView, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        }
        card.addView(msgScroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = dp(12)
        })

        val mediumFont = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        val btnRow = LinearLayout(uiCtx).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END or Gravity.CENTER_VERTICAL
        }

        val cancelBtn = Button(uiCtx).apply {
            text = uiCtx.getString(R.string.cancel)
            isAllCaps = false
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
            typeface = mediumFont
            gravity = Gravity.CENTER
            minHeight = dp(42)
            minimumHeight = dp(42)
            elevation = 0f
            stateListAnimator = null
            setPadding(dp(14), dp(8), dp(14), dp(8))
            background = uiCtx.getDrawable(R.drawable.bg_btn_tonal)?.mutate()
            setTextColor(uiCtx.getColor(R.color.ui_text_primary))
            setOnClickListener { dialog.dismiss() }
        }

        val confirmBtn = Button(uiCtx).apply {
            text = uiCtx.getString(R.string.game_exit_title)
            isAllCaps = false
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
            typeface = mediumFont
            gravity = Gravity.CENTER
            minHeight = dp(42)
            minimumHeight = dp(42)
            elevation = 0f
            stateListAnimator = null
            setPadding(dp(14), dp(8), dp(14), dp(8))
            background = uiCtx.getDrawable(R.drawable.bg_btn_filled)?.mutate()
            setTextColor(UiKit.onPrimaryColor(uiCtx))
            setOnClickListener {
                if (exitRequested) return@setOnClickListener
                exitRequested = true
                if (exitConfirmDialog === dialog) exitConfirmDialog = null
                runCatching { dialog.dismiss() }
                runCatching { GamepadBridge.nativeClearVirtualInputs() }
                ElfEngineBridge.requestQuitSafe()
                runCatching { SDLActivity.nativeSendQuit() }
                val sdlThread = mSDLThread
                if (sdlThread == null || !sdlThread.isAlive) {
                    finish()
                } else {
                    window?.decorView?.postDelayed(fallbackFinishRunnable, 2500L)
                }
            }
        }

        btnRow.addView(cancelBtn, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        btnRow.addView(confirmBtn, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = dp(10) })
        card.addView(btnRow, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = dp(22)
        })

        val backdrop = FrameLayout(this).apply {
            setOnClickListener { dialog.dismiss() }
            addView(card, FrameLayout.LayoutParams(cardWidth, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER))
        }

        dialog.setContentView(backdrop)
        dialog.setCancelable(true)
        dialog.setCanceledOnTouchOutside(true)
        dialog.setOnDismissListener {
            if (exitConfirmDialog === dialog) exitConfirmDialog = null
            if (!exitRequested && !isFinishing && !isDestroyed) {
                reapplyImmersiveFullscreen(scheduleFollowUps = true)
            }
        }
        dialog.setOnKeyListener { _, keyCode, event ->
            if (keyCode == KeyEvent.KEYCODE_BACK || keyCode == KeyEvent.KEYCODE_ESCAPE) {
                if (event.action == KeyEvent.ACTION_UP && !event.isCanceled) cancelBtn.performClick()
                true
            } else false
        }

        dialog.window?.apply {
            setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
            setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
            setGravity(Gravity.CENTER)
            setDimAmount(0.55f)
            addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND)
            addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE)
        }

        card.alpha = 0f
        card.scaleX = 0.96f
        card.scaleY = 0.96f
        if (isFinishing || isDestroyed) {
            if (exitConfirmDialog === dialog) exitConfirmDialog = null
            return
        }
        try {
            dialog.show()
        } catch (e: Exception) {
            Log.w(TAG, "Failed to show exit confirm dialog", e)
            if (exitConfirmDialog === dialog) exitConfirmDialog = null
            return
        }
        dialog.window?.let { dlgWin ->
            SDLActivity.applyWindowFullscreenStyle(dlgWin, true)
            dlgWin.clearFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE)
        }
        card.animate()
            .alpha(1f)
            .scaleX(1f)
            .scaleY(1f)
            .setDuration(140L)
            .setInterpolator(DecelerateInterpolator())
            .start()
    }

    private fun attachOverlays() {
        val root = findViewById<FrameLayout>(android.R.id.content)
            ?: (window.decorView as? FrameLayout)
            ?: return

        val gp = VirtualGamepadView(this).apply {
            passthroughTargetProvider = { mSurface }
        }
        gamepadView = gp
        root.addView(gp, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        val cursor = VirtualCursorOverlayView(this).apply {
            viewportTargetProvider = { mSurface }
        }
        cursorOverlay = cursor
        root.addView(cursor, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        mSurface?.let { surf ->
            val listener = View.OnLayoutChangeListener { _, l, t, r, b, oldL, oldT, oldR, oldB ->
                if (r - l != oldR - oldL || b - t != oldB - oldT || l != oldL || t != oldT) {
                    GamepadBridge.invalidateCanvasSizeCache()
                    cursorOverlay?.invalidate()
                }
            }
            surfaceLayoutListener = listener
            surf.addOnLayoutChangeListener(listener)
        }

        val overlay = ElfFloatingOverlay(
            activity = this,
            gameId = gameId,
            gameTitle = gameTitle,
            engine = engineMode,
            onToggleSkip = {
                if (engineMode == ElfEngine.AI6WIN) {
                    val state = ElfEngineBridge.getAi6SkipAutoStateSafe()
                    val currentSkip = if (state >= 0) (state and ElfEngineBridge.AI6_STATE_SKIP_BIT) != 0 else skipLatched
                    val target = !currentSkip
                    ElfEngineBridge.setAi6SkipSafe(target)
                    skipLatched = target
                    GamepadBridge.syncCtrlSkipLatchVisual(target)
                    floatingOverlay?.setSkipLatched(target)
                    gamepadView?.setCtrlToggleLatched(target)
                    if (target) {
                        autoLatched = false
                        floatingOverlay?.setAutoLatched(false)
                    }
                    target
                } else {
                    val next = !GamepadBridge.isCtrlSkipLatched()
                    GamepadBridge.setCtrlSkipLatched(next, notifyNative = true)
                    GamepadBridge.isCtrlSkipLatched()
                }
            },
            onToggleAuto = {
                if (engineMode == ElfEngine.AI6WIN) {
                    val state = ElfEngineBridge.getAi6SkipAutoStateSafe()
                    val currentAuto = if (state >= 0) (state and ElfEngineBridge.AI6_STATE_AUTO_BIT) != 0 else autoLatched
                    val target = !currentAuto
                    ElfEngineBridge.setAi6AutoSafe(target)
                    autoLatched = target
                    floatingOverlay?.setAutoLatched(target)
                    if (target) {
                        skipLatched = false
                        GamepadBridge.syncCtrlSkipLatchVisual(false)
                        floatingOverlay?.setSkipLatched(false)
                        gamepadView?.setCtrlToggleLatched(false)
                    }
                    target
                } else {
                    val next = !autoLatched
                    autoLatched = next
                    ElfEngineBridge.toggleAutoSafe()
                    floatingOverlay?.setAutoLatched(next)
                    if (next && GamepadBridge.isCtrlSkipLatched()) {
                        GamepadBridge.setCtrlSkipLatched(false, notifyNative = false)
                    }
                    next
                }
            },
            onOpenBacklog = { ElfEngineBridge.openBacklogSafe() },
            onQuickSave = { ElfEngineBridge.quickSaveSafe() },
            onQuickLoad = { ElfEngineBridge.quickLoadSafe() },
            onOpenSaveMenu = { isSave -> ElfEngineBridge.openSaveSafe(isSave) },
            onOpenConfig = { ElfEngineBridge.openConfigSafe() },
            onSpeedChanged = { mult -> ElfEngineBridge.setSpeedSafe(mult) },
            onToggleVirtualPad = {
                val toggled = currentGamepadProfile.copy(
                    virtual = currentGamepadProfile.virtual.copy(enabled = !currentGamepadProfile.virtual.enabled)
                )
                val saved = GamepadBridge.saveProfile(
                    this, toggled, gameId, GamepadBridge.hasPerGameOverride(this, gameId)
                )
                currentGamepadProfile = saved
                GamepadBridge.syncProfileToNative(saved)
                gamepadView?.setProfile(saved)
                saved.virtual.enabled
            },
            onOpenGamepadConfig = { openGamepadConfigDialog() },
            onOpenTouchGuide = { openTouchGuideDialog() },
            onScreenshot = { captureCleanScreenshot() },
            onReturnToTitle = {
                ElfEngineBridge.returnTitleSafe()
                resetSkipAndAutoLatches(notifyNative = false)
            },
            onExitGame = { showExitConfirmDialog() }
        )
        floatingOverlay = overlay
        ensureAiTranslatorAttached()
        overlay.attach(root)

        val devCfg = DeveloperConfig.load(this)
        if (devCfg.showPerfHud || devCfg.showTouchDebug) {
            developerDebugHud = DeveloperDebugHud(this, engineMode.displayName, devCfg).also { it.attach() }
        }

        GamepadBridge.onCursorUpdated = { cx, cy, cw, ch, vis ->
            cursorOverlay?.updateCanvasPosition(cx, cy, cw, ch, vis)
        }
        GamepadBridge.onEmulatorCommand = { cmd ->
            when (cmd) {
                GamepadBridge.EMU_OPEN_MENU -> floatingOverlay?.openMainMenu()
                GamepadBridge.EMU_TOGGLE_VPAD -> {
                    val toggled = currentGamepadProfile.copy(
                        virtual = currentGamepadProfile.virtual.copy(enabled = !currentGamepadProfile.virtual.enabled)
                    )
                    val saved = GamepadBridge.saveProfile(
                        this, toggled, gameId, GamepadBridge.hasPerGameOverride(this, gameId)
                    )
                    currentGamepadProfile = saved
                    GamepadBridge.syncProfileToNative(saved)
                    gamepadView?.setProfile(saved)
                    floatingOverlay?.setVirtualPadVisible(saved.virtual.enabled)
                }
                GamepadBridge.EMU_TOGGLE_CURSOR -> GamepadBridge.toggleGamepadCursor()
                GamepadBridge.EMU_SCREENSHOT -> captureCleanScreenshot()
                GamepadBridge.EMU_TOGGLE_ABXY_SWAP -> gamepadView?.toggleAbxySwap()
            }
        }
        GamepadBridge.onCtrlToggleChanged = { latched ->
            skipLatched = latched
            floatingOverlay?.setSkipLatched(latched)
            gamepadView?.setCtrlToggleLatched(latched)
            if (latched && autoLatched) {
                autoLatched = false
                floatingOverlay?.setAutoLatched(false)
            }
        }
        GamepadBridge.setCtrlSkipLatched(false, notifyNative = false)

        reloadGamepadProfile()
    }

    private fun reloadGamepadProfile() {
        val loaded = GamepadBridge.loadAndSyncToNative(this, gameId, forceReload = true)
        currentGamepadProfile = loaded
        gamepadView?.setProfile(loaded)
        floatingOverlay?.setVirtualPadVisible(loaded.virtual.enabled)
    }

    private fun ensureAiTranslatorAttached() {
        if (isDestroyed) return
        if (aiTranslatorOverlay == null) {
            aiTranslatorOverlay = FloatingTranslatorOverlay(this).also { it.attach(initiallyResumed = true) }
        }
    }

    fun currentAiTranslateGameKey(): String? =
        AiTranslateConfig.normalizeGameKey(gameId)

    fun currentAiTranslateEffectiveConfig(): AiTranslateConfig.EffectiveConfig =
        AiTranslateConfig.load(this).effectiveForGame(this, currentAiTranslateGameKey())

    fun isAiTranslateEnabled(): Boolean =
        currentAiTranslateEffectiveConfig().enabled

    fun toggleAiTranslateEnabled(): AiTranslateConfig.EffectiveConfig {
        val key = currentAiTranslateGameKey()
        val cur = AiTranslateConfig.load(this).effectiveForGame(this, key)
        val updated = AiTranslateConfig.updateEnabledForGame(this, key, !cur.enabled)
        ensureAiTranslatorAttached()
        aiTranslatorOverlay?.reloadConfigAndSync()
        return updated.effectiveForGame(this, key)
    }

    fun isAiOverlayActive(): Boolean =
        currentAiTranslateEffectiveConfig().let { it.enabled && !it.isInjectMode }

    fun isAiOverlayTransparent(): Boolean =
        currentAiTranslateEffectiveConfig().overlayTransparent

    fun toggleAiOverlayTransparent(): AiTranslateConfig.EffectiveConfig {
        val key = currentAiTranslateGameKey()
        val cur = AiTranslateConfig.load(this).effectiveForGame(this, key)
        val updated = AiTranslateConfig.updateOverlayTransparent(this, !cur.overlayTransparent)
        ensureAiTranslatorAttached()
        aiTranslatorOverlay?.reloadConfigAndSync()
        return updated.effectiveForGame(this, key)
    }

    fun isAiOverlayLocked(): Boolean =
        currentAiTranslateEffectiveConfig().overlayLocked

    fun toggleAiOverlayLocked(): AiTranslateConfig.EffectiveConfig {
        val key = currentAiTranslateGameKey()
        val cur = AiTranslateConfig.load(this).effectiveForGame(this, key)
        val updated = AiTranslateConfig.updateOverlayLocked(this, !cur.overlayLocked)
        ensureAiTranslatorAttached()
        aiTranslatorOverlay?.reloadConfigAndSync()
        return updated.effectiveForGame(this, key)
    }

    private fun openGamepadConfigDialog() {
        if (isFinishing || isDestroyed) return
        val accent = ElfRuntimeUtils.entryFor(this, gameId).accentColor
        val uiCtx = ContextThemeWrapper(
            AppSettings.wrapThemeContext(this),
            AppSettings.resolveThemeRes(this)
        )
        val vOn = currentGamepadProfile.virtual.enabled
        val pOn = currentGamepadProfile.physical.enabled
        val curPresetName = GamepadBridge.presetShortName(this, currentGamepadProfile.virtual.presetId)
        val items = arrayOf(
            "${GamepadBridge.tr(this, "虚拟手柄", "仮想パッド", "Virtual Gamepad")}: ${if (vOn) "ON" else "OFF"}",
            "${GamepadBridge.tr(this, "实体手柄", "物理コントローラー", "Physical Controller")}: ${if (pOn) "ON" else "OFF"}",
            "${GamepadBridge.tr(this, "切换预设", "プリセット切替", "Switch Preset")}: $curPresetName (ADV / 3D探索)",
            GamepadBridge.tr(this, "自定义按键与布局编辑器", "キー配置・レイアウト編集", "Customize Keys & Layout Editor")
        )
        try { if (gamepadConfigDialog?.isShowing == true) gamepadConfigDialog?.dismiss() } catch (_: Throwable) {}
        val dlg = AlertDialog.Builder(uiCtx)
            .setTitle("$gameTitle · ${getString(R.string.settings_gamepad)}")
            .setItems(items) { _, which ->
                if (which == 3) {
                    startActivity(
                        GamepadEditorActivity.createIntent(
                            this,
                            gameId,
                            gameTitle,
                            GamepadEditorActivity.TAB_VIRTUAL,
                            gameId
                        )
                    )
                    return@setItems
                }
                val next = when (which) {
                    0 -> currentGamepadProfile.copy(virtual = currentGamepadProfile.virtual.copy(enabled = !vOn))
                    1 -> currentGamepadProfile.copy(physical = currentGamepadProfile.physical.copy(enabled = !pOn))
                    else -> {
                        val nextPreset = if (currentGamepadProfile.virtual.presetId == GamepadBridge.PRESET_VN_MOUSE) {
                            GamepadBridge.PRESET_RPG_DUNGEON
                        } else {
                            GamepadBridge.PRESET_VN_MOUSE
                        }
                        currentGamepadProfile.copy(
                            virtual = currentGamepadProfile.virtual.copy(
                                enabled = true,
                                presetId = nextPreset,
                                controls = GamepadBridge.buildPresetControls(nextPreset)
                            )
                        )
                    }
                }
                val saved = GamepadBridge.saveProfile(
                    this, next, gameId, GamepadBridge.hasPerGameOverride(this, gameId)
                )
                currentGamepadProfile = saved
                GamepadBridge.syncProfileToNative(saved)
                gamepadView?.setProfile(saved)
                floatingOverlay?.setVirtualPadVisible(saved.virtual.enabled)
            }
            .setNegativeButton(R.string.cancel, null)
            .create()
        try {
            dlg.setOnDismissListener {
                if (gamepadConfigDialog === dlg) gamepadConfigDialog = null
                reapplyImmersiveFullscreen(scheduleFollowUps = true)
            }
            dlg.window?.addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE)
            dlg.show()
            dlg.window?.let { dlgWin ->
                SDLActivity.applyWindowFullscreenStyle(dlgWin, true)
                dlgWin.clearFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE)
            }
            UiKit.tintAlertDialog(dlg, accent)
            gamepadConfigDialog = dlg
        } catch (_: WindowManager.BadTokenException) {
        }
    }

    private fun openTouchGuideDialog() {
        if (isFinishing || isDestroyed) return
        val accent = ElfRuntimeUtils.entryFor(this, gameId).accentColor
        try { if (touchGuideDialog?.isShowing == true) touchGuideDialog?.dismiss() } catch (_: Throwable) {}
        val dlg = try {
            TouchControlsGuide.showDialog(
                activity = this,
                initialEngine = TouchControlsGuide.fromGameEngine(engineMode),
                accentColor = accent,
                immersiveFullscreen = true,
                onDialogCreated = { created ->
                    created.setOnDismissListener {
                        if (touchGuideDialog === created) touchGuideDialog = null
                        reapplyImmersiveFullscreen(scheduleFollowUps = true)
                    }
                }
            )
        } catch (_: WindowManager.BadTokenException) {
            null
        }
        touchGuideDialog = dlg
    }

    override fun dispatchTouchEvent(ev: MotionEvent): Boolean {
        developerDebugHud?.observeTouch(ev)
        return super.dispatchTouchEvent(ev)
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (currentGamepadProfile.physical.enabled && GamepadBridge.isGamepadKeyEvent(event)) {
            if (GamepadBridge.androidKeyCodeToPadSlot(event.keyCode) != null) {
                val pressed = event.action == KeyEvent.ACTION_DOWN
                if (event.action == KeyEvent.ACTION_DOWN || event.action == KeyEvent.ACTION_UP) {
                    if (event.repeatCount == 0 || !pressed) {
                        GamepadBridge.nativeSetAndroidControllerKey(event.deviceId, event.keyCode, pressed)
                    }
                    return true
                }
            }
        }
        if (event.keyCode == KeyEvent.KEYCODE_BACK) {
            if (event.action == KeyEvent.ACTION_DOWN) {
                if (event.repeatCount == 0) {
                    backHandledInCurrentGesture = true
                    handleGameBackPressed()
                }
                return true
            }
            if (event.action == KeyEvent.ACTION_UP) {
                val handled = backHandledInCurrentGesture
                backHandledInCurrentGesture = false
                if (!handled && !event.isCanceled) {
                    handleGameBackPressed()
                }
                return true
            }
        }
        return super.dispatchKeyEvent(event)
    }

    override fun dispatchGenericMotionEvent(ev: MotionEvent): Boolean {
        if (currentGamepadProfile.physical.enabled &&
            (ev.source and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK &&
            ev.action == MotionEvent.ACTION_MOVE
        ) {
            val axes = GamepadBridge.extractMotionAxes(ev)
            if (axes != null) {
                GamepadBridge.nativeSetAndroidControllerMotion(
                    ev.deviceId,
                    axes[0], axes[1], axes[2], axes[3],
                    axes[4], axes[5], axes[6], axes[7]
                )
                return true
            }
        }
        return super.dispatchGenericMotionEvent(ev)
    }
}
