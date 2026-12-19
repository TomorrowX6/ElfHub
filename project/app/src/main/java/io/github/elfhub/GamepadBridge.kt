package io.github.elfhub

import android.app.Activity
import android.content.Context
import android.content.ContextWrapper
import android.hardware.input.InputManager
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.widget.Toast
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import kotlin.math.abs
import kotlin.math.hypot

enum class VirtualControlKind(val id: Int) {
    BUTTON(0),
    DPAD(1),
    STICK(2);

    companion object {
        fun fromId(id: Int): VirtualControlKind =
            values().firstOrNull { it.id == id } ?: BUTTON
    }
}

enum class VirtualButtonShape(val id: Int) {
    CIRCLE(0),
    PILL(1),
    SQUARE(2);

    companion object {
        fun fromId(id: Int): VirtualButtonShape =
            values().firstOrNull { it.id == id } ?: CIRCLE
    }
}

data class GamepadActionSpec(
    val type: Int = GamepadBridge.ACTION_NONE,
    val code: Int = 0,
    val code2: Int = 0,
    val toggleMode: Boolean = false
) {
    fun toJson(): JSONObject = JSONObject()
        .put("type", type)
        .put("code", code)
        .put("code2", code2)
        .put("toggle", toggleMode)

    companion object {
        fun fromJson(obj: JSONObject?): GamepadActionSpec {
            if (obj == null) return GamepadActionSpec()
            return GamepadActionSpec(
                type = obj.optInt("type", GamepadBridge.ACTION_NONE),
                code = obj.optInt("code", 0),
                code2 = obj.optInt("code2", 0),
                toggleMode = obj.optBoolean("toggle", false)
            )
        }
    }
}

data class VirtualControlSpec(
    val id: String,
    val slotId: Int,
    val kind: VirtualControlKind,
    val label: String,
    val xNorm: Float,
    val yNorm: Float,
    val scale: Float = 1.0f,
    val opacity: Float = 1.0f,
    val visible: Boolean = true,
    val shape: VirtualButtonShape = VirtualButtonShape.CIRCLE,
    val stickMode: Int = GamepadBridge.STICK_NONE,
    val action: GamepadActionSpec = GamepadActionSpec(),
    val isCustom: Boolean = false
) {
    fun toJson(): JSONObject = JSONObject()
        .put("id", id)
        .put("slotId", slotId)
        .put("kind", kind.id)
        .put("label", label)
        .put("xNorm", xNorm.toDouble())
        .put("yNorm", yNorm.toDouble())
        .put("scale", scale.toDouble())
        .put("opacity", opacity.toDouble())
        .put("visible", visible)
        .put("shape", shape.id)
        .put("stickMode", stickMode)
        .put("action", action.toJson())
        .put("isCustom", isCustom)

    companion object {
        fun fromJson(obj: JSONObject): VirtualControlSpec = VirtualControlSpec(
            id = obj.optString("id", "btn"),
            slotId = obj.optInt("slotId", 0),
            kind = VirtualControlKind.fromId(obj.optInt("kind", 0)),
            label = obj.optString("label", ""),
            xNorm = obj.optDouble("xNorm", 0.5).toFloat().coerceIn(GamepadBridge.POS_X_MIN, GamepadBridge.POS_X_MAX),
            yNorm = obj.optDouble("yNorm", 0.5).toFloat().coerceIn(GamepadBridge.POS_Y_MIN, GamepadBridge.POS_Y_MAX),
            scale = obj.optDouble("scale", 1.0).toFloat().coerceIn(GamepadBridge.CONTROL_SCALE_MIN, GamepadBridge.CONTROL_SCALE_MAX),
            opacity = obj.optDouble("opacity", 1.0).toFloat().coerceIn(GamepadBridge.CONTROL_OPACITY_MIN, 1.0f),
            visible = obj.optBoolean("visible", true),
            shape = VirtualButtonShape.fromId(obj.optInt("shape", 0)),
            stickMode = obj.optInt("stickMode", GamepadBridge.STICK_NONE),
            action = GamepadActionSpec.fromJson(obj.optJSONObject("action")),
            isCustom = obj.optBoolean("isCustom", false)
        )
    }
}

data class PhysicalPadConfig(
    val enabled: Boolean = false,
    val swapAbXy: Boolean = false,
    val leftStickMode: Int = GamepadBridge.STICK_MOUSE,
    val rightStickMode: Int = GamepadBridge.STICK_WHEEL,
    val dpadMode: Int = GamepadBridge.STICK_ARROWS,
    val deadzonePct: Int = 18,
    val cursorSpeedPct: Int = 100,
    val rumbleEnabled: Boolean = false,
    val bindings: Map<Int, GamepadActionSpec> = GamepadBridge.defaultPhysicalBindings()
) {
    fun toJson(): JSONObject {
        val bindObj = JSONObject()
        for ((slot, spec) in bindings) bindObj.put(slot.toString(), spec.toJson())
        return JSONObject()
            .put("enabled", enabled)
            .put("swapAbXy", swapAbXy)
            .put("leftStickMode", leftStickMode)
            .put("rightStickMode", rightStickMode)
            .put("dpadMode", dpadMode)
            .put("deadzonePct", deadzonePct.coerceIn(GamepadBridge.DEADZONE_PCT_MIN, GamepadBridge.DEADZONE_PCT_MAX))
            .put("cursorSpeedPct", cursorSpeedPct.coerceIn(GamepadBridge.CURSOR_SPEED_PCT_MIN, GamepadBridge.CURSOR_SPEED_PCT_MAX))
            .put("rumbleEnabled", rumbleEnabled)
            .put("bindings", bindObj)
    }

    companion object {
        fun fromJson(obj: JSONObject?): PhysicalPadConfig {
            if (obj == null) return PhysicalPadConfig()
            val defaults = GamepadBridge.defaultPhysicalBindings().toMutableMap()
            val bindObj = obj.optJSONObject("bindings")
            if (bindObj != null) {
                for (slot in 0 until GamepadBridge.NR_PAD_SLOTS) {
                    bindObj.optJSONObject(slot.toString())?.let { defaults[slot] = GamepadActionSpec.fromJson(it) }
                }
            }
            return PhysicalPadConfig(
                enabled = obj.optBoolean("enabled", false),
                swapAbXy = obj.optBoolean("swapAbXy", false),
                leftStickMode = obj.optInt("leftStickMode", GamepadBridge.STICK_MOUSE),
                rightStickMode = obj.optInt("rightStickMode", GamepadBridge.STICK_WHEEL),
                dpadMode = obj.optInt("dpadMode", GamepadBridge.STICK_ARROWS),
                deadzonePct = obj.optInt("deadzonePct", 18).coerceIn(GamepadBridge.DEADZONE_PCT_MIN, GamepadBridge.DEADZONE_PCT_MAX),
                cursorSpeedPct = obj.optInt("cursorSpeedPct", 100).coerceIn(GamepadBridge.CURSOR_SPEED_PCT_MIN, GamepadBridge.CURSOR_SPEED_PCT_MAX),
                rumbleEnabled = obj.optBoolean("rumbleEnabled", false),
                bindings = defaults
            )
        }
    }
}

data class VirtualPadConfig(
    val enabled: Boolean = false,
    val presetId: String = GamepadBridge.PRESET_VN_MOUSE,
    val globalScalePct: Int = 100,
    val globalOpacityPct: Int = 58,
    val hapticFeedback: Boolean = false,
    val gridSnap: Boolean = false,
    val controls: List<VirtualControlSpec> = GamepadBridge.buildPresetControls(GamepadBridge.PRESET_VN_MOUSE),
    val abxySwapMigrated: Boolean = true
) {
    val leftStickMode: Int
        get() = controls.firstOrNull { it.id == "stick_l" && it.visible }?.stickMode ?: GamepadBridge.STICK_MOUSE

    val rightStickMode: Int
        get() = controls.firstOrNull { it.id == "stick_r" && it.visible }?.stickMode ?: GamepadBridge.STICK_NONE

    fun toJson(): JSONObject {
        val arr = JSONArray()
        for (c in controls) arr.put(c.toJson())
        return JSONObject()
            .put("enabled", enabled)
            .put("presetId", presetId)
            .put("globalScalePct", globalScalePct.coerceIn(GamepadBridge.GLOBAL_SCALE_PCT_MIN, GamepadBridge.GLOBAL_SCALE_PCT_MAX))
            .put("globalOpacityPct", globalOpacityPct.coerceIn(GamepadBridge.GLOBAL_OPACITY_PCT_MIN, GamepadBridge.GLOBAL_OPACITY_PCT_MAX))
            .put("hapticFeedback", hapticFeedback)
            .put("gridSnap", gridSnap)
            .put("leftStickMode", leftStickMode)
            .put("rightStickMode", rightStickMode)
            .put("abxySwapMigrated", abxySwapMigrated)
            .put("controls", arr)
    }

    companion object {
        fun fromJson(obj: JSONObject?): VirtualPadConfig {
            if (obj == null) return VirtualPadConfig()
            val rawPreset = obj.optString("presetId", GamepadBridge.PRESET_VN_MOUSE)
            val preset = when (rawPreset) {
                GamepadBridge.PRESET_RPG_DUNGEON -> GamepadBridge.PRESET_RPG_DUNGEON
                GamepadBridge.PRESET_EMPTY -> GamepadBridge.PRESET_EMPTY
                else -> GamepadBridge.PRESET_VN_MOUSE
            }
            val arr = obj.optJSONArray("controls")
            val parsedControls = if (arr != null) {
                val list = ArrayList<VirtualControlSpec>(arr.length())
                for (i in 0 until arr.length()) {
                    arr.optJSONObject(i)?.let { list.add(VirtualControlSpec.fromJson(it)) }
                }
                list
            } else {
                GamepadBridge.buildPresetControls(preset)
            }
            val migrated = if (arr != null) obj.optBoolean("abxySwapMigrated", false) else true
            return VirtualPadConfig(
                enabled = obj.optBoolean("enabled", false),
                presetId = preset,
                globalScalePct = obj.optInt("globalScalePct", 100).coerceIn(GamepadBridge.GLOBAL_SCALE_PCT_MIN, GamepadBridge.GLOBAL_SCALE_PCT_MAX),
                globalOpacityPct = obj.optInt("globalOpacityPct", 58).coerceIn(GamepadBridge.GLOBAL_OPACITY_PCT_MIN, GamepadBridge.GLOBAL_OPACITY_PCT_MAX),
                hapticFeedback = obj.optBoolean("hapticFeedback", false),
                gridSnap = obj.optBoolean("gridSnap", false),
                controls = parsedControls,
                abxySwapMigrated = migrated
            )
        }
    }
}

data class GamepadProfile(
    val version: Int = 2,
    val seq: Long = 0L,
    val perGameOverride: Boolean = false,
    val virtual: VirtualPadConfig = VirtualPadConfig(),
    val physical: PhysicalPadConfig = PhysicalPadConfig()
) {
    fun toJson(): JSONObject = JSONObject()
        .put("version", version)
        .put("seq", seq)
        .put("perGameOverride", perGameOverride)
        .put("virtual", virtual.toJson())
        .put("physical", physical.toJson())

    companion object {
        private fun migrateLegacyToolbarOverlap(version: Int, virtual: VirtualPadConfig): VirtualPadConfig {
            if (version >= 2 || virtual.controls.isEmpty()) return virtual
            var changed = false
            val migrated = virtual.controls.map { c ->
                when {
                    c.id == "btn_select" && abs(c.xNorm - 0.31f) < 0.005f && abs(c.yNorm - 0.92f) < 0.005f -> {
                        changed = true
                        c.copy(xNorm = 0.85f, yNorm = 0.10f)
                    }
                    c.id == "btn_start" && abs(c.xNorm - 0.69f) < 0.005f && abs(c.yNorm - 0.92f) < 0.005f -> {
                        changed = true
                        c.copy(xNorm = 0.94f, yNorm = 0.10f)
                    }
                    c.id == "btn_select" && abs(c.xNorm - 0.34f) < 0.005f && abs(c.yNorm - 0.92f) < 0.005f -> {
                        changed = true
                        c.copy(xNorm = 0.84f, yNorm = 0.10f)
                    }
                    c.id == "btn_start" && abs(c.xNorm - 0.66f) < 0.005f && abs(c.yNorm - 0.92f) < 0.005f -> {
                        changed = true
                        c.copy(xNorm = 0.93f, yNorm = 0.10f)
                    }
                    else -> c
                }
            }
            return if (changed) virtual.copy(controls = migrated) else virtual
        }

        fun fromJson(obj: JSONObject?): GamepadProfile {
            if (obj == null) return GamepadProfile()
            val ver = obj.optInt("version", 1)
            val virt = migrateLegacyToolbarOverlap(ver, VirtualPadConfig.fromJson(obj.optJSONObject("virtual")))
            return GamepadProfile(
                version = maxOf(ver, 2),
                seq = obj.optLong("seq", 0L),
                perGameOverride = obj.optBoolean("perGameOverride", false),
                virtual = virt,
                physical = PhysicalPadConfig.fromJson(obj.optJSONObject("physical"))
            )
        }
    }
}

data class ConnectedControllerInfo(
    val deviceId: Int,
    val name: String,
    val vendorId: Int,
    val productId: Int,
    val descriptor: String
)

data class KeyActionEntry(
    val labelZh: String,
    val labelJa: String,
    val labelEn: String,
    val shortBadge: String,
    val action: GamepadActionSpec
)

object GamepadBridge {
    private const val PROFILE_DIR = "gamepad_profiles"
    private const val DEFAULT_PROFILE_FILE = "default.json"
    private const val VIRTUAL_ABXY_LAYOUT_FILE = "virtual_abxy_layout.txt"
    private const val VIRTUAL_SWAP_ABXY_DEFAULT_SLOT = 12

    const val ACTION_NONE = 0
    const val ACTION_VK = 1
    const val ACTION_MOUSE_BTN = 2
    const val ACTION_MOUSE_WHEEL = 3
    const val ACTION_CTRL_TOGGLE = 4
    const val ACTION_JOYPAD_BTN = 5
    const val ACTION_COMBO = 6
    const val ACTION_EMU_CMD = 7

    fun isHoldableActionType(type: Int): Boolean =
        type == ACTION_VK || type == ACTION_MOUSE_BTN || type == ACTION_COMBO

    const val STICK_NONE = 0
    const val STICK_MOUSE = 1
    const val STICK_ARROWS = 2
    const val STICK_WASD = 3
    const val STICK_WHEEL = 4
    const val STICK_JOYPAD = 5

    const val EMU_TOGGLE_VPAD = 1
    const val EMU_OPEN_MENU = 2
    const val EMU_TOGGLE_CURSOR = 3
    const val EMU_SCREENSHOT = 4
    const val EMU_OPEN_EDITOR = 5
    const val EMU_TOGGLE_ABXY_SWAP = 8

    const val VIRTUAL_SWAP_ABXY_ID = "btn_abxy_swap"

    const val PAD_A = 0
    const val PAD_B = 1
    const val PAD_X = 2
    const val PAD_Y = 3
    const val PAD_BACK = 4
    const val PAD_GUIDE = 5
    const val PAD_START = 6
    const val PAD_L3 = 7
    const val PAD_R3 = 8
    const val PAD_LB = 9
    const val PAD_RB = 10
    const val PAD_DPAD_UP = 11
    const val PAD_DPAD_DOWN = 12
    const val PAD_DPAD_LEFT = 13
    const val PAD_DPAD_RIGHT = 14
    const val PAD_LT = 15
    const val PAD_RT = 16
    const val NR_PAD_SLOTS = 17

    const val VK_LBUTTON = 0x01
    const val VK_RBUTTON = 0x02
    const val VK_MBUTTON = 0x04
    const val VK_BACK = 0x08
    const val VK_TAB = 0x09
    const val VK_RETURN = 0x0D
    const val VK_SHIFT = 0x10
    const val VK_CONTROL = 0x11
    const val VK_MENU = 0x12
    const val VK_ESCAPE = 0x1B
    const val VK_SPACE = 0x20
    const val VK_PRIOR = 0x21
    const val VK_NEXT = 0x22
    const val VK_END = 0x23
    const val VK_HOME = 0x24
    const val VK_LEFT = 0x25
    const val VK_UP = 0x26
    const val VK_RIGHT = 0x27
    const val VK_DOWN = 0x28
    const val VK_INSERT = 0x2D
    const val VK_DELETE = 0x2E

    const val PRESET_VN_MOUSE = "vn_mouse"
    const val PRESET_RPG_DUNGEON = "rpg_dungeon"
    const val PRESET_EMPTY = "empty"

    const val MAX_VPAD_SLOTS = 32
    const val NO_SLOT = -1

    const val POS_X_MIN = 0.04f
    const val POS_X_MAX = 0.96f
    const val POS_Y_MIN = 0.06f
    const val POS_Y_MAX = 0.94f
    const val CONTROL_SCALE_MIN = 0.6f
    const val CONTROL_SCALE_MAX = 1.6f
    const val CONTROL_OPACITY_MIN = 0.3f
    const val GLOBAL_SCALE_PCT_MIN = 60
    const val GLOBAL_SCALE_PCT_MAX = 150
    const val GLOBAL_OPACITY_PCT_MIN = 20
    const val GLOBAL_OPACITY_PCT_MAX = 100
    const val DEADZONE_PCT_MIN = 5
    const val DEADZONE_PCT_MAX = 45
    const val CURSOR_SPEED_PCT_MIN = 20
    const val CURSOR_SPEED_PCT_MAX = 300
    const val GRID_STEP = 0.025f

    // --- Runtime input dispatch state (pure Kotlin -> ElfEngineBridge + SDLActivity) ---

    private const val MIN_TAP_HOLD_MS = 60L
    private const val STICK_TICK_INTERVAL_MS = 16L
    private const val TRIGGER_PRESS_THRESHOLD = 0.55f
    private const val TRIGGER_RELEASE_THRESHOLD = 0.35f

    @Volatile var activeProfile: GamepadProfile = GamepadProfile()
    @Volatile var onEmulatorCommand: ((Int) -> Unit)? = null
    @Volatile var onCtrlToggleChanged: ((Boolean) -> Unit)? = null
    @Volatile var onCursorUpdated: ((x: Float, y: Float, canvasW: Int, canvasH: Int, visible: Boolean) -> Unit)? = null
    @Volatile var surfaceProvider: (() -> android.view.View?)? = null

    private val mainHandler = Handler(Looper.getMainLooper())
    private val heldVks = HashSet<Int>()
    private val heldMouseButtons = HashSet<Int>()
    private val heldJoyButtons = HashSet<Int>()
    private val lbuttonAsEnterSources = HashSet<String>()
    private val rbuttonAsEscapeSources = HashSet<String>()
    private val vkHoldSources = HashMap<Int, MutableSet<String>>()
    private val mouseBtnHoldSources = HashMap<Int, MutableSet<String>>()
    private val joyBtnHoldSources = HashMap<Int, MutableSet<String>>()
    private val keyPressTimeMs = HashMap<Int, Long>()
    private val pendingKeyRelease = HashMap<Int, Runnable>()
    private val mousePressTimeMs = HashMap<Int, Long>()
    private val pendingMouseRelease = HashMap<Int, Runnable>()
    private val joyPressTimeMs = HashMap<Int, Long>()
    private val pendingJoyRelease = HashMap<Int, Runnable>()
    private val slotToggleStates = HashMap<Int, Boolean>()
    private val slotActiveSpec = HashMap<Int, GamepadActionSpec>()
    private var virtualDpadState = BooleanArray(4)
    private var virtualDpadMode = STICK_ARROWS
    private var physDpadState = BooleanArray(4)
    private var physDpadMode = STICK_ARROWS
    private var physDpadDigital = BooleanArray(4)
    private var physDpadHat = BooleanArray(4)
    private val physDpadCustomHeld = BooleanArray(4)
    private val physDpadSlots = intArrayOf(PAD_DPAD_LEFT, PAD_DPAD_RIGHT, PAD_DPAD_UP, PAD_DPAD_DOWN)
    private val KEYS_ARROWS = intArrayOf(VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN)
    private val KEYS_WASD = intArrayOf('A'.code, 'D'.code, 'W'.code, 'S'.code)
    private val aggDpadDigScratch = BooleanArray(4)
    private val aggDpadHatScratch = BooleanArray(4)
    private val syncDpadRawScratch = BooleanArray(4)
    private val syncDpadModeScratch = BooleanArray(4)
    private val dpadNextScratch = BooleanArray(4)
    private val stickNextScratch = BooleanArray(4)
    private val motionAxesScratch = FloatArray(8)
    private val virtualDpadPovDirs = BooleanArray(4)
    private val physDpadPovDirs = BooleanArray(4)
    private var lastEmittedJoyPov = -1
    // Stick sources: 0=virtual L, 1=virtual R, 2=physical L, 3=physical R, 4=virtual D-pad, 5=physical D-pad
    private const val NUM_STICK_SOURCES = 6
    private val stickDirStates = Array(NUM_STICK_SOURCES) { BooleanArray(4) }
    private val stickDirModes = IntArray(NUM_STICK_SOURCES) { STICK_NONE }
    private val stickVecX = FloatArray(NUM_STICK_SOURCES)
    private val stickVecY = FloatArray(NUM_STICK_SOURCES)
    private val stickJoyX = FloatArray(4)
    private val stickJoyY = FloatArray(4)
    private val lastEmittedJoyAxis = FloatArray(4)
    private val stickActiveModes = IntArray(NUM_STICK_SOURCES) { STICK_NONE }
    private val stickLastWheelMs = LongArray(NUM_STICK_SOURCES)
    private val joyAxisNonZero = BooleanArray(4)
    private var stickTickerRunning = false
    private var lastStickTickMs = 0L
    @Volatile private var cachedCanvasW = 0
    @Volatile private var cachedCanvasH = 0
    private val iniProbeLock = Any()
    @Volatile private var cachedIniGameDir: String = ""
    @Volatile private var cachedIniGameSize: Pair<Int, Int>? = null
    @Volatile private var iniProbeStartedDir: String = ""

    private fun isPhysicalStickSource(sourceId: Int): Boolean =
        sourceId == 2 || sourceId == 3 || sourceId == 5
    private class PhysicalDeviceState {
        var buttonsMask = 0
        val dpadDigital = BooleanArray(4)
        val dpadHat = BooleanArray(4)
        var ltDigital = false
        var ltAnalog = false
        var rtDigital = false
        var rtAnalog = false
        var lx = 0f
        var ly = 0f
        var rx = 0f
        var ry = 0f
    }

    private var physButtonsMask = 0
    private var physEffectiveMask = 0
    private var physLtEffective = false
    private var physRtEffective = false
    private var physAxes = FloatArray(8)
    private val physDevices = HashMap<Int, PhysicalDeviceState>()
    private var ctrlLatched = false
    private var cursorX = 400f
    private var cursorY = 300f
    private var cursorInitialized = false
    private var cursorUsingRealSurface = false
    private var cursorVisible = false

    private data class ViewportBounds(
        val minX: Float,
        val minY: Float,
        val maxX: Float,
        val maxY: Float
    )

    private val stickTickRunnable = object : Runnable {
        override fun run() {
            val now = SystemClock.uptimeMillis()
            val dtSec = ((now - lastStickTickMs).coerceIn(4L, 50L)) / 1000f
            lastStickTickMs = now
            val keepGoing = stepActiveAnalogSticks(now, dtSec)
            if (keepGoing) {
                mainHandler.postDelayed(this, STICK_TICK_INTERVAL_MS)
            } else {
                stickTickerRunning = false
            }
        }
    }

    fun resetIniResolutionCache() {
        synchronized(iniProbeLock) {
            cachedIniGameDir = ""
            cachedIniGameSize = null
            iniProbeStartedDir = ""
        }
    }

    fun invalidateCanvasSizeCache() {
        cachedCanvasW = 0
        cachedCanvasH = 0
        val surf = surfaceProvider?.invoke()
        if (surf == null || surf.width <= 0 || surf.height <= 0) {
            cursorInitialized = false
            cursorUsingRealSurface = false
        } else if (cursorInitialized) {
            val bounds = computeGameViewportBounds(surf.width, surf.height)
            if (!cursorUsingRealSurface) {
                cursorX = (bounds.minX + bounds.maxX) * 0.5f
                cursorY = (bounds.minY + bounds.maxY) * 0.5f
                cursorUsingRealSurface = true
            } else {
                cursorX = cursorX.coerceIn(bounds.minX, bounds.maxX)
                cursorY = cursorY.coerceIn(bounds.minY, bounds.maxY)
            }
            if (cursorVisible) {
                ElfEngineBridge.injectMouseMoveSafe(cursorX, cursorY)
                notifyCursorUpdated(surf.width, surf.height)
            }
        }
    }

    private fun probeIniResolution(gameDirPath: String): Pair<Int, Int>? {
        val dir = File(gameDirPath)
        val names = dir.list() ?: return null
        val iniFiles = names.asSequence()
            .filter {
                it.endsWith(".ini", ignoreCase = true) &&
                    !it.equals("desktop.ini", ignoreCase = true)
            }
            .map { File(dir, it) }
            .filter { it.isFile && it.length() in 1L..(128L * 1024L) }
            .sortedBy { if (it.name.startsWith("ai6", ignoreCase = true)) 0 else 1 }
            .toList()
        if (iniFiles.isEmpty()) return null
        for (ini in iniFiles) {
            val raw = runCatching { ini.readBytes() }.getOrNull() ?: continue
            val text = when {
                raw.size >= 2 && raw[0] == 0xFF.toByte() && raw[1] == 0xFE.toByte() ->
                    String(raw, 2, raw.size - 2, Charsets.UTF_16LE)
                raw.size >= 4 && (raw.size and 1) == 0 && raw[1] == 0.toByte() && raw[3] == 0.toByte() ->
                    String(raw, Charsets.UTF_16LE)
                else -> String(raw, Charsets.ISO_8859_1)
            }
            var w = 0
            var h = 0
            text.lineSequence().forEach { rawLine ->
                val line = rawLine.trim()
                if (line.isEmpty() || line.startsWith(";") || line.startsWith("#") || line.startsWith("[")) return@forEach
                val eq = line.indexOf('=')
                if (eq <= 0) return@forEach
                val k = line.substring(0, eq).trim().lowercase(Locale.ROOT)
                val v = line.substring(eq + 1).trim().takeWhile { it in '0'..'9' }.toIntOrNull() ?: return@forEach
                when (k) {
                    "width", "screenwidth", "windowwidth", "winwidth", "dispwidth", "resx" -> w = v
                    "height", "screenheight", "windowheight", "winheight", "dispheight", "resy" -> h = v
                }
            }
            if (w in 320..3840 && h in 200..2160) {
                return w to h
            }
        }
        return null
    }

    private fun scheduleIniResolutionProbe(activeDir: String) {
        val shouldStart = synchronized(iniProbeLock) {
            if (iniProbeStartedDir == activeDir) {
                false
            } else {
                iniProbeStartedDir = activeDir
                cachedIniGameDir = ""
                cachedIniGameSize = null
                true
            }
        }
        if (!shouldStart) return
        profileIoExecutor.execute {
            val probed = runCatching { probeIniResolution(activeDir) }.getOrNull()
            var updated = false
            synchronized(iniProbeLock) {
                if (iniProbeStartedDir == activeDir) {
                    cachedIniGameDir = activeDir
                    cachedIniGameSize = probed
                    updated = probed != null
                }
            }
            if (updated) {
                mainHandler.post { invalidateCanvasSizeCache() }
            }
        }
    }

    private fun queryKnownLogicalGameSize(): Pair<Int, Int>? {
        val entry = ElfEngineBridge.getActiveGameId()
            .takeIf { it.isNotBlank() }
            ?.let { GameCatalog.findById(it) }
        if (entry != null && entry.width > 0 && entry.height > 0) {
            return entry.width to entry.height
        }
        val activeDir = ElfEngineBridge.getActiveGameDir()
        if (activeDir.isNotBlank()) {
            if (cachedIniGameDir == activeDir) {
                return cachedIniGameSize
            }
            scheduleIniResolutionProbe(activeDir)
        }
        return null
    }

    private fun queryFallbackLogicalGameSize(): Pair<Int, Int> {
        queryKnownLogicalGameSize()?.let { return it }
        return if (ElfEngineBridge.getActiveEngine() == ElfEngine.AI5WIN) 640 to 480 else 800 to 600
    }

    private fun computeGameViewportBounds(cw: Int, ch: Int): ViewportBounds {
        if (cw <= 0 || ch <= 0) return ViewportBounds(0f, 0f, 0f, 0f)
        val known = queryKnownLogicalGameSize()
        if (known == null) {
            // Unrecognized custom game with unknown/dynamic aspect ratio (e.g. 16:9 / 16:10 widescreen):
            // never clamp to a hardcoded 4:3 box; span the full surface so left/right edges remain reachable.
            return ViewportBounds(
                0f,
                0f,
                (cw - 1).coerceAtLeast(0).toFloat(),
                (ch - 1).coerceAtLeast(0).toFloat()
            )
        }
        val (lw, lh) = known
        val scale = minOf(cw.toFloat() / lw.toFloat(), ch.toFloat() / lh.toFloat())
        val vpW = (lw * scale).coerceIn(1f, cw.toFloat())
        val vpH = (lh * scale).coerceIn(1f, ch.toFloat())
        val vpLeft = ((cw.toFloat() - vpW) * 0.5f).coerceAtLeast(0f)
        val vpTop = ((ch.toFloat() - vpH) * 0.5f).coerceAtLeast(0f)
        val maxX = (vpLeft + vpW - 1f).coerceIn(vpLeft, (cw - 1).coerceAtLeast(0).toFloat())
        val maxY = (vpTop + vpH - 1f).coerceIn(vpTop, (ch - 1).coerceAtLeast(0).toFloat())
        return ViewportBounds(vpLeft, vpTop, maxX, maxY)
    }

    private fun querySurfaceInfo(forceRefresh: Boolean = false): Triple<Int, Int, Boolean> {
        if (!forceRefresh) {
            val cw = cachedCanvasW
            val ch = cachedCanvasH
            if (cw > 0 && ch > 0) return Triple(cw, ch, true)
        }
        val surf = surfaceProvider?.invoke()
        if (surf != null && surf.width > 0 && surf.height > 0) {
            cachedCanvasW = surf.width
            cachedCanvasH = surf.height
            return Triple(surf.width, surf.height, true)
        }
        val (lw, lh) = queryFallbackLogicalGameSize()
        return Triple(lw, lh, false)
    }

    fun queryCanvasSize(forceRefresh: Boolean = false): Pair<Int, Int> {
        val (cw, ch, _) = querySurfaceInfo(forceRefresh)
        return cw to ch
    }

    private fun ensureCursorInitialized(cw: Int, ch: Int, isRealSurface: Boolean): ViewportBounds {
        val bounds = computeGameViewportBounds(cw, ch)
        if (!cursorInitialized || (!cursorUsingRealSurface && isRealSurface)) {
            cursorX = (bounds.minX + bounds.maxX) * 0.5f
            cursorY = (bounds.minY + bounds.maxY) * 0.5f
            cursorInitialized = true
            cursorUsingRealSurface = isRealSurface
        } else {
            cursorX = cursorX.coerceIn(bounds.minX, bounds.maxX)
            cursorY = cursorY.coerceIn(bounds.minY, bounds.maxY)
        }
        return bounds
    }

    fun getCurrentPointerOrCenter(): Pair<Int, Int> {
        val (cw, ch, isReal) = querySurfaceInfo()
        return if (cursorVisible && cursorInitialized) {
            val bounds = ensureCursorInitialized(cw, ch, isReal)
            cursorX.toInt().coerceIn(bounds.minX.toInt(), bounds.maxX.toInt()) to
                cursorY.toInt().coerceIn(bounds.minY.toInt(), bounds.maxY.toInt())
        } else {
            val bounds = computeGameViewportBounds(cw, ch)
            ((bounds.minX + bounds.maxX) * 0.5f).toInt() to
                ((bounds.minY + bounds.maxY) * 0.5f).toInt()
        }
    }

    private fun notifyCursorUpdated(cw: Int, ch: Int) {
        val cx = cursorX
        val cy = cursorY
        val vis = cursorVisible
        val cb = onCursorUpdated ?: return
        if (Looper.myLooper() == Looper.getMainLooper()) {
            cb.invoke(cx, cy, cw, ch, vis)
        } else {
            mainHandler.post { onCursorUpdated?.invoke(cx, cy, cw, ch, vis) }
        }
    }

    fun isCtrlSkipLatched(): Boolean {
        if (ElfEngineBridge.getActiveEngine() == ElfEngine.AI6WIN && ElfEngineBridge.isEngineReady()) {
            val state = ElfEngineBridge.getAi6SkipAutoStateSafe()
            if (state >= 0) {
                ctrlLatched = (state and ElfEngineBridge.AI6_STATE_SKIP_BIT) != 0
            }
        }
        return ctrlLatched
    }

    fun syncCtrlSkipLatchVisual(latched: Boolean) {
        ctrlLatched = latched
    }

    private fun notifyCtrlToggleChanged(latched: Boolean) {
        val cb = onCtrlToggleChanged ?: return
        if (Looper.myLooper() == Looper.getMainLooper()) {
            cb.invoke(latched)
        } else {
            mainHandler.post { onCtrlToggleChanged?.invoke(latched) }
        }
    }

    fun setCtrlSkipLatched(latched: Boolean, notifyNative: Boolean = true) {
        if (ElfEngineBridge.getActiveEngine() == ElfEngine.AI6WIN) {
            ctrlLatched = latched
            if (notifyNative) {
                ElfEngineBridge.setAi6SkipSafe(latched)
            }
            notifyCtrlToggleChanged(latched)
            return
        }
        val changed = ctrlLatched != latched
        ctrlLatched = latched
        if (changed && notifyNative) {
            ElfEngineBridge.toggleSkipSafe()
        }
        notifyCtrlToggleChanged(latched)
    }

    private fun applyActiveProfile(profile: GamepadProfile) {
        activeProfile = profile
        if (!activeProfile.physical.enabled) {
            physDevices.clear()
            releasePhysicalToggleBindings()
        }
        recomputePhysicalAggregate()
    }

    fun nativeSetGamepadConfigJson(json: String) {
        runCatching {
            applyActiveProfile(GamepadProfile.fromJson(JSONObject(json)))
        }
    }

    fun nativeSetVirtualStick(stickId: Int, x: Float, y: Float) {
        val sourceId = if (stickId == 1) 1 else 0
        val mode = if (sourceId == 0) activeProfile.virtual.leftStickMode else activeProfile.virtual.rightStickMode
        applyStickVector(sourceId, mode, x, y)
    }

    private fun deadzoneFraction(): Float =
        (activeProfile.physical.deadzonePct / 100f).coerceIn(0.05f, 0.55f)

    private fun rescaleStick(x: Float, y: Float, dead: Float): Pair<Float, Float> {
        val mag = hypot(x.toDouble(), y.toDouble()).toFloat()
        if (mag <= dead || mag <= 1e-5f) return 0f to 0f
        val scaled = ((mag - dead) / (1f - dead)).coerceIn(0f, 1f)
        val factor = scaled / mag
        return (x * factor) to (y * factor)
    }

    private fun releaseStickDirections(sourceId: Int) {
        val prevMode = stickDirModes[sourceId]
        val dirs = stickDirStates[sourceId]
        if (prevMode == STICK_ARROWS || prevMode == STICK_WASD) {
            val keys = if (prevMode == STICK_WASD) KEYS_WASD else KEYS_ARROWS
            for (i in 0 until 4) {
                if (dirs[i]) {
                    dirs[i] = false
                    setKeyHeldBySource("stick:$sourceId:$i", keys[i], false)
                }
            }
        } else {
            dirs.fill(false)
        }
        stickDirModes[sourceId] = STICK_NONE
    }

    private fun syncJoypadAxisPair(isRight: Boolean) {
        val virtSrc = if (isRight) 1 else 0
        val physSrc = if (isRight) 3 else 2
        val axisX = if (isRight) 2 else 0
        val axisY = axisX + 1
        val vx = if (stickActiveModes[virtSrc] == STICK_JOYPAD) stickJoyX[virtSrc] else 0f
        val vy = if (stickActiveModes[virtSrc] == STICK_JOYPAD) stickJoyY[virtSrc] else 0f
        val px = if (stickActiveModes[physSrc] == STICK_JOYPAD) stickJoyX[physSrc] else 0f
        val py = if (stickActiveModes[physSrc] == STICK_JOYPAD) stickJoyY[physSrc] else 0f
        val outX = (vx + px).coerceIn(-1f, 1f)
        val outY = (vy + py).coerceIn(-1f, 1f)
        joyAxisNonZero[axisX] = outX != 0f
        joyAxisNonZero[axisY] = outY != 0f
        if (outX != lastEmittedJoyAxis[axisX]) {
            lastEmittedJoyAxis[axisX] = outX
            Unit
        }
        if (outY != lastEmittedJoyAxis[axisY]) {
            lastEmittedJoyAxis[axisY] = outY
            Unit
        }
    }

    private fun applyStickVector(sourceId: Int, mode: Int, x: Float, y: Float) {
        val prevActiveMode = stickActiveModes[sourceId]
        if (stickDirModes[sourceId] != mode && stickDirModes[sourceId] != STICK_NONE) {
            releaseStickDirections(sourceId)
        }
        stickVecX[sourceId] = x.coerceIn(-1f, 1f)
        stickVecY[sourceId] = y.coerceIn(-1f, 1f)
        stickActiveModes[sourceId] = mode
        if (sourceId < 4 && prevActiveMode == STICK_JOYPAD && mode != STICK_JOYPAD) {
            stickJoyX[sourceId] = 0f
            stickJoyY[sourceId] = 0f
            syncJoypadAxisPair(isRight = (sourceId == 1 || sourceId == 3))
        }

        val dead = deadzoneFraction()
        when (mode) {
            STICK_MOUSE -> {
                val (sx, sy) = rescaleStick(stickVecX[sourceId], stickVecY[sourceId], dead)
                if (sx != 0f || sy != 0f) {
                    if (!stickTickerRunning) {
                        stepMouseCursor(sx, sy, 0.016f)
                        ensureStickTickerRunning()
                    }
                } else {
                    maybeStopStickTicker()
                }
            }
            STICK_WHEEL -> {
                val ay = abs(stickVecY[sourceId])
                if (ay > dead) {
                    val now = SystemClock.uptimeMillis()
                    if (now - stickLastWheelMs[sourceId] >= 120L) {
                        stickLastWheelMs[sourceId] = now
                        val delta = if (stickVecY[sourceId] < 0f) 1 else -1
                        ElfEngineBridge.injectMouseWheelSafe(delta.toFloat())
                    }
                    ensureStickTickerRunning()
                } else {
                    stickLastWheelMs[sourceId] = 0L
                    maybeStopStickTicker()
                }
            }
            STICK_ARROWS, STICK_WASD -> {
                val dirDead = dead.coerceIn(0.10f, 0.55f)
                val keys = if (mode == STICK_WASD) KEYS_WASD else KEYS_ARROWS
                val dirs = stickDirStates[sourceId]
                stickDirModes[sourceId] = mode
                val next = stickNextScratch
                next[0] = x < -dirDead
                next[1] = x > dirDead
                next[2] = y < -dirDead
                next[3] = y > dirDead
                for (i in 0 until 4) {
                    if (dirs[i] != next[i]) {
                        dirs[i] = next[i]
                        setKeyHeldBySource("stick:$sourceId:$i", keys[i], next[i])
                    }
                }
                maybeStopStickTicker()
            }
            STICK_JOYPAD -> {
                if (sourceId < 4) {
                    val (sx, sy) = rescaleStick(stickVecX[sourceId], stickVecY[sourceId], dead)
                    stickJoyX[sourceId] = sx
                    stickJoyY[sourceId] = sy
                    syncJoypadAxisPair(isRight = (sourceId == 1 || sourceId == 3))
                }
                maybeStopStickTicker()
            }
            else -> {
                maybeStopStickTicker()
            }
        }
    }

    private fun stepMouseCursor(sx: Float, sy: Float, dtSec: Float) {
        val (cw, ch, isReal) = querySurfaceInfo()
        val bounds = ensureCursorInitialized(cw, ch, isReal)
        val vpW = (bounds.maxX - bounds.minX).coerceAtLeast(1f)
        val speedPct = activeProfile.physical.cursorSpeedPct
            .coerceIn(CURSOR_SPEED_PCT_MIN, CURSOR_SPEED_PCT_MAX) / 100f
        val pxPerSec = vpW * 0.65f * speedPct
        val step = pxPerSec * dtSec
        cursorX = (cursorX + sx * step).coerceIn(bounds.minX, bounds.maxX)
        cursorY = (cursorY + sy * step).coerceIn(bounds.minY, bounds.maxY)
        cursorVisible = true
        ElfEngineBridge.injectMouseMoveSafe(cursorX, cursorY)
        notifyCursorUpdated(cw, ch)
    }

    private fun stepActiveAnalogSticks(now: Long, dtSec: Float): Boolean {
        val dead = deadzoneFraction()
        val physEnabled = activeProfile.physical.enabled
        var anyActive = false
        var mouseDx = 0f
        var mouseDy = 0f
        for (i in 0 until NUM_STICK_SOURCES) {
            if (isPhysicalStickSource(i) && !physEnabled) continue
            when (stickActiveModes[i]) {
                STICK_MOUSE -> {
                    val (sx, sy) = rescaleStick(stickVecX[i], stickVecY[i], dead)
                    if (sx != 0f || sy != 0f) {
                        mouseDx += sx
                        mouseDy += sy
                        anyActive = true
                    }
                }
                STICK_WHEEL -> {
                    val rawY = stickVecY[i]
                    val ay = abs(rawY)
                    if (ay > dead) {
                        anyActive = true
                        val strength = ((ay - dead) / (1f - dead)).coerceIn(0f, 1f)
                        val intervalMs = (260L - (strength * 170f).toLong()).coerceIn(90L, 260L)
                        if (now - stickLastWheelMs[i] >= intervalMs) {
                            stickLastWheelMs[i] = now
                            val delta = if (rawY < 0f) 1 else -1
                            ElfEngineBridge.injectMouseWheelSafe(delta.toFloat())
                        }
                    }
                }
            }
        }
        if (mouseDx != 0f || mouseDy != 0f) {
            stepMouseCursor(mouseDx.coerceIn(-1f, 1f), mouseDy.coerceIn(-1f, 1f), dtSec)
        }
        return anyActive
    }

    private fun hasActiveContinuousStick(): Boolean {
        val dead = deadzoneFraction()
        val physEnabled = activeProfile.physical.enabled
        for (i in 0 until NUM_STICK_SOURCES) {
            if (isPhysicalStickSource(i) && !physEnabled) continue
            when (stickActiveModes[i]) {
                STICK_MOUSE -> {
                    val (sx, sy) = rescaleStick(stickVecX[i], stickVecY[i], dead)
                    if (sx != 0f || sy != 0f) return true
                }
                STICK_WHEEL -> {
                    if (abs(stickVecY[i]) > dead) return true
                }
            }
        }
        return false
    }

    private fun ensureStickTickerRunning() {
        if (stickTickerRunning) return
        stickTickerRunning = true
        lastStickTickMs = SystemClock.uptimeMillis()
        mainHandler.postDelayed(stickTickRunnable, STICK_TICK_INTERVAL_MS)
    }

    private fun maybeStopStickTicker() {
        if (stickTickerRunning && !hasActiveContinuousStick()) {
            mainHandler.removeCallbacks(stickTickRunnable)
            stickTickerRunning = false
        }
    }

    private fun dpadKeysForMode(stickMode: Int): IntArray =
        if (stickMode == STICK_WASD) KEYS_WASD else KEYS_ARROWS

    private fun computePovHundredthsDeg(left: Boolean, right: Boolean, up: Boolean, down: Boolean): Int {
        val x = (if (right) 1 else 0) - (if (left) 1 else 0)
        val y = (if (down) 1 else 0) - (if (up) 1 else 0)
        return when {
            x == 0 && y < 0 -> 0
            x > 0 && y < 0 -> 4500
            x > 0 && y == 0 -> 9000
            x > 0 && y > 0 -> 13500
            x == 0 && y > 0 -> 18000
            x < 0 && y > 0 -> 22500
            x < 0 && y == 0 -> 27000
            x < 0 && y < 0 -> 31500
            else -> -1
        }
    }

    private fun syncJoypadPov() {
        val l = virtualDpadPovDirs[0] || physDpadPovDirs[0]
        val r = virtualDpadPovDirs[1] || physDpadPovDirs[1]
        val u = virtualDpadPovDirs[2] || physDpadPovDirs[2]
        val d = virtualDpadPovDirs[3] || physDpadPovDirs[3]
        val pov = computePovHundredthsDeg(l, r, u, d)
        if (pov != lastEmittedJoyPov) {
            lastEmittedJoyPov = pov
            Unit
        }
    }

    private fun applyDpadState(
        sourcePrefix: String,
        stickSourceId: Int,
        povDirs: BooleanArray,
        state: BooleanArray,
        prevMode: Int,
        nextMode: Int,
        left: Boolean,
        right: Boolean,
        up: Boolean,
        down: Boolean
    ): Int {
        if (prevMode != nextMode) {
            when (prevMode) {
                STICK_ARROWS, STICK_WASD -> {
                    val prevKeys = dpadKeysForMode(prevMode)
                    for (i in 0 until 4) {
                        if (state[i]) {
                            state[i] = false
                            setKeyHeldBySource("$sourcePrefix:$i", prevKeys[i], false)
                        }
                    }
                }
                STICK_MOUSE, STICK_WHEEL -> {
                    applyStickVector(stickSourceId, STICK_NONE, 0f, 0f)
                }
                STICK_JOYPAD -> {
                    povDirs.fill(false)
                    syncJoypadPov()
                }
            }
            state.fill(false)
        }
        val next = dpadNextScratch
        next[0] = left
        next[1] = right
        next[2] = up
        next[3] = down
        when (nextMode) {
            STICK_NONE -> {
                state.fill(false)
            }
            STICK_ARROWS, STICK_WASD -> {
                val keys = dpadKeysForMode(nextMode)
                for (i in 0 until 4) {
                    if (state[i] != next[i]) {
                        state[i] = next[i]
                        setKeyHeldBySource("$sourcePrefix:$i", keys[i], next[i])
                    }
                }
            }
            STICK_MOUSE -> {
                for (i in 0 until 4) state[i] = next[i]
                var vx = (if (right) 1f else 0f) - (if (left) 1f else 0f)
                var vy = (if (down) 1f else 0f) - (if (up) 1f else 0f)
                if (vx != 0f && vy != 0f) {
                    vx *= 0.70710677f
                    vy *= 0.70710677f
                }
                applyStickVector(stickSourceId, STICK_MOUSE, vx, vy)
            }
            STICK_WHEEL -> {
                for (i in 0 until 4) state[i] = next[i]
                val vy = (if (down) 1f else 0f) - (if (up) 1f else 0f)
                applyStickVector(stickSourceId, STICK_WHEEL, 0f, vy)
            }
            STICK_JOYPAD -> {
                for (i in 0 until 4) {
                    state[i] = next[i]
                    povDirs[i] = next[i]
                }
                syncJoypadPov()
            }
            else -> {
                state.fill(false)
            }
        }
        return nextMode
    }

    fun nativeSetVirtualDPad(stickMode: Int, left: Boolean, right: Boolean, up: Boolean, down: Boolean) {
        virtualDpadMode = applyDpadState(
            sourcePrefix = "vdpad",
            stickSourceId = 4,
            povDirs = virtualDpadPovDirs,
            state = virtualDpadState,
            prevMode = virtualDpadMode,
            nextMode = stickMode,
            left = left,
            right = right,
            up = up,
            down = down
        )
    }

    fun nativeSetVirtualButton(
        slotId: Int,
        actionType: Int,
        code: Int,
        code2: Int,
        toggleMode: Boolean,
        pressed: Boolean
    ) {
        val spec = GamepadActionSpec(actionType, code, code2, toggleMode)
        val sourceKey = "btn:$slotId"
        if (actionType == ACTION_CTRL_TOGGLE) {
            if (pressed) {
                setCtrlSkipLatched(!isCtrlSkipLatched(), notifyNative = true)
            }
            return
        }
        if (actionType == ACTION_EMU_CMD) {
            if (pressed) {
                mainHandler.post { onEmulatorCommand?.invoke(code) }
            }
            return
        }
        if (toggleMode && actionType in listOf(ACTION_VK, ACTION_MOUSE_BTN, ACTION_COMBO, ACTION_JOYPAD_BTN)) {
            if (!pressed) return
            val next = !(slotToggleStates[slotId] ?: false)
            slotToggleStates[slotId] = next
            val effectiveSpec = if (next) {
                slotActiveSpec[slotId] = spec
                spec
            } else {
                slotActiveSpec.remove(slotId) ?: spec
            }
            dispatchActionSpec(sourceKey, effectiveSpec, next)
            return
        }
        if (pressed) {
            slotActiveSpec[slotId] = spec
            dispatchActionSpec(sourceKey, spec, true)
        } else {
            val releaseSpec = slotActiveSpec.remove(slotId) ?: spec
            dispatchActionSpec(sourceKey, releaseSpec, false)
        }
    }

    private fun dispatchActionSpec(sourceKey: String, spec: GamepadActionSpec, pressed: Boolean) {
        when (spec.type) {
            ACTION_VK -> setKeyHeldBySource(sourceKey, spec.code, pressed)
            ACTION_MOUSE_BTN -> {
                if (spec.code == VK_LBUTTON) {
                    if (pressed) {
                        if (cursorVisible) {
                            lbuttonAsEnterSources.remove(sourceKey)
                            setMouseBtnHeldBySource(sourceKey, 0, true)
                        } else {
                            /* When the virtual mouse cursor is hidden, treat LClick (default A button)
                             * as universal Enter/Confirm so A consistently confirms dialogue, choices,
                             * title menu, save/load, and AI5WIN instead of clicking an invisible center spot. */
                            lbuttonAsEnterSources.add(sourceKey)
                            setKeyHeldBySource(sourceKey, VK_RETURN, true)
                        }
                    } else {
                        if (lbuttonAsEnterSources.remove(sourceKey)) {
                            setKeyHeldBySource(sourceKey, VK_RETURN, false)
                        } else {
                            setMouseBtnHeldBySource(sourceKey, 0, false)
                        }
                    }
                } else if (spec.code == VK_RBUTTON) {
                    if (pressed) {
                        if (cursorVisible) {
                            rbuttonAsEscapeSources.remove(sourceKey)
                            setMouseBtnHeldBySource(sourceKey, 1, true)
                        } else {
                            /* When the virtual mouse cursor is hidden, treat RClick (default B button)
                             * as VK_ESCAPE so B cancels/hides UI without injecting an invisible center-screen
                             * mouse move that hijacks AI6WIN D-pad focus or wipes AI5WIN touch coordinates. */
                            rbuttonAsEscapeSources.add(sourceKey)
                            setKeyHeldBySource(sourceKey, VK_ESCAPE, true)
                        }
                    } else {
                        if (rbuttonAsEscapeSources.remove(sourceKey)) {
                            setKeyHeldBySource(sourceKey, VK_ESCAPE, false)
                        } else {
                            setMouseBtnHeldBySource(sourceKey, 1, false)
                        }
                    }
                } else {
                    val btn = when (spec.code) {
                        VK_MBUTTON -> 2
                        else -> 0
                    }
                    setMouseBtnHeldBySource(sourceKey, btn, pressed)
                }
            }
            ACTION_MOUSE_WHEEL -> {
                if (pressed) {
                    val delta = if (spec.code >= 0) 1 else -1
                    ElfEngineBridge.injectMouseWheelSafe(delta.toFloat())
                }
            }
            ACTION_JOYPAD_BTN -> {
                setJoyBtnHeldBySource(sourceKey, spec.code, pressed)
            }
            ACTION_COMBO -> {
                if (pressed) {
                    if (spec.code2 != 0) setKeyHeldBySource("$sourceKey:mod", spec.code2, true)
                    if (spec.code != 0) setKeyHeldBySource(sourceKey, spec.code, true)
                } else {
                    if (spec.code != 0) setKeyHeldBySource(sourceKey, spec.code, false)
                    if (spec.code2 != 0) setKeyHeldBySource("$sourceKey:mod", spec.code2, false)
                }
            }
        }
    }

    private fun setKeyHeldBySource(sourceKey: String, vk: Int, pressed: Boolean) {
        if (vk == 0) return
        if (pressed) {
            val holders = vkHoldSources.getOrPut(vk) { HashSet() }
            val wasHeld = holders.isNotEmpty()
            holders.add(sourceKey)
            val cancelledPending = pendingKeyRelease.remove(vk)?.let { mainHandler.removeCallbacks(it); true } ?: false
            if (!wasHeld || cancelledPending || !heldVks.contains(vk)) {
                keyPressTimeMs[vk] = SystemClock.uptimeMillis()
                heldVks.add(vk)
                ElfEngineBridge.sendVkSafe(vk, true)
            }
        } else {
            val holders = vkHoldSources[vk]
            holders?.remove(sourceKey)
            if (holders != null && holders.isNotEmpty()) {
                return
            }
            vkHoldSources.remove(vk)
            pendingKeyRelease.remove(vk)?.let { mainHandler.removeCallbacks(it) }
            val elapsed = SystemClock.uptimeMillis() - (keyPressTimeMs[vk] ?: 0L)
            if (heldVks.contains(vk) && elapsed in 0 until MIN_TAP_HOLD_MS) {
                val delay = MIN_TAP_HOLD_MS - elapsed
                val r = Runnable {
                    pendingKeyRelease.remove(vk)
                    if (vkHoldSources[vk].isNullOrEmpty() && heldVks.remove(vk)) {
                        ElfEngineBridge.sendVkSafe(vk, false)
                    }
                }
                pendingKeyRelease[vk] = r
                mainHandler.postDelayed(r, delay)
            } else if (heldVks.remove(vk)) {
                ElfEngineBridge.sendVkSafe(vk, false)
            }
        }
    }

    private fun setMouseBtnHeldBySource(sourceKey: String, btn: Int, pressed: Boolean) {
        val (cw, ch, isReal) = querySurfaceInfo()
        ensureCursorInitialized(cw, ch, isReal)
        val cx = cursorX.toInt()
        val cy = cursorY.toInt()
        if (pressed) {
            val holders = mouseBtnHoldSources.getOrPut(btn) { HashSet() }
            val wasHeld = holders.isNotEmpty()
            holders.add(sourceKey)
            val cancelledPending = pendingMouseRelease.remove(btn)?.let { mainHandler.removeCallbacks(it); true } ?: false
            if (!wasHeld || cancelledPending || !heldMouseButtons.contains(btn)) {
                mousePressTimeMs[btn] = SystemClock.uptimeMillis()
                heldMouseButtons.add(btn)
                runCatching {
                    ElfEngineBridge.injectMouseMoveSafe(cx.toFloat(), cy.toFloat())
                    ElfEngineBridge.injectMouseButtonSafe(btn, true, cx.toFloat(), cy.toFloat())
                }
            }
        } else {
            val holders = mouseBtnHoldSources[btn]
            holders?.remove(sourceKey)
            if (holders != null && holders.isNotEmpty()) {
                return
            }
            mouseBtnHoldSources.remove(btn)
            pendingMouseRelease.remove(btn)?.let { mainHandler.removeCallbacks(it) }
            val elapsed = SystemClock.uptimeMillis() - (mousePressTimeMs[btn] ?: 0L)
            if (heldMouseButtons.contains(btn) && elapsed in 0 until MIN_TAP_HOLD_MS) {
                val delay = MIN_TAP_HOLD_MS - elapsed
                val r = Runnable {
                    pendingMouseRelease.remove(btn)
                    if (mouseBtnHoldSources[btn].isNullOrEmpty() && heldMouseButtons.remove(btn)) {
                        val (rw, rh, rIsReal) = querySurfaceInfo()
                        ensureCursorInitialized(rw, rh, rIsReal)
                        ElfEngineBridge.injectMouseButtonSafe(btn, false, cursorX, cursorY)
                    }
                }
                pendingMouseRelease[btn] = r
                mainHandler.postDelayed(r, delay)
            } else if (heldMouseButtons.remove(btn)) {
                ElfEngineBridge.injectMouseButtonSafe(btn, false, cx.toFloat(), cy.toFloat())
            }
        }
    }

    private fun setJoyBtnHeldBySource(sourceKey: String, btn: Int, pressed: Boolean) {
        if (btn < 0) return
        if (pressed) {
            val holders = joyBtnHoldSources.getOrPut(btn) { HashSet() }
            val wasHeld = holders.isNotEmpty()
            holders.add(sourceKey)
            val cancelledPending = pendingJoyRelease.remove(btn)?.let { mainHandler.removeCallbacks(it); true } ?: false
            if (!wasHeld || cancelledPending || !heldJoyButtons.contains(btn)) {
                joyPressTimeMs[btn] = SystemClock.uptimeMillis()
                heldJoyButtons.add(btn)
                Unit
            }
        } else {
            val holders = joyBtnHoldSources[btn]
            holders?.remove(sourceKey)
            if (holders != null && holders.isNotEmpty()) {
                return
            }
            joyBtnHoldSources.remove(btn)
            pendingJoyRelease.remove(btn)?.let { mainHandler.removeCallbacks(it) }
            val elapsed = SystemClock.uptimeMillis() - (joyPressTimeMs[btn] ?: 0L)
            if (heldJoyButtons.contains(btn) && elapsed in 0 until MIN_TAP_HOLD_MS) {
                val delay = MIN_TAP_HOLD_MS - elapsed
                val r = Runnable {
                    pendingJoyRelease.remove(btn)
                    if (joyBtnHoldSources[btn].isNullOrEmpty() && heldJoyButtons.remove(btn)) {
                        Unit
                    }
                }
                pendingJoyRelease[btn] = r
                mainHandler.postDelayed(r, delay)
            } else if (heldJoyButtons.remove(btn)) {
                Unit
            }
        }
    }

    private fun cancelPendingDelayedReleases() {
        for (r in pendingKeyRelease.values) mainHandler.removeCallbacks(r)
        pendingKeyRelease.clear()
        for (r in pendingMouseRelease.values) mainHandler.removeCallbacks(r)
        pendingMouseRelease.clear()
        for (r in pendingJoyRelease.values) mainHandler.removeCallbacks(r)
        pendingJoyRelease.clear()
    }

    fun clearLocalVirtualInputState(clearToggleLatches: Boolean = true) {
        mainHandler.removeCallbacks(stickTickRunnable)
        stickTickerRunning = false
        cancelPendingDelayedReleases()
        heldVks.clear()
        heldMouseButtons.clear()
        heldJoyButtons.clear()
        lbuttonAsEnterSources.clear()
        rbuttonAsEscapeSources.clear()
        vkHoldSources.clear()
        mouseBtnHoldSources.clear()
        joyBtnHoldSources.clear()
        keyPressTimeMs.clear()
        mousePressTimeMs.clear()
        joyPressTimeMs.clear()
        if (clearToggleLatches) {
            slotToggleStates.clear()
        }
        slotActiveSpec.clear()
        virtualDpadState.fill(false)
        virtualDpadMode = STICK_ARROWS
        physDpadState.fill(false)
        physDpadMode = STICK_ARROWS
        physDpadDigital.fill(false)
        physDpadHat.fill(false)
        physDpadCustomHeld.fill(false)
        virtualDpadPovDirs.fill(false)
        physDpadPovDirs.fill(false)
        lastEmittedJoyPov = -1
        for (i in 0 until NUM_STICK_SOURCES) {
            stickDirStates[i].fill(false)
            stickDirModes[i] = STICK_NONE
            stickVecX[i] = 0f
            stickVecY[i] = 0f
            stickActiveModes[i] = STICK_NONE
            stickLastWheelMs[i] = 0L
        }
        for (i in 0 until 4) {
            stickJoyX[i] = 0f
            stickJoyY[i] = 0f
            lastEmittedJoyAxis[i] = 0f
            joyAxisNonZero[i] = false
        }
        physButtonsMask = 0
        physEffectiveMask = 0
        physLtEffective = false
        physRtEffective = false
        physAxes.fill(0f)
        physDevices.clear()
        if (clearToggleLatches) {
            ctrlLatched = false
            cursorVisible = false
        }
    }

    fun nativeClearVirtualInputs(clearToggleLatches: Boolean = true) {
        mainHandler.removeCallbacks(stickTickRunnable)
        stickTickerRunning = false
        cancelPendingDelayedReleases()
        for (vk in heldVks.toList()) {
            ElfEngineBridge.sendVkSafe(vk, false)
        }
        val (cw, ch, isReal) = querySurfaceInfo()
        ensureCursorInitialized(cw, ch, isReal)
        for (btn in heldMouseButtons.toList()) {
            ElfEngineBridge.injectMouseButtonSafe(btn, false, cursorX, cursorY)
        }
        for (jbtn in heldJoyButtons.toList()) {
            Unit
        }
        for (axis in joyAxisNonZero.indices) {
            if (joyAxisNonZero[axis] || lastEmittedJoyAxis[axis] != 0f) {
                Unit
            }
        }
        if (lastEmittedJoyPov != -1) {
            Unit
        }
        val wasCtrlLatched = clearToggleLatches && ctrlLatched
        val wasCursorVisible = clearToggleLatches && cursorVisible
        if (wasCtrlLatched) {
            if (ElfEngineBridge.getActiveEngine() == ElfEngine.AI6WIN) {
                ElfEngineBridge.setAi6SkipSafe(false)
            } else {
                ElfEngineBridge.toggleSkipSafe()
            }
        }
        clearLocalVirtualInputState(clearToggleLatches = clearToggleLatches)
        if (wasCtrlLatched) {
            notifyCtrlToggleChanged(false)
        }
        if (wasCursorVisible) {
            notifyCursorUpdated(cw, ch)
        }
    }

    private fun dispatchPhysicalSlotChange(slot: Int, pressed: Boolean, binding: GamepadActionSpec?) {
        val slotId = 100 + slot
        if (pressed) {
            if (binding != null) {
                nativeSetVirtualButton(slotId, binding.type, binding.code, binding.code2, binding.toggleMode, true)
            }
        } else {
            val activeSpec = slotActiveSpec[slotId]
            if (activeSpec != null) {
                if (!activeSpec.toggleMode) {
                    slotActiveSpec.remove(slotId)
                    dispatchActionSpec("btn:$slotId", activeSpec, false)
                }
            } else if (binding != null && !binding.toggleMode) {
                nativeSetVirtualButton(slotId, binding.type, binding.code, binding.code2, false, false)
            }
        }
    }

    private fun syncPhysicalDpad(phys: PhysicalPadConfig) {
        val rawDirs = syncDpadRawScratch
        val modeDirs = syncDpadModeScratch
        for (i in 0 until 4) {
            val raw = physDpadDigital[i] || physDpadHat[i]
            rawDirs[i] = raw
            val slot = physDpadSlots[i]
            val customSpec = phys.bindings[slot]?.takeIf { it.type != ACTION_NONE }
            val wantCustom = phys.enabled && customSpec != null && raw
            if (wantCustom != physDpadCustomHeld[i]) {
                physDpadCustomHeld[i] = wantCustom
                dispatchPhysicalSlotChange(slot, wantCustom, customSpec)
            }
            modeDirs[i] = phys.enabled && customSpec == null && raw
        }
        physDpadMode = applyDpadState(
            sourcePrefix = "pdpad",
            stickSourceId = 5,
            povDirs = physDpadPovDirs,
            state = physDpadState,
            prevMode = physDpadMode,
            nextMode = phys.dpadMode,
            left = modeDirs[0],
            right = modeDirs[1],
            up = modeDirs[2],
            down = modeDirs[3]
        )
    }

    private fun recomputePhysicalAggregate() {
        val phys = activeProfile.physical
        var aggMask = 0
        var aggLt = false
        var aggRt = false
        val aggDpadDig = aggDpadDigScratch
        val aggDpadHat = aggDpadHatScratch
        aggDpadDig.fill(false)
        aggDpadHat.fill(false)
        var sumLx = 0f
        var sumLy = 0f
        var sumRx = 0f
        var sumRy = 0f
        var maxLt = 0f
        var maxRt = 0f
        for (dev in physDevices.values) {
            aggMask = aggMask or dev.buttonsMask
            if (dev.ltDigital || dev.ltAnalog) {
                aggLt = true
                maxLt = 1f
            }
            if (dev.rtDigital || dev.rtAnalog) {
                aggRt = true
                maxRt = 1f
            }
            for (i in 0 until 4) {
                if (dev.dpadDigital[i]) aggDpadDig[i] = true
                if (dev.dpadHat[i]) aggDpadHat[i] = true
            }
            sumLx += dev.lx
            sumLy += dev.ly
            sumRx += dev.rx
            sumRy += dev.ry
        }
        if (aggLt) aggMask = aggMask or (1 shl PAD_LT)
        if (aggRt) aggMask = aggMask or (1 shl PAD_RT)
        physButtonsMask = aggMask

        val clx = sumLx.coerceIn(-1f, 1f)
        val cly = sumLy.coerceIn(-1f, 1f)
        val crx = sumRx.coerceIn(-1f, 1f)
        val cry = sumRy.coerceIn(-1f, 1f)
        val aggHatX = (if (aggDpadHat[1]) 1f else 0f) - (if (aggDpadHat[0]) 1f else 0f)
        val aggHatY = (if (aggDpadHat[3]) 1f else 0f) - (if (aggDpadHat[2]) 1f else 0f)
        physAxes[0] = clx
        physAxes[1] = cly
        physAxes[2] = crx
        physAxes[3] = cry
        physAxes[4] = maxLt
        physAxes[5] = maxRt
        physAxes[6] = aggHatX
        physAxes[7] = aggHatY

        // Always update sticks (clearing to 0 if physical disabled or last controller removed)
        val lMode = if (phys.enabled) phys.leftStickMode else stickActiveModes[2]
        val rMode = if (phys.enabled) phys.rightStickMode else stickActiveModes[3]
        applyStickVector(2, lMode, if (phys.enabled) clx else 0f, if (phys.enabled) cly else 0f)
        applyStickVector(3, rMode, if (phys.enabled) crx else 0f, if (phys.enabled) cry else 0f)

        // Triggers (gate on phys.enabled so disabling physical input releases held non-toggle triggers)
        val nextLt = phys.enabled && aggLt
        if (nextLt != physLtEffective) {
            physLtEffective = nextLt
            dispatchPhysicalSlotChange(PAD_LT, nextLt, phys.bindings[PAD_LT])
        }
        val nextRt = phys.enabled && aggRt
        if (nextRt != physRtEffective) {
            physRtEffective = nextRt
            dispatchPhysicalSlotChange(PAD_RT, nextRt, phys.bindings[PAD_RT])
        }

        // D-pad (digital + hat + custom per-direction bindings)
        for (i in 0 until 4) {
            physDpadDigital[i] = phys.enabled && aggDpadDig[i]
            physDpadHat[i] = phys.enabled && aggDpadHat[i]
        }
        syncPhysicalDpad(phys)

        // Regular physical buttons (exclude D-pad and LT/RT which are handled above)
        val prevEffective = physEffectiveMask
        val nextEffective = if (phys.enabled) aggMask else 0
        physEffectiveMask = nextEffective
        val changed = prevEffective xor nextEffective
        if (changed != 0) {
            for (slot in 0 until 20) {
                val bit = 1 shl slot
                if ((changed and bit) == 0) continue
                if (slot == PAD_LT || slot == PAD_RT ||
                    slot == PAD_DPAD_LEFT || slot == PAD_DPAD_RIGHT ||
                    slot == PAD_DPAD_UP || slot == PAD_DPAD_DOWN
                ) continue
                val pressedNow = (nextEffective and bit) != 0
                dispatchPhysicalSlotChange(slot, pressedNow, phys.bindings[slot])
            }
        }
        maybeStopStickTicker()
    }

    fun nativeSetAndroidControllerKey(deviceId: Int, keycode: Int, pressed: Boolean) {
        val rawSlot = androidKeyCodeToPadSlot(keycode) ?: return
        val phys = activeProfile.physical
        val slot = if (phys.swapAbXy) {
            when (rawSlot) {
                PAD_A -> PAD_B
                PAD_B -> PAD_A
                PAD_X -> PAD_Y
                PAD_Y -> PAD_X
                else -> rawSlot
            }
        } else rawSlot

        val dev = physDevices.getOrPut(deviceId) { PhysicalDeviceState() }
        when (slot) {
            PAD_LT -> dev.ltDigital = pressed
            PAD_RT -> dev.rtDigital = pressed
            PAD_DPAD_LEFT -> {
                dev.dpadDigital[0] = pressed
                dev.buttonsMask = if (pressed) dev.buttonsMask or (1 shl slot) else dev.buttonsMask and (1 shl slot).inv()
            }
            PAD_DPAD_RIGHT -> {
                dev.dpadDigital[1] = pressed
                dev.buttonsMask = if (pressed) dev.buttonsMask or (1 shl slot) else dev.buttonsMask and (1 shl slot).inv()
            }
            PAD_DPAD_UP -> {
                dev.dpadDigital[2] = pressed
                dev.buttonsMask = if (pressed) dev.buttonsMask or (1 shl slot) else dev.buttonsMask and (1 shl slot).inv()
            }
            PAD_DPAD_DOWN -> {
                dev.dpadDigital[3] = pressed
                dev.buttonsMask = if (pressed) dev.buttonsMask or (1 shl slot) else dev.buttonsMask and (1 shl slot).inv()
            }
            else -> {
                dev.buttonsMask = if (pressed) dev.buttonsMask or (1 shl slot) else dev.buttonsMask and (1 shl slot).inv()
            }
        }
        recomputePhysicalAggregate()
    }

    fun nativeSetAndroidControllerMotion(
        deviceId: Int,
        lx: Float, ly: Float, rx: Float, ry: Float,
        lt: Float, rt: Float, hatX: Float, hatY: Float
    ) {
        val dev = physDevices.getOrPut(deviceId) { PhysicalDeviceState() }
        dev.lx = lx.coerceIn(-1f, 1f)
        dev.ly = ly.coerceIn(-1f, 1f)
        dev.rx = rx.coerceIn(-1f, 1f)
        dev.ry = ry.coerceIn(-1f, 1f)
        // Analog triggers with hysteresis (press >= 0.55f, release <= 0.35f) tracked per device
        dev.ltAnalog = if (dev.ltAnalog) lt > TRIGGER_RELEASE_THRESHOLD else lt >= TRIGGER_PRESS_THRESHOLD
        dev.rtAnalog = if (dev.rtAnalog) rt > TRIGGER_RELEASE_THRESHOLD else rt >= TRIGGER_PRESS_THRESHOLD
        dev.dpadHat[0] = hatX < -0.5f
        dev.dpadHat[1] = hatX > 0.5f
        dev.dpadHat[2] = hatY < -0.5f
        dev.dpadHat[3] = hatY > 0.5f
        recomputePhysicalAggregate()
    }

    private fun releasePhysicalToggleBindings() {
        val toggledPhysSlots = slotToggleStates.entries
            .filter { it.key >= 100 && it.value }
            .map { it.key }
            .toList()
        for (slotId in toggledPhysSlots) {
            slotToggleStates.remove(slotId)
            val spec = slotActiveSpec.remove(slotId) ?: continue
            dispatchActionSpec("btn:$slotId", spec, false)
        }
    }

    fun onAndroidControllerRemoved(deviceId: Int) {
        deviceCapsCache.remove(deviceId)
        if (physDevices.remove(deviceId) != null) {
            if (physDevices.isEmpty()) {
                releasePhysicalToggleBindings()
            }
            recomputePhysicalAggregate()
        }
    }

    fun getPhysicalButtonsMask(): Int = physButtonsMask

    fun copyPhysicalAxes(dst: FloatArray) {
        val len = minOf(dst.size, physAxes.size)
        System.arraycopy(physAxes, 0, dst, 0, len)
    }

    fun nativeGetControllerStatusJson(): String {
        val axesArr = JSONArray()
        for (v in physAxes) axesArr.put(v.toDouble())
        return JSONObject()
            .put("connectedCount", 0)
            .put("buttonsMask", physButtonsMask)
            .put("axes", axesArr)
            .toString()
    }

    fun toggleGamepadCursor() {
        nativeResetGamepadCursor(!cursorVisible)
    }

    fun nativeResetGamepadCursor(visible: Boolean) {
        val (cw, ch, isReal) = querySurfaceInfo(forceRefresh = true)
        val bounds = computeGameViewportBounds(cw, ch)
        cursorX = (bounds.minX + bounds.maxX) * 0.5f
        cursorY = (bounds.minY + bounds.maxY) * 0.5f
        cursorInitialized = true
        cursorUsingRealSurface = isReal
        cursorVisible = visible
        if (visible) {
            ElfEngineBridge.injectMouseMoveSafe(cursorX, cursorY)
        }
        notifyCursorUpdated(cw, ch)
    }

    // --- Localization & profile storage helpers ---

    fun tr(context: Context, zh: String, ja: String, en: String): String {
        val lang = AppSettings.resolveLocale(context).language
        return when {
            lang.startsWith("zh") -> zh
            lang.startsWith("ja") -> ja
            else -> en
        }
    }

    fun resolveActivity(context: Context): Activity? {
        var ctx: Context? = context
        while (ctx is ContextWrapper) {
            if (ctx is Activity) return ctx
            ctx = ctx.baseContext
        }
        return null
    }

    fun canEditButtonsAndLayout(context: Context): Boolean =
        resolveActivity(context) !is ElfGameActivity

    fun notifyButtonsAndLayoutEditingBlocked(context: Context) {
        Toast.makeText(
            context,
            tr(
                context,
                "游戏进行中无法自定义按键与布局，请先退出游戏，在「设置 → 手柄设置」中修改。",
                "プレイ中はキー配置とレイアウトを編集できません。ゲームを終了し、「設定 → パッド設定」から変更してください。",
                "Buttons and layout can't be customized while a game is running. Exit the game and change them in Settings → Gamepad."
            ),
            Toast.LENGTH_LONG
        ).show()
    }

    private val legacySuffixRegex = Regex("^(.*)_u[0-9a-f]{8}$")
    private val SAFE_PROFILE_KEY_REGEX = Regex("[^A-Za-z0-9._-]")

    fun normalizeGameProfileKey(gameRootOrId: String?): String? {
        if (gameRootOrId.isNullOrBlank()) return null
        val trimmed = gameRootOrId.trim().trimEnd('/')
        val base = File(trimmed).name.ifBlank { trimmed }
        val sanitized = base.replace(SAFE_PROFILE_KEY_REGEX, "_")
        if (sanitized.isBlank()) return null
        if (sanitized == base) return sanitized
        val crc = java.util.zip.CRC32()
        crc.update(base.toByteArray(Charsets.UTF_8))
        val suffix = String.format(Locale.ROOT, "%08x", crc.value)
        return "${sanitized}_u$suffix"
    }

    private fun legacyGameProfileKey(normalizedKey: String): String? {
        val m = legacySuffixRegex.matchEntire(normalizedKey) ?: return null
        val prefix = m.groupValues[1]
        return prefix.takeIf { it.isNotBlank() && it.contains('_') }
    }

    private fun profileDir(context: Context): File =
        File(context.applicationContext.filesDir, PROFILE_DIR)

    private fun defaultProfileFile(context: Context): File =
        File(profileDir(context), DEFAULT_PROFILE_FILE)

    private fun gameProfileFile(context: Context, profileKey: String): File =
        File(profileDir(context), "game_$profileKey.json")

    private data class CachedProfileEntry(
        val profile: GamepadProfile?,
        val diskMtime: Long,
        val diskLength: Long,
        val pendingAsyncWrites: Int
    )

    private val profileIoLock = Any()
    private val profileCacheLock = Any()
    private val profileCache = HashMap<String, CachedProfileEntry>()
    private val profileIoExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "GamepadProfileIO")
    }

    private fun readProfileFile(file: File, forceReload: Boolean = false): GamepadProfile? {
        val path = file.absolutePath
        synchronized(profileCacheLock) {
            val cached = profileCache[path]
            if (cached != null && cached.pendingAsyncWrites > 0) {
                return cached.profile
            }
        }
        if (!forceReload) {
            val exists = file.isFile
            val mtime = if (exists) file.lastModified() else 0L
            val len = if (exists) file.length() else 0L
            synchronized(profileCacheLock) {
                val cached = profileCache[path]
                if (cached != null) {
                    if (cached.pendingAsyncWrites > 0) return cached.profile
                    if (cached.diskMtime == mtime && cached.diskLength == len) {
                        return cached.profile
                    }
                }
            }
        }
        val parsed = synchronized(profileIoLock) {
            if (!file.isFile) return@synchronized null
            try {
                val raw = file.readText(Charsets.UTF_8)
                if (raw.isBlank()) null else GamepadProfile.fromJson(JSONObject(raw))
            } catch (_: Throwable) {
                null
            }
        }
        val finalExists = file.isFile
        val finalMtime = if (finalExists) file.lastModified() else 0L
        val finalLen = if (finalExists) file.length() else 0L
        synchronized(profileCacheLock) {
            val cur = profileCache[path]
            if (cur == null || cur.pendingAsyncWrites == 0) {
                profileCache[path] = CachedProfileEntry(parsed, finalMtime, finalLen, 0)
            }
        }
        return parsed
    }

    private fun writeProfileFileSync(file: File, profile: GamepadProfile) {
        synchronized(profileIoLock) {
            file.parentFile?.mkdirs()
            val tmp = File(file.parentFile, "${file.name}.${android.os.Process.myPid()}.${System.nanoTime()}.tmp")
            val payload = profile.toJson().toString()
            try {
                tmp.writeText(payload, Charsets.UTF_8)
                if (!tmp.renameTo(file)) file.writeText(payload, Charsets.UTF_8)
            } finally {
                if (tmp.exists()) tmp.delete()
            }
        }
    }

    private fun markCachePending(file: File, profile: GamepadProfile?) {
        val path = file.absolutePath
        synchronized(profileCacheLock) {
            val prev = profileCache[path]
            profileCache[path] = CachedProfileEntry(
                profile = profile,
                diskMtime = prev?.diskMtime ?: 0L,
                diskLength = prev?.diskLength ?: 0L,
                pendingAsyncWrites = (prev?.pendingAsyncWrites ?: 0) + 1
            )
        }
    }

    private fun completeCachePending(file: File) {
        val path = file.absolutePath
        val exists = file.isFile
        val mtime = if (exists) file.lastModified() else 0L
        val len = if (exists) file.length() else 0L
        synchronized(profileCacheLock) {
            val cur = profileCache[path] ?: return
            val remaining = (cur.pendingAsyncWrites - 1).coerceAtLeast(0)
            profileCache[path] = if (remaining == 0) {
                cur.copy(diskMtime = mtime, diskLength = len, pendingAsyncWrites = 0)
            } else {
                cur.copy(pendingAsyncWrites = remaining)
            }
        }
    }

    private fun invalidateCachePending(file: File) {
        val path = file.absolutePath
        synchronized(profileCacheLock) {
            val cur = profileCache[path] ?: return
            val remaining = (cur.pendingAsyncWrites - 1).coerceAtLeast(0)
            if (remaining == 0) {
                profileCache.remove(path)
            } else {
                profileCache[path] = cur.copy(pendingAsyncWrites = remaining)
            }
        }
    }

    private fun readGameProfileWithLegacyFallback(
        context: Context,
        key: String,
        forceReload: Boolean = false
    ): GamepadProfile? {
        val direct = readProfileFile(gameProfileFile(context, key), forceReload)
        if (direct != null) return direct
        val legacy = legacyGameProfileKey(key) ?: return null
        return readProfileFile(gameProfileFile(context, legacy), forceReload)
    }

    fun hasPerGameOverride(context: Context, profileKey: String?): Boolean {
        val key = normalizeGameProfileKey(profileKey) ?: return false
        val p = readGameProfileWithLegacyFallback(context, key)
        return p != null && p.perGameOverride
    }

    fun loadProfile(
        context: Context,
        profileKey: String? = null,
        forceReload: Boolean = false
    ): GamepadProfile {
        val key = normalizeGameProfileKey(profileKey)
        if (key != null) {
            val gameProfile = readGameProfileWithLegacyFallback(context, key, forceReload)
            if (gameProfile != null && gameProfile.perGameOverride) {
                return withVirtualAbxySwapButton(gameProfile)
            }
        }
        return withVirtualAbxySwapButton(readProfileFile(defaultProfileFile(context), forceReload) ?: GamepadProfile())
    }

    fun loadGlobalProfile(context: Context): GamepadProfile =
        withVirtualAbxySwapButton(readProfileFile(defaultProfileFile(context)) ?: GamepadProfile())

    private fun virtualAbxyLayoutFile(context: Context): File =
        File((context.applicationContext ?: context).filesDir, VIRTUAL_ABXY_LAYOUT_FILE)

    /**
     * Persisted in an atomic file in [Context.getFilesDir] instead of SharedPreferences because
     * ElfGameActivity runs in `:game` while GamepadSettingsActivity / GamepadEditorActivity run
     * in the main process.
     */
    fun loadVirtualAbxyNintendoLayout(context: Context): Boolean {
        synchronized(profileIoLock) {
            val file = virtualAbxyLayoutFile(context)
            if (!file.isFile) return false
            return try {
                file.readText(Charsets.UTF_8).trim() == "1"
            } catch (_: Throwable) {
                false
            }
        }
    }

    fun saveVirtualAbxyNintendoLayout(context: Context, enabled: Boolean) {
        synchronized(profileIoLock) {
            val file = virtualAbxyLayoutFile(context)
            file.parentFile?.mkdirs()
            val pid = android.os.Process.myPid()
            val tid = Thread.currentThread().id
            val nano = System.nanoTime()
            val tmp = File(file.parentFile, "${file.name}.$pid.$tid.$nano.tmp")
            val payload = if (enabled) "1\n" else "0\n"
            try {
                tmp.writeText(payload, Charsets.UTF_8)
                if (!tmp.renameTo(file)) {
                    file.writeText(payload, Charsets.UTF_8)
                }
            } catch (_: Throwable) {
            } finally {
                if (tmp.exists()) tmp.delete()
            }
        }
    }

    /**
     * Profiles saved before the ABXY layout toggle existed do not contain its button.
     * Migrate once (gated by [VirtualPadConfig.abxySwapMigrated]) so deliberately deleting
     * `btn_abxy_swap` in the editor is respected on subsequent loads.
     */
    fun withVirtualAbxySwapButton(profile: GamepadProfile): GamepadProfile {
        val virtual = profile.virtual
        if (virtual.abxySwapMigrated) return profile
        if (virtual.controls.isEmpty() || virtual.controls.any { it.id == VIRTUAL_SWAP_ABXY_ID }) {
            return profile.copy(virtual = virtual.copy(abxySwapMigrated = true))
        }
        val ctrlIndex = virtual.controls.indexOfFirst {
            it.kind == VirtualControlKind.BUTTON && it.action.type == ACTION_CTRL_TOGGLE
        }
        if (ctrlIndex < 0) {
            return profile.copy(virtual = virtual.copy(abxySwapMigrated = true))
        }
        val ctrl = virtual.controls[ctrlIndex]
        val usedButtonSlots = virtual.controls
            .filter { it.kind == VirtualControlKind.BUTTON }
            .map { it.slotId }
            .toSet()
        val slot = if (!usedButtonSlots.contains(VIRTUAL_SWAP_ABXY_DEFAULT_SLOT)) {
            VIRTUAL_SWAP_ABXY_DEFAULT_SLOT
        } else {
            nextFreeCustomSlotId(virtual.controls)
        }
        if (slot < 0) {
            return profile.copy(virtual = virtual.copy(abxySwapMigrated = true))
        }
        val yNorm = if (ctrl.yNorm + 0.12f > POS_Y_MAX - 0.03f) {
            (ctrl.yNorm - 0.12f).coerceAtLeast(POS_Y_MIN)
        } else {
            (ctrl.yNorm + 0.12f).coerceAtMost(POS_Y_MAX)
        }
        val button = VirtualControlSpec(
            id = VIRTUAL_SWAP_ABXY_ID,
            slotId = slot,
            kind = VirtualControlKind.BUTTON,
            label = "ABXY",
            xNorm = ctrl.xNorm,
            yNorm = yNorm,
            scale = ctrl.scale,
            opacity = ctrl.opacity,
            visible = ctrl.visible,
            shape = VirtualButtonShape.PILL,
            action = GamepadActionSpec(ACTION_EMU_CMD, EMU_TOGGLE_ABXY_SWAP)
        )
        val updated = ArrayList<VirtualControlSpec>(virtual.controls.size + 1).apply {
            addAll(virtual.controls)
            add(ctrlIndex + 1, button)
        }
        return profile.copy(virtual = virtual.copy(controls = updated, abxySwapMigrated = true))
    }

    private fun disablePerGameOverrideFileAsync(context: Context, key: String) {
        val primaryFile = gameProfileFile(context, key)
        val legacyFile = legacyGameProfileKey(key)?.let { gameProfileFile(context, it) }
        markCachePending(primaryFile, null)
        legacyFile?.let { markCachePending(it, null) }
        profileIoExecutor.execute {
            var primaryOk = false
            var legacyOk = false
            try {
                synchronized(profileIoLock) {
                    primaryOk = runCatching { !primaryFile.exists() || primaryFile.delete() }.getOrDefault(false)
                    legacyOk = legacyFile?.let { runCatching { !it.exists() || it.delete() }.getOrDefault(false) } ?: true
                }
            } finally {
                if (primaryOk) completeCachePending(primaryFile) else invalidateCachePending(primaryFile)
                legacyFile?.let {
                    if (legacyOk) completeCachePending(it) else invalidateCachePending(it)
                }
            }
        }
    }

    fun flushPendingSaves(timeoutMs: Long = 2000L) {
        runCatching {
            profileIoExecutor.submit {}.get(timeoutMs, TimeUnit.MILLISECONDS)
        }
    }

    fun saveProfileSync(
        context: Context,
        profile: GamepadProfile,
        profileKey: String? = null,
        saveAsPerGame: Boolean = false
    ): GamepadProfile {
        val saved = saveProfile(context, profile, profileKey, saveAsPerGame)
        flushPendingSaves()
        return saved
    }

    fun saveProfile(
        context: Context,
        profile: GamepadProfile,
        profileKey: String? = null,
        saveAsPerGame: Boolean = false
    ): GamepadProfile {
        val nextSeq = maxOf(System.currentTimeMillis(), profile.seq + 1L)
        val key = normalizeGameProfileKey(profileKey)
        val stamped = profile.copy(
            seq = nextSeq,
            perGameOverride = saveAsPerGame && key != null
        )
        if (saveAsPerGame && key != null) {
            val targetFile = gameProfileFile(context, key)
            val legacyFile = legacyGameProfileKey(key)?.let { gameProfileFile(context, it) }
            markCachePending(targetFile, stamped)
            legacyFile?.let { markCachePending(it, null) }
            profileIoExecutor.execute {
                var writeOk = false
                var legacyOk = false
                try {
                    writeProfileFileSync(targetFile, stamped)
                    writeOk = true
                    if (legacyFile != null) {
                        synchronized(profileIoLock) {
                            legacyOk = runCatching { !legacyFile.exists() || legacyFile.delete() }.getOrDefault(false)
                        }
                    }
                } catch (_: Throwable) {
                } finally {
                    if (writeOk) completeCachePending(targetFile) else invalidateCachePending(targetFile)
                    legacyFile?.let {
                        if (legacyOk) completeCachePending(it) else invalidateCachePending(it)
                    }
                }
            }
        } else {
            val globalStamped = stamped.copy(perGameOverride = false)
            val defaultFile = defaultProfileFile(context)
            val primaryPerGame = key?.let { gameProfileFile(context, it) }
            val legacyPerGame = key?.let { legacyGameProfileKey(it) }?.let { gameProfileFile(context, it) }
            primaryPerGame?.let { markCachePending(it, null) }
            legacyPerGame?.let { markCachePending(it, null) }
            markCachePending(defaultFile, globalStamped)
            profileIoExecutor.execute {
                var primaryOk = false
                var legacyOk = false
                var writeOk = false
                try {
                    if (primaryPerGame != null || legacyPerGame != null) {
                        synchronized(profileIoLock) {
                            primaryOk = primaryPerGame?.let {
                                runCatching { !it.exists() || it.delete() }.getOrDefault(false)
                            } ?: true
                            legacyOk = legacyPerGame?.let {
                                runCatching { !it.exists() || it.delete() }.getOrDefault(false)
                            } ?: true
                        }
                    }
                    writeProfileFileSync(defaultFile, globalStamped)
                    writeOk = true
                } catch (_: Throwable) {
                } finally {
                    primaryPerGame?.let {
                        if (primaryOk) completeCachePending(it) else invalidateCachePending(it)
                    }
                    legacyPerGame?.let {
                        if (legacyOk) completeCachePending(it) else invalidateCachePending(it)
                    }
                    if (writeOk) completeCachePending(defaultFile) else invalidateCachePending(defaultFile)
                }
            }
        }
        return stamped
    }

    fun clearPerGameOverride(context: Context, profileKey: String?) {
        val key = normalizeGameProfileKey(profileKey) ?: return
        disablePerGameOverrideFileAsync(context, key)
    }

    fun migratePerGameProfile(context: Context, fromKey: String?, toKey: String?): Boolean {
        val oldNorm = normalizeGameProfileKey(fromKey) ?: return false
        val newNorm = normalizeGameProfileKey(toKey) ?: return false
        if (oldNorm == newNorm) return true
        // Wait for any queued async profile saves so migration sees the latest disk state.
        runCatching { profileIoExecutor.submit {}.get() }
        synchronized(profileIoLock) {
            val dst = gameProfileFile(context, newNorm)
            if (dst.isFile) return true
            val directSrc = gameProfileFile(context, oldNorm)
            val legacySrc = legacyGameProfileKey(oldNorm)?.let { gameProfileFile(context, it) }
            val src = when {
                directSrc.isFile -> directSrc
                legacySrc?.isFile == true -> legacySrc
                else -> return true
            }
            dst.parentFile?.mkdirs()
            val ok = if (src.renameTo(dst)) {
                true
            } else {
                try {
                    src.copyTo(dst, overwrite = false, bufferSize = 256 * 1024)
                    src.delete()
                    true
                } catch (_: Throwable) {
                    false
                }
            }
            if (ok) {
                synchronized(profileCacheLock) {
                    profileCache.remove(src.absolutePath)
                    profileCache.remove(dst.absolutePath)
                }
            }
            return ok
        }
    }

    fun syncProfileToNative(profile: GamepadProfile) {
        applyActiveProfile(profile)
    }

    fun loadAndSyncToNative(
        context: Context,
        profileKey: String? = null,
        forceReload: Boolean = false
    ): GamepadProfile {
        val p = loadProfile(context, profileKey, forceReload)
        syncProfileToNative(p)
        return p
    }

    fun defaultPhysicalBindings(): Map<Int, GamepadActionSpec> = linkedMapOf(
        PAD_A to GamepadActionSpec(ACTION_MOUSE_BTN, VK_LBUTTON),
        PAD_B to GamepadActionSpec(ACTION_MOUSE_BTN, VK_RBUTTON),
        PAD_X to GamepadActionSpec(ACTION_VK, VK_SPACE),
        PAD_Y to GamepadActionSpec(ACTION_VK, VK_RETURN),
        PAD_LB to GamepadActionSpec(ACTION_MOUSE_WHEEL, 1),
        PAD_RB to GamepadActionSpec(ACTION_MOUSE_WHEEL, -1),
        PAD_LT to GamepadActionSpec(ACTION_VK, VK_ESCAPE),
        PAD_RT to GamepadActionSpec(ACTION_CTRL_TOGGLE, 0),
        PAD_BACK to GamepadActionSpec(ACTION_EMU_CMD, EMU_TOGGLE_CURSOR),
        PAD_START to GamepadActionSpec(ACTION_EMU_CMD, EMU_OPEN_MENU),
        PAD_GUIDE to GamepadActionSpec(ACTION_EMU_CMD, EMU_TOGGLE_VPAD),
        PAD_L3 to GamepadActionSpec(ACTION_VK, VK_SHIFT),
        PAD_R3 to GamepadActionSpec(ACTION_MOUSE_BTN, VK_MBUTTON),
        PAD_DPAD_UP to GamepadActionSpec(ACTION_NONE, 0),
        PAD_DPAD_DOWN to GamepadActionSpec(ACTION_NONE, 0),
        PAD_DPAD_LEFT to GamepadActionSpec(ACTION_NONE, 0),
        PAD_DPAD_RIGHT to GamepadActionSpec(ACTION_NONE, 0)
    )

    fun rpgPhysicalBindings(): Map<Int, GamepadActionSpec> = linkedMapOf(
        PAD_A to GamepadActionSpec(ACTION_VK, VK_RETURN),
        PAD_B to GamepadActionSpec(ACTION_VK, VK_ESCAPE),
        PAD_X to GamepadActionSpec(ACTION_VK, VK_SPACE),
        PAD_Y to GamepadActionSpec(ACTION_VK, VK_TAB),
        PAD_LB to GamepadActionSpec(ACTION_VK, VK_PRIOR),
        PAD_RB to GamepadActionSpec(ACTION_VK, VK_NEXT),
        PAD_LT to GamepadActionSpec(ACTION_MOUSE_BTN, VK_RBUTTON),
        PAD_RT to GamepadActionSpec(ACTION_CTRL_TOGGLE, 0),
        PAD_BACK to GamepadActionSpec(ACTION_EMU_CMD, EMU_TOGGLE_CURSOR),
        PAD_START to GamepadActionSpec(ACTION_EMU_CMD, EMU_OPEN_MENU),
        PAD_GUIDE to GamepadActionSpec(ACTION_EMU_CMD, EMU_TOGGLE_VPAD),
        PAD_L3 to GamepadActionSpec(ACTION_VK, VK_SHIFT),
        PAD_R3 to GamepadActionSpec(ACTION_MOUSE_BTN, VK_LBUTTON),
        PAD_DPAD_UP to GamepadActionSpec(ACTION_NONE, 0),
        PAD_DPAD_DOWN to GamepadActionSpec(ACTION_NONE, 0),
        PAD_DPAD_LEFT to GamepadActionSpec(ACTION_NONE, 0),
        PAD_DPAD_RIGHT to GamepadActionSpec(ACTION_NONE, 0)
    )

    fun presetShortName(context: Context, presetId: String): String = when (presetId) {
        PRESET_RPG_DUNGEON -> tr(context, "3D探索", "3D探索", "3D Pad")
        PRESET_EMPTY -> emptyPresetName(context)
        else -> "ADV"
    }

    fun emptyPresetName(context: Context): String = tr(context, "空布局", "空レイアウト", "Empty")

    fun displayLabel(context: Context, spec: VirtualControlSpec): String = when {
        spec.id == "stick_l" && spec.label == "鼠标" -> tr(context, "鼠标", "マウス", "Mouse")
        spec.id == "btn_l1" && spec.label == "回看↑" -> tr(context, "回看↑", "履歴↑", "Back↑")
        spec.id == "btn_r1" && spec.label == "滚轮↓" -> tr(context, "滚轮↓", "ホイール↓", "Wheel↓")
        spec.id == "btn_select" && spec.label == "光标" -> tr(context, "光标", "カーソル", "Cursor")
        spec.id == "btn_start" && spec.label == "菜单" -> tr(context, "菜单", "メニュー", "Menu")
        else -> spec.label
    }

    fun presetSwitchLosesLayout(current: VirtualPadConfig, targetPresetId: String): Boolean {
        if (current.controls.isEmpty()) return false
        val target = buildPresetControls(targetPresetId)
        if (current.controls == target) return false
        if (targetPresetId == PRESET_EMPTY) return true
        return current.controls != buildPresetControls(current.presetId)
    }

    fun buildPresetControls(presetId: String): List<VirtualControlSpec> = when (presetId) {
        PRESET_EMPTY -> emptyList()
        PRESET_RPG_DUNGEON -> listOf(
            VirtualControlSpec("dpad", 0, VirtualControlKind.DPAD, "D-PAD", 0.12f, 0.68f, 1.05f, 1.0f, true, VirtualButtonShape.SQUARE, STICK_ARROWS),
            VirtualControlSpec("stick_l", 1, VirtualControlKind.STICK, "L", 0.23f, 0.44f, 0.85f, 0.85f, false, VirtualButtonShape.CIRCLE, STICK_MOUSE),
            VirtualControlSpec("btn_l2", 2, VirtualControlKind.BUTTON, "L2", 0.07f, 0.22f, 0.90f, 1.0f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_MOUSE_BTN, VK_RBUTTON)),
            VirtualControlSpec("btn_l1", 3, VirtualControlKind.BUTTON, "L1", 0.16f, 0.22f, 0.90f, 1.0f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_MOUSE_WHEEL, 1)),
            VirtualControlSpec("btn_r1", 4, VirtualControlKind.BUTTON, "R1", 0.84f, 0.22f, 0.90f, 1.0f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_MOUSE_WHEEL, -1)),
            VirtualControlSpec("btn_r2", 5, VirtualControlKind.BUTTON, "Ctrl", 0.93f, 0.22f, 0.90f, 1.0f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_CTRL_TOGGLE, 0)),
            VirtualControlSpec(VIRTUAL_SWAP_ABXY_ID, VIRTUAL_SWAP_ABXY_DEFAULT_SLOT, VirtualControlKind.BUTTON, "ABXY", 0.93f, 0.34f, 0.90f, 1.0f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_EMU_CMD, EMU_TOGGLE_ABXY_SWAP)),
            VirtualControlSpec("btn_y", 6, VirtualControlKind.BUTTON, "Y", 0.87f, 0.48f, 0.96f, 1.0f, true, VirtualButtonShape.CIRCLE, action = GamepadActionSpec(ACTION_VK, VK_TAB)),
            VirtualControlSpec("btn_x", 7, VirtualControlKind.BUTTON, "X", 0.80f, 0.64f, 0.96f, 1.0f, true, VirtualButtonShape.CIRCLE, action = GamepadActionSpec(ACTION_VK, VK_SPACE)),
            VirtualControlSpec("btn_b", 8, VirtualControlKind.BUTTON, "B", 0.94f, 0.64f, 0.96f, 1.0f, true, VirtualButtonShape.CIRCLE, action = GamepadActionSpec(ACTION_VK, VK_ESCAPE)),
            VirtualControlSpec("btn_a", 9, VirtualControlKind.BUTTON, "A", 0.87f, 0.80f, 1.02f, 1.0f, true, VirtualButtonShape.CIRCLE, action = GamepadActionSpec(ACTION_VK, VK_RETURN)),
            VirtualControlSpec("btn_select", 10, VirtualControlKind.BUTTON, "SEL", 0.84f, 0.10f, 0.85f, 0.9f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_VK, VK_SHIFT, toggleMode = true)),
            VirtualControlSpec("btn_start", 11, VirtualControlKind.BUTTON, "MENU", 0.93f, 0.10f, 0.85f, 0.9f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_EMU_CMD, EMU_OPEN_MENU))
        )
        else -> listOf(
            VirtualControlSpec("dpad", 0, VirtualControlKind.DPAD, "D-PAD", 0.11f, 0.45f, 0.90f, 1.0f, true, VirtualButtonShape.SQUARE, STICK_ARROWS),
            VirtualControlSpec("stick_l", 1, VirtualControlKind.STICK, "鼠标", 0.13f, 0.77f, 0.96f, 1.0f, true, VirtualButtonShape.CIRCLE, STICK_MOUSE),
            VirtualControlSpec("btn_l2", 2, VirtualControlKind.BUTTON, "Esc", 0.06f, 0.22f, 0.90f, 1.0f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_VK, VK_ESCAPE)),
            VirtualControlSpec("btn_l1", 3, VirtualControlKind.BUTTON, "回看↑", 0.15f, 0.22f, 0.90f, 1.0f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_MOUSE_WHEEL, 1)),
            VirtualControlSpec("btn_r1", 4, VirtualControlKind.BUTTON, "滚轮↓", 0.85f, 0.22f, 0.90f, 1.0f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_MOUSE_WHEEL, -1)),
            VirtualControlSpec("btn_r2", 5, VirtualControlKind.BUTTON, "Ctrl", 0.94f, 0.22f, 0.90f, 1.0f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_CTRL_TOGGLE, 0)),
            VirtualControlSpec(VIRTUAL_SWAP_ABXY_ID, VIRTUAL_SWAP_ABXY_DEFAULT_SLOT, VirtualControlKind.BUTTON, "ABXY", 0.94f, 0.34f, 0.90f, 1.0f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_EMU_CMD, EMU_TOGGLE_ABXY_SWAP)),
            VirtualControlSpec("btn_y", 6, VirtualControlKind.BUTTON, "Y", 0.87f, 0.49f, 0.96f, 1.0f, true, VirtualButtonShape.CIRCLE, action = GamepadActionSpec(ACTION_VK, VK_RETURN)),
            VirtualControlSpec("btn_x", 7, VirtualControlKind.BUTTON, "X", 0.80f, 0.65f, 0.96f, 1.0f, true, VirtualButtonShape.CIRCLE, action = GamepadActionSpec(ACTION_VK, VK_SPACE)),
            VirtualControlSpec("btn_b", 8, VirtualControlKind.BUTTON, "B", 0.94f, 0.65f, 0.96f, 1.0f, true, VirtualButtonShape.CIRCLE, action = GamepadActionSpec(ACTION_MOUSE_BTN, VK_RBUTTON)),
            VirtualControlSpec("btn_a", 9, VirtualControlKind.BUTTON, "A", 0.87f, 0.81f, 1.02f, 1.0f, true, VirtualButtonShape.CIRCLE, action = GamepadActionSpec(ACTION_MOUSE_BTN, VK_LBUTTON)),
            VirtualControlSpec("btn_select", 10, VirtualControlKind.BUTTON, "光标", 0.85f, 0.10f, 0.85f, 0.9f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_EMU_CMD, EMU_TOGGLE_CURSOR)),
            VirtualControlSpec("btn_start", 11, VirtualControlKind.BUTTON, "菜单", 0.94f, 0.10f, 0.85f, 0.9f, true, VirtualButtonShape.PILL, action = GamepadActionSpec(ACTION_EMU_CMD, EMU_OPEN_MENU))
        )
    }

    fun nextFreeCustomSlotId(controls: List<VirtualControlSpec>): Int {
        val used = controls.filter { it.kind == VirtualControlKind.BUTTON }.map { it.slotId }.toSet()
        for (id in 0 until MAX_VPAD_SLOTS) if (!used.contains(id)) return id
        return -1
    }

    fun nextCustomButtonLabel(controls: List<VirtualControlSpec>): String {
        val used = controls.map { it.label }.toSet()
        var n = 1
        while (used.contains("K$n")) n++
        return "K$n"
    }

    fun nextSpawnPosition(controls: List<VirtualControlSpec>): Pair<Float, Float> {
        val minDist = 0.06f
        val step = 0.08f
        for (ring in 0..4) {
            for (dy in -ring..ring) {
                for (dx in -ring..ring) {
                    if (maxOf(abs(dx), abs(dy)) != ring) continue
                    val x = (0.5f + dx * step).coerceIn(POS_X_MIN, POS_X_MAX)
                    val y = (0.5f + dy * step).coerceIn(POS_Y_MIN, POS_Y_MAX)
                    val free = controls.none { abs(it.xNorm - x) < minDist && abs(it.yNorm - y) < minDist }
                    if (free) return x to y
                }
            }
        }
        return 0.5f to 0.5f
    }

    fun buildKeyActionCatalog(): List<Pair<String, List<KeyActionEntry>>> {
        val common = listOf(
            KeyActionEntry("鼠标左键", "左クリック", "Left Click", "左键", GamepadActionSpec(ACTION_MOUSE_BTN, VK_LBUTTON)),
            KeyActionEntry("鼠标右键", "右クリック", "Right Click", "右键", GamepadActionSpec(ACTION_MOUSE_BTN, VK_RBUTTON)),
            KeyActionEntry("鼠标中键", "中クリック", "Middle Click", "中键", GamepadActionSpec(ACTION_MOUSE_BTN, VK_MBUTTON)),
            KeyActionEntry("滚轮向上", "ホイール上", "Wheel Up", "滚轮↑", GamepadActionSpec(ACTION_MOUSE_WHEEL, 1)),
            KeyActionEntry("滚轮向下", "ホイール下", "Wheel Down", "滚轮↓", GamepadActionSpec(ACTION_MOUSE_WHEEL, -1)),
            KeyActionEntry("Ctrl 快进", "Ctrl 早送り", "Ctrl Skip", "Ctrl", GamepadActionSpec(ACTION_CTRL_TOGGLE, 0)),
            KeyActionEntry("按住 Ctrl", "Ctrl ホールド", "Hold Ctrl", "Ctrl", GamepadActionSpec(ACTION_VK, VK_CONTROL)),
            KeyActionEntry("Enter", "Enter", "Enter", "Enter", GamepadActionSpec(ACTION_VK, VK_RETURN)),
            KeyActionEntry("Esc", "Esc", "Esc", "Esc", GamepadActionSpec(ACTION_VK, VK_ESCAPE)),
            KeyActionEntry("Space", "Space", "Space", "Space", GamepadActionSpec(ACTION_VK, VK_SPACE)),
            KeyActionEntry("Shift", "Shift", "Shift", "Shift", GamepadActionSpec(ACTION_VK, VK_SHIFT)),
            KeyActionEntry("Tab", "Tab", "Tab", "Tab", GamepadActionSpec(ACTION_VK, VK_TAB)),
            KeyActionEntry("Alt", "Alt", "Alt", "Alt", GamepadActionSpec(ACTION_VK, VK_MENU)),
            KeyActionEntry("Backspace", "Backspace", "Backspace", "Bksp", GamepadActionSpec(ACTION_VK, VK_BACK))
        )
        val nav = listOf(
            KeyActionEntry("方向 ↑", "上 ↑", "Up ↑", "↑", GamepadActionSpec(ACTION_VK, VK_UP)),
            KeyActionEntry("方向 ↓", "下 ↓", "Down ↓", "↓", GamepadActionSpec(ACTION_VK, VK_DOWN)),
            KeyActionEntry("方向 ←", "左 ←", "Left ←", "←", GamepadActionSpec(ACTION_VK, VK_LEFT)),
            KeyActionEntry("方向 →", "右 →", "Right →", "→", GamepadActionSpec(ACTION_VK, VK_RIGHT)),
            KeyActionEntry("PgUp", "PgUp", "PgUp", "PgUp", GamepadActionSpec(ACTION_VK, VK_PRIOR)),
            KeyActionEntry("PgDn", "PgDn", "PgDn", "PgDn", GamepadActionSpec(ACTION_VK, VK_NEXT)),
            KeyActionEntry("Home", "Home", "Home", "Home", GamepadActionSpec(ACTION_VK, VK_HOME)),
            KeyActionEntry("End", "End", "End", "End", GamepadActionSpec(ACTION_VK, VK_END)),
            KeyActionEntry("Insert", "Insert", "Insert", "Ins", GamepadActionSpec(ACTION_VK, VK_INSERT)),
            KeyActionEntry("Delete", "Delete", "Delete", "Del", GamepadActionSpec(ACTION_VK, VK_DELETE))
        )
        val fkeys = (1..12).map { n -> KeyActionEntry("F$n", "F$n", "F$n", "F$n", GamepadActionSpec(ACTION_VK, 0x6F + n)) }
        val lettersAndNums = ArrayList<KeyActionEntry>().apply {
            for (c in 'A'..'Z') add(KeyActionEntry(c.toString(), c.toString(), c.toString(), c.toString(), GamepadActionSpec(ACTION_VK, c.code)))
            for (d in '0'..'9') add(KeyActionEntry(d.toString(), d.toString(), d.toString(), d.toString(), GamepadActionSpec(ACTION_VK, d.code)))
        }
        val emuAndCombos = listOf(
            KeyActionEntry("显隐虚拟键", "仮想パッド切替", "Toggle Pad", "手柄", GamepadActionSpec(ACTION_EMU_CMD, EMU_TOGGLE_VPAD)),
            KeyActionEntry("打开菜单", "メニュー", "Menu", "菜单", GamepadActionSpec(ACTION_EMU_CMD, EMU_OPEN_MENU)),
            KeyActionEntry("切换光标", "カーソル切替", "Cursor", "光标", GamepadActionSpec(ACTION_EMU_CMD, EMU_TOGGLE_CURSOR)),
            KeyActionEntry("切换 ABXY / BAYX", "ABXY / BAYX 切替", "Toggle ABXY / BAYX", "ABXY", GamepadActionSpec(ACTION_EMU_CMD, EMU_TOGGLE_ABXY_SWAP)),
            KeyActionEntry("Ctrl+S", "Ctrl+S", "Ctrl+S", "C+S", GamepadActionSpec(ACTION_COMBO, 'S'.code, VK_CONTROL)),
            KeyActionEntry("Ctrl+L", "Ctrl+L", "Ctrl+L", "C+L", GamepadActionSpec(ACTION_COMBO, 'L'.code, VK_CONTROL)),
            KeyActionEntry("无", "なし", "None", "无", GamepadActionSpec(ACTION_NONE, 0))
        )
        return listOf("常用" to common, "方向" to nav, "F1-F12" to fkeys, "字母数字" to lettersAndNums, "高级" to emuAndCombos)
    }

    fun formatActionLabel(context: Context, spec: GamepadActionSpec): String {
        val base = when (spec.type) {
            ACTION_NONE -> tr(context, "未设", "なし", "None")
            ACTION_MOUSE_BTN -> when (spec.code) {
                VK_RBUTTON -> tr(context, "右键", "右クリック", "RClick")
                VK_MBUTTON -> tr(context, "中键", "中クリック", "MClick")
                else -> tr(context, "左键", "左クリック", "LClick")
            }
            ACTION_MOUSE_WHEEL -> if (spec.code >= 0) tr(context, "滚轮↑", "ホイール上", "Wheel↑") else tr(context, "滚轮↓", "ホイール下", "Wheel↓")
            ACTION_CTRL_TOGGLE -> tr(context, "Ctrl快进", "Ctrl早送り", "CtrlSkip")
            ACTION_JOYPAD_BTN -> "Joy#${spec.code}"
            ACTION_COMBO -> "${vkName(spec.code2)}+${vkName(spec.code)}"
            ACTION_EMU_CMD -> when (spec.code) {
                EMU_TOGGLE_VPAD -> tr(context, "显隐手柄", "パッド切替", "TogglePad")
                EMU_OPEN_MENU -> tr(context, "菜单", "メニュー", "Menu")
                EMU_TOGGLE_CURSOR -> tr(context, "光标", "カーソル", "Cursor")
                EMU_SCREENSHOT -> tr(context, "截图", "スクショ", "Shot")
                EMU_OPEN_EDITOR -> tr(context, "编辑", "編集", "Editor")
                EMU_TOGGLE_ABXY_SWAP -> tr(context, "切换 ABXY", "ABXY 切替", "ABXY Swap")
                else -> "Emu#${spec.code}"
            }
            ACTION_VK -> vkName(spec.code)
            else -> "?"
        }
        return if (spec.toggleMode && spec.type in listOf(ACTION_VK, ACTION_MOUSE_BTN, ACTION_COMBO)) {
            "$base·${tr(context, "锁", "固定", "Lock")}"
        } else base
    }

    fun vkName(vk: Int): String = when (vk) {
        VK_LBUTTON -> "LClick"
        VK_RBUTTON -> "RClick"
        VK_MBUTTON -> "MClick"
        VK_BACK -> "Bksp"
        VK_TAB -> "Tab"
        VK_RETURN -> "Enter"
        VK_SHIFT -> "Shift"
        VK_CONTROL -> "Ctrl"
        VK_MENU -> "Alt"
        VK_ESCAPE -> "Esc"
        VK_SPACE -> "Space"
        VK_PRIOR -> "PgUp"
        VK_NEXT -> "PgDn"
        VK_END -> "End"
        VK_HOME -> "Home"
        VK_LEFT -> "←"
        VK_UP -> "↑"
        VK_RIGHT -> "→"
        VK_DOWN -> "↓"
        VK_INSERT -> "Ins"
        VK_DELETE -> "Del"
        in '0'.code..'9'.code -> vk.toChar().toString()
        in 'A'.code..'Z'.code -> vk.toChar().toString()
        in 0x70..0x7B -> "F${vk - 0x6F}"
        else -> String.format(Locale.US, "0x%02X", vk)
    }

    fun stickModeLabel(context: Context, mode: Int): String = when (mode) {
        STICK_MOUSE -> tr(context, "鼠标", "マウス", "Mouse")
        STICK_ARROWS -> tr(context, "方向键", "方向キー", "Arrows")
        STICK_WASD -> "WASD"
        STICK_WHEEL -> tr(context, "滚轮", "ホイール", "Wheel")
        STICK_JOYPAD -> tr(context, "摇杆", "スティック", "Joypad")
        else -> tr(context, "关闭", "OFF", "OFF")
    }

    fun nextButtonShape(current: VirtualButtonShape): VirtualButtonShape = when (current) {
        VirtualButtonShape.CIRCLE -> VirtualButtonShape.PILL
        VirtualButtonShape.PILL -> VirtualButtonShape.SQUARE
        VirtualButtonShape.SQUARE -> VirtualButtonShape.CIRCLE
    }

    fun shapeLabel(context: Context, shape: VirtualButtonShape): String = when (shape) {
        VirtualButtonShape.CIRCLE -> tr(context, "圆", "丸", "Circle")
        VirtualButtonShape.PILL -> tr(context, "条", "ピル", "Pill")
        VirtualButtonShape.SQUARE -> tr(context, "方", "四角", "Square")
    }

    fun physicalSlotName(@Suppress("UNUSED_PARAMETER") context: Context, slot: Int): String = when (slot) {
        PAD_A -> "A"
        PAD_B -> "B"
        PAD_X -> "X"
        PAD_Y -> "Y"
        PAD_LB -> "LB / L1"
        PAD_RB -> "RB / R1"
        PAD_LT -> "LT / L2"
        PAD_RT -> "RT / R2"
        PAD_BACK -> "Select"
        PAD_START -> "Start"
        PAD_GUIDE -> "Home"
        PAD_L3 -> "L3"
        PAD_R3 -> "R3"
        PAD_DPAD_UP -> "↑"
        PAD_DPAD_DOWN -> "↓"
        PAD_DPAD_LEFT -> "←"
        PAD_DPAD_RIGHT -> "→"
        else -> "#$slot"
    }

    private data class DeviceCaps(
        val isGamepad: Boolean,
        val useZ: Boolean,
        val useRz: Boolean
    )

    private val NON_GAMEPAD_CAPS = DeviceCaps(isGamepad = false, useZ = false, useRz = false)
    private val deviceCapsCache = ConcurrentHashMap<Int, DeviceCaps>()

    fun invalidateDeviceCaps(deviceId: Int) {
        deviceCapsCache.remove(deviceId)
    }

    private fun getOrComputeDeviceCaps(deviceId: Int, evDevice: InputDevice? = null): DeviceCaps {
        if (deviceId < 0) return NON_GAMEPAD_CAPS
        deviceCapsCache[deviceId]?.let { return it }
        val dev = evDevice ?: InputDevice.getDevice(deviceId) ?: return NON_GAMEPAD_CAPS
        val isGamepad = if (dev.isVirtual) {
            false
        } else {
            val src = dev.sources
            val hasPadSrc = (src and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
                (src and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
            if (!hasPadSrc) {
                false
            } else {
                val name = dev.name.orEmpty().lowercase(Locale.ROOT)
                !(name.contains("accelerometer") || name.contains("sensor") || name.contains("fingerprint") || name.contains("gpio"))
            }
        }
        val caps = if (!isGamepad) {
            NON_GAMEPAD_CAPS
        } else {
            val hasZ = dev.getMotionRange(MotionEvent.AXIS_Z, InputDevice.SOURCE_JOYSTICK) != null
            val hasRx = dev.getMotionRange(MotionEvent.AXIS_RX, InputDevice.SOURCE_JOYSTICK) != null
            val hasRz = dev.getMotionRange(MotionEvent.AXIS_RZ, InputDevice.SOURCE_JOYSTICK) != null
            val hasRy = dev.getMotionRange(MotionEvent.AXIS_RY, InputDevice.SOURCE_JOYSTICK) != null
            DeviceCaps(isGamepad = true, useZ = hasZ || !hasRx, useRz = hasRz || !hasRy)
        }
        if (deviceCapsCache.size >= 64) {
            deviceCapsCache.clear()
        }
        deviceCapsCache[deviceId] = caps
        return caps
    }

    fun isPhysicalGamepadDevice(deviceId: Int): Boolean =
        getOrComputeDeviceCaps(deviceId).isGamepad

    fun isGamepadKeyEvent(event: KeyEvent): Boolean {
        val code = event.keyCode
        val isPadKey = KeyEvent.isGamepadButton(code) ||
            code == KeyEvent.KEYCODE_DPAD_UP || code == KeyEvent.KEYCODE_DPAD_DOWN ||
            code == KeyEvent.KEYCODE_DPAD_LEFT || code == KeyEvent.KEYCODE_DPAD_RIGHT ||
            code == KeyEvent.KEYCODE_DPAD_CENTER
        val fromPadSrc = (event.source and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
            (event.source and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
        return if (fromPadSrc || isPadKey) isPhysicalGamepadDevice(event.deviceId) || KeyEvent.isGamepadButton(code) else false
    }

    fun queryConnectedControllers(context: Context): List<ConnectedControllerInfo> {
        val out = ArrayList<ConnectedControllerInfo>()
        try {
            val im = context.getSystemService(Context.INPUT_SERVICE) as? InputManager ?: return out
            for (id in im.inputDeviceIds) {
                if (!isPhysicalGamepadDevice(id)) continue
                val dev = InputDevice.getDevice(id) ?: continue
                out.add(ConnectedControllerInfo(id, dev.name ?: "Game Controller", dev.vendorId, dev.productId, dev.descriptor ?: ""))
            }
        } catch (_: Throwable) {
        }
        return out
    }

    fun androidKeyCodeToPadSlot(keyCode: Int): Int? = when (keyCode) {
        KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_1, KeyEvent.KEYCODE_DPAD_CENTER -> PAD_A
        KeyEvent.KEYCODE_BUTTON_B, KeyEvent.KEYCODE_BUTTON_2 -> PAD_B
        KeyEvent.KEYCODE_BUTTON_X, KeyEvent.KEYCODE_BUTTON_3 -> PAD_X
        KeyEvent.KEYCODE_BUTTON_Y, KeyEvent.KEYCODE_BUTTON_4 -> PAD_Y
        KeyEvent.KEYCODE_BUTTON_L1, KeyEvent.KEYCODE_BUTTON_5 -> PAD_LB
        KeyEvent.KEYCODE_BUTTON_R1, KeyEvent.KEYCODE_BUTTON_6 -> PAD_RB
        KeyEvent.KEYCODE_BUTTON_L2, KeyEvent.KEYCODE_BUTTON_7 -> PAD_LT
        KeyEvent.KEYCODE_BUTTON_R2, KeyEvent.KEYCODE_BUTTON_8 -> PAD_RT
        KeyEvent.KEYCODE_BUTTON_SELECT, KeyEvent.KEYCODE_BUTTON_9 -> PAD_BACK
        KeyEvent.KEYCODE_BUTTON_START, KeyEvent.KEYCODE_BUTTON_10 -> PAD_START
        KeyEvent.KEYCODE_BUTTON_MODE -> PAD_GUIDE
        KeyEvent.KEYCODE_BUTTON_THUMBL, KeyEvent.KEYCODE_BUTTON_11 -> PAD_L3
        KeyEvent.KEYCODE_BUTTON_THUMBR, KeyEvent.KEYCODE_BUTTON_12 -> PAD_R3
        KeyEvent.KEYCODE_DPAD_UP -> PAD_DPAD_UP
        KeyEvent.KEYCODE_DPAD_DOWN -> PAD_DPAD_DOWN
        KeyEvent.KEYCODE_DPAD_LEFT -> PAD_DPAD_LEFT
        KeyEvent.KEYCODE_DPAD_RIGHT -> PAD_DPAD_RIGHT
        else -> null
    }

    fun extractMotionAxes(ev: MotionEvent): FloatArray? {
        if ((ev.source and InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK) return null
        if (ev.action != MotionEvent.ACTION_MOVE) return null
        val caps = getOrComputeDeviceCaps(ev.deviceId, ev.device)
        if (!caps.isGamepad) return null
        val out = motionAxesScratch
        out[0] = ev.getAxisValue(MotionEvent.AXIS_X)
        out[1] = ev.getAxisValue(MotionEvent.AXIS_Y)
        out[2] = if (caps.useZ) ev.getAxisValue(MotionEvent.AXIS_Z) else ev.getAxisValue(MotionEvent.AXIS_RX)
        out[3] = if (caps.useRz) ev.getAxisValue(MotionEvent.AXIS_RZ) else ev.getAxisValue(MotionEvent.AXIS_RY)
        out[4] = maxOf(ev.getAxisValue(MotionEvent.AXIS_LTRIGGER), ev.getAxisValue(MotionEvent.AXIS_BRAKE))
        out[5] = maxOf(ev.getAxisValue(MotionEvent.AXIS_RTRIGGER), ev.getAxisValue(MotionEvent.AXIS_GAS))
        out[6] = ev.getAxisValue(MotionEvent.AXIS_HAT_X)
        out[7] = ev.getAxisValue(MotionEvent.AXIS_HAT_Y)
        return out
    }
}
