package io.github.elfhub

import android.os.Handler
import android.os.Looper
import android.view.MotionEvent
import org.libsdl.app.SDLActivity

/**
 * Dual-engine JNI contract for ElfHub:
 *  - AI6WIN (`libai6_engine.so`)
 *  - AI5WIN (`libai5_engine.so`)
 */
object ElfEngineBridge {
    @Volatile
    private var activeEngine: ElfEngine = ElfEngine.AI6WIN

    @Volatile
    private var activeGameId: String = ""

    @Volatile
    private var activeGameDir: String = ""

    @Volatile
    private var engineReady: Boolean = false

    private val mouseButtonLock = Any()
    private var heldMouseButtonsMask: Int = 0
    private var lastMouseX: Float = 0f
    private var lastMouseY: Float = 0f

    fun setActiveEngine(engine: ElfEngine) {
        activeEngine = engine
    }

    fun getActiveEngine(): ElfEngine = activeEngine

    fun setActiveGameId(gameId: String?) {
        activeGameId = gameId?.trim().orEmpty()
    }

    fun getActiveGameId(): String = activeGameId

    fun setActiveGameDir(gameDir: String?) {
        activeGameDir = gameDir?.trim().orEmpty()
    }

    fun getActiveGameDir(): String = activeGameDir

    fun markEngineReady(ready: Boolean) {
        engineReady = ready
        if (!ready) {
            resetMouseButtons()
        }
    }

    fun isEngineReady(): Boolean = engineReady

    fun resetMouseButtons(notifyNative: Boolean = false) {
        val prevMask: Int
        val releaseX: Float
        val releaseY: Float
        synchronized(mouseButtonLock) {
            prevMask = heldMouseButtonsMask
            heldMouseButtonsMask = 0
            releaseX = lastMouseX
            releaseY = lastMouseY
        }
        if (notifyNative && prevMask != 0 && engineReady) {
            var remainingMask = prevMask
            while (remainingMask != 0) {
                val lowestBit = remainingMask and -remainingMask
                remainingMask = remainingMask and lowestBit.inv()
                runCatching {
                    SDLActivity.onNativeMouse(remainingMask, MotionEvent.ACTION_UP, releaseX, releaseY, false)
                }
            }
        }
    }

    // ---- AI6WIN JNI (libai6_engine.so) ----
    @JvmStatic external fun nativeAi6ToggleSkip()
    @JvmStatic external fun nativeAi6ToggleAuto()
    @JvmStatic external fun nativeAi6SetSkip(enable: Boolean)
    @JvmStatic external fun nativeAi6SetAuto(enable: Boolean)
    @JvmStatic external fun nativeAi6GetSkipAutoState(): Int
    @JvmStatic external fun nativeAi6OpenBacklog()
    @JvmStatic external fun nativeAi6OpenSave(isSave: Boolean)
    @JvmStatic external fun nativeAi6OpenConfig()
    @JvmStatic external fun nativeAi6QuickSave()
    @JvmStatic external fun nativeAi6QuickLoad()
    @JvmStatic external fun nativeAi6SetSpeed(mult: Int)
    @JvmStatic external fun nativeAi6ReturnTitle()
    @JvmStatic external fun nativeAi6SaveScreenshot(path: String): Int
    @JvmStatic external fun nativeAi6SendKey(sdlKey: Int, down: Boolean)
    @JvmStatic external fun nativeAi6Quit()
    @JvmStatic external fun nativeAi6SetUserAudioBus(bus: Int, gain: Float, muted: Boolean)

    // ---- AI5WIN JNI (libai5_engine.so) ----
    @JvmStatic external fun nativeAi5SendKey(sdlKey: Int, down: Boolean)
    @JvmStatic external fun nativeAi5ToggleSkip()
    @JvmStatic external fun nativeAi5Quit()
    @JvmStatic external fun nativeAi5SetEncoding(enc: Int)
    @JvmStatic external fun nativeAi5SetUserAudioBus(bus: Int, gain: Float, muted: Boolean)

    // ---- Safe unified dispatchers ----

    private val mainHandler = Handler(Looper.getMainLooper())

    fun sendSdlKeySafe(sdlKey: Int, down: Boolean) {
        if (!engineReady || sdlKey == 0) return
        runCatching {
            when (activeEngine) {
                ElfEngine.AI6WIN -> nativeAi6SendKey(sdlKey, down)
                ElfEngine.AI5WIN -> nativeAi5SendKey(sdlKey, down)
            }
        }
    }

    fun pulseSdlKeySafe(sdlKey: Int, holdMs: Long = 80L) {
        if (!engineReady || sdlKey == 0) return
        sendSdlKeySafe(sdlKey, true)
        mainHandler.postDelayed({ sendSdlKeySafe(sdlKey, false) }, holdMs.coerceAtLeast(32L))
    }

    fun sendVkSafe(win32Vk: Int, down: Boolean) {
        val sdlKey = win32VkToSdlKey(win32Vk)
        if (sdlKey != 0) {
            sendSdlKeySafe(sdlKey, down)
        }
    }

    const val AI6_STATE_SKIP_BIT = 1
    const val AI6_STATE_AUTO_BIT = 2

    fun setAi6SkipSafe(enable: Boolean) {
        if (!engineReady || activeEngine != ElfEngine.AI6WIN) return
        runCatching { nativeAi6SetSkip(enable) }
    }

    fun setAi6AutoSafe(enable: Boolean) {
        if (!engineReady || activeEngine != ElfEngine.AI6WIN) return
        runCatching { nativeAi6SetAuto(enable) }
    }

    /**
     * Queries live AI6WIN skip/auto state bitmask (bit 0 = skip, bit 1 = auto).
     * Returns -1 when AI6WIN is not active/ready or native symbol is unavailable.
     */
    fun getAi6SkipAutoStateSafe(): Int {
        if (!engineReady || activeEngine != ElfEngine.AI6WIN) return -1
        return runCatching { nativeAi6GetSkipAutoState() }.getOrDefault(-1)
    }

    fun toggleSkipSafe() {
        if (!engineReady) return
        runCatching {
            when (activeEngine) {
                ElfEngine.AI6WIN -> nativeAi6ToggleSkip()
                ElfEngine.AI5WIN -> nativeAi5ToggleSkip()
            }
        }
    }

    fun toggleAutoSafe() {
        if (!engineReady) return
        runCatching {
            if (activeEngine == ElfEngine.AI6WIN) {
                nativeAi6ToggleAuto()
            } else {
                // Fallback 'a' key for AI5WIN if auto toggle is requested
                nativeAi5SendKey('a'.code, true)
                nativeAi5SendKey('a'.code, false)
            }
        }
    }

    fun openBacklogSafe() {
        if (!engineReady) return
        runCatching {
            if (activeEngine == ElfEngine.AI6WIN) {
                nativeAi6OpenBacklog()
            } else {
                nativeAi5SendKey(SDLK_PAGEUP, true)
                nativeAi5SendKey(SDLK_PAGEUP, false)
            }
        }
    }

    fun openSaveSafe(isSave: Boolean) {
        if (!engineReady) return
        runCatching {
            if (activeEngine == ElfEngine.AI6WIN) {
                nativeAi6OpenSave(isSave)
            } else {
                val key = if (isSave) SDLK_F1 else SDLK_F2
                nativeAi5SendKey(key, true)
                nativeAi5SendKey(key, false)
            }
        }
    }

    fun openConfigSafe() {
        if (!engineReady) return
        runCatching {
            if (activeEngine == ElfEngine.AI6WIN) {
                nativeAi6OpenConfig()
            } else {
                nativeAi5SendKey(SDLK_ESCAPE, true)
                nativeAi5SendKey(SDLK_ESCAPE, false)
            }
        }
    }

    fun quickSaveSafe() {
        if (!engineReady) return
        runCatching {
            if (activeEngine == ElfEngine.AI6WIN) {
                nativeAi6QuickSave()
            } else {
                nativeAi5SendKey(SDLK_F5, true)
                nativeAi5SendKey(SDLK_F5, false)
            }
        }
    }

    fun quickLoadSafe() {
        if (!engineReady) return
        runCatching {
            if (activeEngine == ElfEngine.AI6WIN) {
                nativeAi6QuickLoad()
            } else {
                nativeAi5SendKey(SDLK_F7, true)
                nativeAi5SendKey(SDLK_F7, false)
            }
        }
    }

    fun setSpeedSafe(mult: Int) {
        if (!engineReady) return
        val clamped = AppSettings.clampSpeedMult(mult)
        runCatching {
            if (activeEngine == ElfEngine.AI6WIN) {
                nativeAi6SetSpeed(clamped)
            }
        }
    }

    fun returnTitleSafe() {
        if (!engineReady) return
        runCatching {
            if (activeEngine == ElfEngine.AI6WIN) {
                nativeAi6ReturnTitle()
            } else {
                nativeAi5SendKey(SDLK_ESCAPE, true)
                nativeAi5SendKey(SDLK_ESCAPE, false)
            }
        }
    }

    fun saveScreenshotSafe(path: String): Int {
        if (!engineReady || activeEngine != ElfEngine.AI6WIN) return -1
        return runCatching { nativeAi6SaveScreenshot(path) }.getOrDefault(-1)
    }

    fun setAi5EncodingSafe(enc: Int) {
        if (!engineReady || activeEngine != ElfEngine.AI5WIN) return
        runCatching { nativeAi5SetEncoding(enc) }
    }

    fun setUserAudioBusSafe(bus: Int, linearGain: Float, muted: Boolean) {
        if (!engineReady) return
        if (bus !in 0..3) return
        val clampedGain = if (linearGain.isFinite()) linearGain.coerceIn(0f, 1f) else 1f
        runCatching {
            when (activeEngine) {
                ElfEngine.AI6WIN -> nativeAi6SetUserAudioBus(bus, clampedGain, muted)
                ElfEngine.AI5WIN -> nativeAi5SetUserAudioBus(bus, clampedGain, muted)
            }
        }
    }

    fun applyAudioMixerSafe(config: AudioMixerConfig) {
        if (!engineReady) return
        val c = config.clamped()
        for (bus in AudioMixerDialog.BUS_MASTER..AudioMixerDialog.BUS_VOICE) {
            setUserAudioBusSafe(bus, c.linearGainForBus(bus), c.isBusMuted(bus))
        }
    }

    fun requestQuitSafe() {
        if (!engineReady) return
        runCatching {
            when (activeEngine) {
                ElfEngine.AI6WIN -> nativeAi6Quit()
                ElfEngine.AI5WIN -> nativeAi5Quit()
            }
        }
    }

    fun injectMouseMoveSafe(surfaceX: Float, surfaceY: Float) {
        if (!engineReady) return
        val stateMask = synchronized(mouseButtonLock) {
            lastMouseX = surfaceX
            lastMouseY = surfaceY
            heldMouseButtonsMask
        }
        runCatching {
            SDLActivity.onNativeMouse(stateMask, MotionEvent.ACTION_MOVE, surfaceX, surfaceY, false)
        }
    }

    fun injectMouseButtonSafe(buttonIndex: Int, down: Boolean, surfaceX: Float, surfaceY: Float) {
        if (!engineReady) return
        val androidButton = when (buttonIndex) {
            1 -> MotionEvent.BUTTON_SECONDARY
            2 -> MotionEvent.BUTTON_TERTIARY
            else -> MotionEvent.BUTTON_PRIMARY
        }
        val stateMask = synchronized(mouseButtonLock) {
            lastMouseX = surfaceX
            lastMouseY = surfaceY
            heldMouseButtonsMask = if (down) {
                heldMouseButtonsMask or androidButton
            } else {
                heldMouseButtonsMask and androidButton.inv()
            }
            heldMouseButtonsMask
        }
        val action = if (down) MotionEvent.ACTION_DOWN else MotionEvent.ACTION_UP
        runCatching {
            SDLActivity.onNativeMouse(stateMask, action, surfaceX, surfaceY, false)
        }
    }

    fun injectMouseWheelSafe(deltaY: Float) {
        if (!engineReady) return
        runCatching {
            SDLActivity.onNativeMouse(0, MotionEvent.ACTION_SCROLL, 0f, deltaY, false)
        }
    }

    // ---- SDL2 SDLK_* constants & Win32 VK translation ----

    const val SDLK_BACKSPACE = 8
    const val SDLK_TAB = 9
    const val SDLK_RETURN = 13
    const val SDLK_ESCAPE = 27
    const val SDLK_SPACE = 32
    const val SDLK_l = 'l'.code
    const val SDLK_s = 's'.code
    const val SDLK_DELETE = 127
    const val SDLK_F1 = 0x4000003A
    const val SDLK_F2 = 0x4000003B
    const val SDLK_F5 = 0x4000003E
    const val SDLK_F7 = 0x40000040
    const val SDLK_F10 = 0x40000043
    const val SDLK_INSERT = 0x40000049
    const val SDLK_HOME = 0x4000004A
    const val SDLK_PAGEUP = 0x4000004B
    const val SDLK_END = 0x4000004D
    const val SDLK_PAGEDOWN = 0x4000004E
    const val SDLK_RIGHT = 0x4000004F
    const val SDLK_LEFT = 0x40000050
    const val SDLK_DOWN = 0x40000051
    const val SDLK_UP = 0x40000052
    const val SDLK_LCTRL = 0x400000E0
    const val SDLK_LSHIFT = 0x400000E1
    const val SDLK_LALT = 0x400000E2

    fun win32VkToSdlKey(vk: Int): Int = when (vk) {
        GamepadBridge.VK_BACK -> SDLK_BACKSPACE
        GamepadBridge.VK_TAB -> SDLK_TAB
        GamepadBridge.VK_RETURN -> SDLK_RETURN
        GamepadBridge.VK_ESCAPE -> SDLK_ESCAPE
        GamepadBridge.VK_SPACE -> SDLK_SPACE
        GamepadBridge.VK_CONTROL -> SDLK_LCTRL
        GamepadBridge.VK_SHIFT -> SDLK_LSHIFT
        GamepadBridge.VK_MENU -> SDLK_LALT
        GamepadBridge.VK_LEFT -> SDLK_LEFT
        GamepadBridge.VK_UP -> SDLK_UP
        GamepadBridge.VK_RIGHT -> SDLK_RIGHT
        GamepadBridge.VK_DOWN -> SDLK_DOWN
        GamepadBridge.VK_PRIOR -> SDLK_PAGEUP
        GamepadBridge.VK_NEXT -> SDLK_PAGEDOWN
        GamepadBridge.VK_HOME -> SDLK_HOME
        GamepadBridge.VK_END -> SDLK_END
        GamepadBridge.VK_INSERT -> SDLK_INSERT
        GamepadBridge.VK_DELETE -> SDLK_DELETE
        in '0'.code..'9'.code -> vk
        in 'A'.code..'Z'.code -> vk + 32 // lowercase ASCII = SDLK_a..SDLK_z
        in 0x70..0x7B -> SDLK_F1 + (vk - 0x70)
        else -> 0
    }
}
