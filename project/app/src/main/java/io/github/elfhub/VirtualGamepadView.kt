package io.github.elfhub

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.DashPathEffect
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Typeface
import android.util.SparseArray
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import android.widget.Toast
import kotlin.math.abs
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sqrt

class VirtualGamepadView(context: Context) : View(context) {

    companion object {
        private val DPAD_LABELS = arrayOf("◀", "▶", "▲", "▼")
        private const val STICK_VISUAL_EPS = 0.004f
        private const val INITIAL_POINTER_CAPACITY = 16
    }

    interface Listener {
        fun onControlTappedInEditor(control: VirtualControlSpec)
        fun onControlMovedInEditor(control: VirtualControlSpec)
        fun onSelectionClearedInEditor() {}
        fun onControlDragChangedInEditor(dragging: Boolean) {}
    }

    private data class ControlGeometry(
        val spec: VirtualControlSpec,
        val cx: Float,
        val cy: Float,
        val halfW: Float,
        val halfH: Float,
        val radius: Float,
        val displayLabel: String
    ) {
        fun contains(x: Float, y: Float): Boolean {
            return if (spec.kind == VirtualControlKind.BUTTON && spec.shape != VirtualButtonShape.CIRCLE) {
                val pad = radius * 0.14f
                x >= cx - halfW - pad && x <= cx + halfW + pad &&
                    y >= cy - halfH - pad && y <= cy + halfH + pad
            } else {
                val dx = x - cx
                val dy = y - cy
                val hitR = radius * 1.18f
                dx * dx + dy * dy <= hitR * hitR
            }
        }
    }

    private class ActiveTouch {
        var controlId: String = ""
        var kind: VirtualControlKind = VirtualControlKind.BUTTON
        var startX: Float = 0f
        var startY: Float = 0f
        var origXNorm: Float = 0f
        var origYNorm: Float = 0f
        var dragging: Boolean = false

        fun set(
            controlId: String,
            kind: VirtualControlKind,
            startX: Float,
            startY: Float,
            origXNorm: Float,
            origYNorm: Float
        ): ActiveTouch {
            this.controlId = controlId
            this.kind = kind
            this.startX = startX
            this.startY = startY
            this.origXNorm = origXNorm
            this.origYNorm = origYNorm
            this.dragging = false
            return this
        }
    }

    private class StickState {
        var x: Float = 0f
        var y: Float = 0f
        var drawnX: Float = 0f
        var drawnY: Float = 0f
        var active: Boolean = false

        fun reset() {
            x = 0f
            y = 0f
            drawnX = 0f
            drawnY = 0f
            active = false
        }
    }

    var listener: Listener? = null

    /**
     * Resolves the view (the SDL surface) that should receive touches which do not hit any
     * control while this overlay already owns the gesture. Without this, once a finger holds a
     * virtual control every additional finger is captured by this full-screen overlay and the
     * game never sees it.
     */
    var passthroughTargetProvider: (() -> View?)? = null

    private var passthroughCount = 0
    private var passthroughPids = IntArray(INITIAL_POINTER_CAPACITY)
    private var passthroughLastX = FloatArray(INITIAL_POINTER_CAPACITY)
    private var passthroughLastY = FloatArray(INITIAL_POINTER_CAPACITY)
    private var passthroughHasPos = BooleanArray(INITIAL_POINTER_CAPACITY)
    private var passthroughDownTime = 0L
    private var lastPassthroughDeviceId = 0
    private var lastPassthroughSource = android.view.InputDevice.SOURCE_TOUCHSCREEN
    private val tmpLoc = IntArray(2)
    private var scratchPointerIndices = IntArray(INITIAL_POINTER_CAPACITY)
    private var scratchPointerProps = Array(INITIAL_POINTER_CAPACITY) { MotionEvent.PointerProperties() }
    private var scratchPointerCoords = Array(INITIAL_POINTER_CAPACITY) { MotionEvent.PointerCoords() }

    private var profile: GamepadProfile = GamepadProfile()
    private var editMode: Boolean = false
    private var selectedControlId: String? = null
    private var ctrlToggleLatched: Boolean = false
    private var hiddenByMovie: Boolean = false
    private var editorAccentColor: Int = 0xFFA9B6FF.toInt()

    private val cachedGeometries = ArrayList<ControlGeometry>()
    private var geometriesDirty: Boolean = true
    private var lastGeomWidth: Int = 0
    private var lastGeomHeight: Int = 0

    fun setEditorAccentColor(color: Int) {
        editorAccentColor = color
        invalidate()
    }

    private val activeTouches = SparseArray<ActiveTouch>()
    private val activeTouchPool = ArrayList<ActiveTouch>(8)
    private var editorPointerId: Int = MotionEvent.INVALID_POINTER_ID
    private val pressedButtonIds = HashSet<String>()
    private val buttonPointerCounts = HashMap<String, Int>()
    private val toggledLatchedIds = HashSet<String>()
    private val stickStates = HashMap<String, StickState>(4)
    private val stickStateList = ArrayList<StickState>(4)
    private val dpadDirs = BooleanArray(4) // L, R, U, D
    private val tmpDpadDirs = BooleanArray(4)
    private var abxySwapped: Boolean = GamepadBridge.loadVirtualAbxyNintendoLayout(context)

    private val density = resources.displayMetrics.density
    private fun dp(v: Float): Float = v * density

    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val strokePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dp(1.4f)
    }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.WHITE
        typeface = Typeface.DEFAULT_BOLD
        textAlign = Paint.Align.CENTER
    }
    private val subTextPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xCCFFFFFF.toInt()
        textAlign = Paint.Align.CENTER
    }
    private val editorDashPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dp(1.5f)
        pathEffect = DashPathEffect(floatArrayOf(dp(5f), dp(4f)), 0f)
    }
    private val gridPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dp(0.8f)
        color = 0x26FFFFFF
    }
    private val tmpRect = RectF()
    private val tmpPath = Path()
    private val tmpFontMetrics = Paint.FontMetrics()

    init {
        isClickable = false
        isFocusable = false
    }

    private fun obtainActiveTouch(
        controlId: String,
        kind: VirtualControlKind,
        startX: Float,
        startY: Float,
        origXNorm: Float,
        origYNorm: Float
    ): ActiveTouch {
        val touch = if (activeTouchPool.isNotEmpty()) {
            activeTouchPool.removeAt(activeTouchPool.size - 1)
        } else {
            ActiveTouch()
        }
        return touch.set(controlId, kind, startX, startY, origXNorm, origYNorm)
    }

    private fun recycleActiveTouch(touch: ActiveTouch) {
        touch.controlId = ""
        touch.dragging = false
        if (activeTouchPool.size < 16) {
            activeTouchPool.add(touch)
        }
    }

    private fun clearActiveTouches() {
        for (i in 0 until activeTouches.size()) {
            recycleActiveTouch(activeTouches.valueAt(i))
        }
        activeTouches.clear()
    }

    private fun obtainStickState(id: String): StickState {
        var st = stickStates[id]
        if (st == null) {
            st = StickState()
            stickStates[id] = st
            stickStateList.add(st)
        }
        return st
    }

    private fun ensurePointerScratch(needed: Int) {
        if (needed <= scratchPointerProps.size) return
        var newCap = scratchPointerProps.size * 2
        while (newCap < needed) newCap *= 2
        scratchPointerIndices = IntArray(newCap)
        val oldProps = scratchPointerProps
        val oldCoords = scratchPointerCoords
        scratchPointerProps = Array(newCap) { idx ->
            if (idx < oldProps.size) oldProps[idx] else MotionEvent.PointerProperties()
        }
        scratchPointerCoords = Array(newCap) { idx ->
            if (idx < oldCoords.size) oldCoords[idx] else MotionEvent.PointerCoords()
        }
    }

    private fun passthroughIndexOf(pid: Int): Int {
        for (i in 0 until passthroughCount) {
            if (passthroughPids[i] == pid) return i
        }
        return -1
    }

    private fun addPassthroughPid(pid: Int) {
        if (passthroughIndexOf(pid) >= 0) return
        if (passthroughCount == passthroughPids.size) {
            val newCap = passthroughPids.size * 2
            passthroughPids = passthroughPids.copyOf(newCap)
            passthroughLastX = passthroughLastX.copyOf(newCap)
            passthroughLastY = passthroughLastY.copyOf(newCap)
            passthroughHasPos = passthroughHasPos.copyOf(newCap)
        }
        val idx = passthroughCount++
        passthroughPids[idx] = pid
        passthroughLastX[idx] = 0f
        passthroughLastY[idx] = 0f
        passthroughHasPos[idx] = false
    }

    private fun removePassthroughPid(pid: Int) {
        val idx = passthroughIndexOf(pid)
        if (idx < 0) return
        val last = --passthroughCount
        for (i in idx until last) {
            passthroughPids[i] = passthroughPids[i + 1]
            passthroughLastX[i] = passthroughLastX[i + 1]
            passthroughLastY[i] = passthroughLastY[i + 1]
            passthroughHasPos[i] = passthroughHasPos[i + 1]
        }
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        reloadAbxyLayout()
    }

    fun reloadAbxyLayout() {
        val next = GamepadBridge.loadVirtualAbxyNintendoLayout(context)
        if (abxySwapped != next) {
            abxySwapped = next
            geometriesDirty = true
            invalidate()
        }
    }

    fun isAbxySwapped(): Boolean = abxySwapped

    /** Toggle between Xbox (ABXY) and Nintendo (BAYX) face-button layouts. */
    fun toggleAbxySwap() {
        releaseAllInputs()
        abxySwapped = !abxySwapped
        GamepadBridge.saveVirtualAbxyNintendoLayout(context, abxySwapped)
        geometriesDirty = true
        invalidate()
        Toast.makeText(
            context,
            GamepadBridge.tr(
                context,
                if (abxySwapped) "按键布局：任天堂（BAYX）" else "按键布局：Xbox（ABXY）",
                if (abxySwapped) "ボタン配置：任天堂（BAYX）" else "ボタン配置：Xbox（ABXY）",
                if (abxySwapped) "Button layout: Nintendo (BAYX)" else "Button layout: Xbox (ABXY)"
            ),
            Toast.LENGTH_SHORT
        ).show()
    }

    private fun pairedFaceButtonId(id: String): String? = when (id) {
        "btn_a" -> "btn_b"
        "btn_b" -> "btn_a"
        "btn_x" -> "btn_y"
        "btn_y" -> "btn_x"
        else -> null
    }

    private fun pairedFaceControl(spec: VirtualControlSpec): VirtualControlSpec? {
        if (!abxySwapped || spec.kind != VirtualControlKind.BUTTON || !spec.visible) return null
        val pairedId = pairedFaceButtonId(spec.id) ?: return null
        return profile.virtual.controls.firstOrNull {
            it.id == pairedId && it.kind == VirtualControlKind.BUTTON && it.visible
        }
    }

    internal fun effectiveActionFor(spec: VirtualControlSpec): GamepadActionSpec =
        pairedFaceControl(spec)?.action ?: spec.action

    internal fun resolveDisplayLabel(spec: VirtualControlSpec): String {
        if (spec.id == GamepadBridge.VIRTUAL_SWAP_ABXY_ID) {
            return if (abxySwapped) "BAYX" else "ABXY"
        }
        val shownSpec = pairedFaceControl(spec) ?: spec
        return GamepadBridge.displayLabel(context, shownSpec)
    }

    fun setProfile(newProfile: GamepadProfile) {
        releaseAllInputs()
        abxySwapped = GamepadBridge.loadVirtualAbxyNintendoLayout(context)
        profile = newProfile
        geometriesDirty = true
        updateVisibilityState()
        invalidate()
    }

    fun getProfile(): GamepadProfile = profile

    fun setEditMode(enabled: Boolean, selectedId: String? = selectedControlId) {
        if (editMode == enabled && selectedControlId == selectedId) return
        releaseAllInputs()
        editMode = enabled
        selectedControlId = if (enabled) selectedId else null
        geometriesDirty = true
        updateVisibilityState()
        invalidate()
    }

    fun isLayoutEditMode(): Boolean = editMode

    fun setSelectedControlId(id: String?) {
        selectedControlId = id
        invalidate()
    }

    fun setCtrlToggleLatched(latched: Boolean) {
        if (ctrlToggleLatched != latched) {
            ctrlToggleLatched = latched
            invalidate()
        }
    }

    fun setHiddenByMovie(hidden: Boolean) {
        if (hiddenByMovie != hidden) {
            hiddenByMovie = hidden
            if (hidden && !editMode) {
                releaseAllInputs()
            }
            updateVisibilityState()
        }
    }

    internal fun resumeVisibilityState(): String =
        "visible=$visibility enabled=${profile.virtual.enabled} " +
            "movie=$hiddenByMovie edit=$editMode " +
            "controls=${profile.virtual.controls.size}"

    private fun updateVisibilityState() {
        val shouldShow = editMode ||
            (profile.virtual.enabled && !hiddenByMovie)
        visibility = if (shouldShow) VISIBLE else GONE
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        geometriesDirty = true
        if (w > 0 && h > 0) {
            getGeometries()
        }
    }

    override fun onDetachedFromWindow() {
        releaseAllInputs()
        super.onDetachedFromWindow()
    }

    fun releaseAllInputs(notifyNative: Boolean = true, clearToggleLatches: Boolean = true) {
        editorPointerId = MotionEvent.INVALID_POINTER_ID
        clearActiveTouches()
        cancelPassthrough()
        pressedButtonIds.clear()
        buttonPointerCounts.clear()
        if (clearToggleLatches) {
            // Native reset clears toggle latches too; keep UI state in sync.
            toggledLatchedIds.clear()
        }
        for (i in 0 until stickStateList.size) {
            stickStateList[i].reset()
        }
        dpadDirs.fill(false)
        if (notifyNative && ElfEngineBridge.isEngineReady()) {
            try {
                GamepadBridge.nativeClearVirtualInputs(clearToggleLatches = clearToggleLatches)
            } catch (_: Throwable) {
            }
        }
        invalidate()
    }

    private fun getGeometries(): List<ControlGeometry> {
        val w = width
        val h = height
        if (!geometriesDirty && w == lastGeomWidth && h == lastGeomHeight) {
            return cachedGeometries
        }
        lastGeomWidth = w
        lastGeomHeight = h
        geometriesDirty = false
        cachedGeometries.clear()
        if (w <= 0 || h <= 0) return cachedGeometries

        val wf = w.toFloat()
        val hf = h.toFloat()
        val shortEdge = min(wf, hf)
        val globalScale = profile.virtual.globalScalePct / 100f
        val controls = profile.virtual.controls
        cachedGeometries.ensureCapacity(controls.size)
        for (i in 0 until controls.size) {
            val spec = controls[i]
            if (!spec.visible && !editMode) continue
            val s = spec.scale * globalScale
            val baseRadius = when (spec.kind) {
                VirtualControlKind.DPAD -> (shortEdge * 0.145f).coerceIn(dp(18f), dp(74f))
                VirtualControlKind.STICK -> (shortEdge * 0.140f).coerceIn(dp(18f), dp(70f))
                VirtualControlKind.BUTTON -> when (spec.shape) {
                    VirtualButtonShape.CIRCLE -> (shortEdge * 0.068f).coerceIn(dp(10f), dp(36f))
                    VirtualButtonShape.PILL -> (shortEdge * 0.044f).coerceIn(dp(7f), dp(24f))
                    VirtualButtonShape.SQUARE -> (shortEdge * 0.062f).coerceIn(dp(10f), dp(34f))
                }
            }
            val r = baseRadius * s
            val hw = if (spec.kind == VirtualControlKind.BUTTON && spec.shape == VirtualButtonShape.PILL) {
                r * 1.75f
            } else {
                r
            }
            val hh = r
            val cx = (spec.xNorm * wf).coerceIn(hw + dp(4f), (wf - hw - dp(4f)).coerceAtLeast(hw))
            val cy = (spec.yNorm * hf).coerceIn(hh + dp(4f), (hf - hh - dp(4f)).coerceAtLeast(hh))
            val label = when (spec.kind) {
                VirtualControlKind.BUTTON -> resolveDisplayLabel(spec).ifBlank { "?" }
                VirtualControlKind.STICK -> GamepadBridge.displayLabel(context, spec)
                VirtualControlKind.DPAD -> ""
            }
            cachedGeometries.add(ControlGeometry(spec, cx, cy, hw, hh, r, label))
        }
        return cachedGeometries
    }

    private fun hitTestControl(geoms: List<ControlGeometry>, x: Float, y: Float): ControlGeometry? {
        var i = geoms.size - 1
        while (i >= 0) {
            val g = geoms[i]
            if (g.contains(x, y)) return g
            i--
        }
        return null
    }

    private fun findGeometryById(geoms: List<ControlGeometry>, id: String): ControlGeometry? {
        for (i in 0 until geoms.size) {
            val g = geoms[i]
            if (g.spec.id == id) return g
        }
        return null
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (visibility != VISIBLE) return false
        val geoms = getGeometries()
        if (geoms.isEmpty() && !editMode) return false

        val action = event.actionMasked
        val actionIndex = event.actionIndex

        if (editMode) {
            return handleEditorTouch(event, action, geoms)
        }

        when (action) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                val pid = event.getPointerId(actionIndex)
                val x = event.getX(actionIndex)
                val y = event.getY(actionIndex)
                val hit = hitTestControl(geoms, x, y)
                if (hit == null) {
                    if (action == MotionEvent.ACTION_DOWN) return false
                    // Extra finger outside every control: hand it to the game surface.
                    if (passthroughCount == 0) passthroughDownTime = event.eventTime
                    addPassthroughPid(pid)
                    forwardPassthrough(event, pid, isDown = true)
                    return true
                }
                activeTouches.get(pid)?.let { oldTouch ->
                    activeTouches.remove(pid)
                    val oldGeom = findGeometryById(geoms, oldTouch.controlId)
                    recycleActiveTouch(oldTouch)
                    if (oldGeom != null) {
                        applyControlTouchRelease(oldGeom)
                    }
                }
                activeTouches.put(
                    pid,
                    obtainActiveTouch(
                        controlId = hit.spec.id,
                        kind = hit.spec.kind,
                        startX = x,
                        startY = y,
                        origXNorm = hit.spec.xNorm,
                        origYNorm = hit.spec.yNorm
                    )
                )
                if (profile.virtual.hapticFeedback) {
                    try {
                        performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                    } catch (_: Throwable) {
                    }
                }
                applyControlTouchUpdate(hit, x, y, pressed = true, isMove = false)
                invalidate()
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                if (passthroughCount > 0) forwardPassthrough(event, -1, isDown = false)
                if (activeTouches.size() == 0) return passthroughCount > 0
                var visualChanged = false
                for (i in 0 until event.pointerCount) {
                    val pid = event.getPointerId(i)
                    val active = activeTouches.get(pid) ?: continue
                    val geom = findGeometryById(geoms, active.controlId) ?: continue
                    if (geom.spec.kind == VirtualControlKind.DPAD || geom.spec.kind == VirtualControlKind.STICK) {
                        if (applyControlTouchUpdate(geom, event.getX(i), event.getY(i), pressed = true, isMove = true)) {
                            visualChanged = true
                        }
                    }
                }
                if (visualChanged) {
                    invalidate()
                }
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                val pid = event.getPointerId(actionIndex)
                if (passthroughIndexOf(pid) >= 0) {
                    forwardPassthrough(event, pid, isDown = false)
                    removePassthroughPid(pid)
                    return true
                }
                val active = activeTouches.get(pid)
                if (active != null) {
                    activeTouches.remove(pid)
                    val geom = findGeometryById(geoms, active.controlId)
                    recycleActiveTouch(active)
                    if (geom != null) {
                        applyControlTouchRelease(geom)
                    }
                    invalidate()
                    return true
                }
                return activeTouches.size() > 0 || passthroughCount > 0
            }
            MotionEvent.ACTION_CANCEL -> {
                releaseAllInputs()
                return false
            }
        }
        return activeTouches.size() > 0 || passthroughCount > 0
    }

    /**
     * Re-dispatches the pointers tracked in [passthroughPids] to the game surface as a
     * self-contained gesture. [actionPid] is the pointer going down/up (or -1 for MOVE).
     */
    private fun forwardPassthrough(event: MotionEvent, actionPid: Int, isDown: Boolean) {
        val target = passthroughTargetProvider?.invoke() ?: return
        val pointerCount = event.pointerCount
        ensurePointerScratch(pointerCount)
        var count = 0
        for (i in 0 until pointerCount) {
            if (passthroughIndexOf(event.getPointerId(i)) >= 0) {
                scratchPointerIndices[count++] = i
            }
        }
        if (count == 0) return
        getLocationOnScreen(tmpLoc)
        val ox = tmpLoc[0]
        val oy = tmpLoc[1]
        target.getLocationOnScreen(tmpLoc)
        val dx = (ox - tmpLoc[0]).toFloat()
        val dy = (oy - tmpLoc[1]).toFloat()
        var actionIdx = 0
        for (k in 0 until count) {
            val i = scratchPointerIndices[k]
            val prop = scratchPointerProps[k]
            val coord = scratchPointerCoords[k]
            event.getPointerProperties(i, prop)
            event.getPointerCoords(i, coord)
            coord.x += dx
            coord.y += dy
            if (prop.id == actionPid) actionIdx = k
            val pIdx = passthroughIndexOf(prop.id)
            if (pIdx >= 0) {
                passthroughLastX[pIdx] = coord.x
                passthroughLastY[pIdx] = coord.y
                passthroughHasPos[pIdx] = true
            }
        }
        val outAction = when {
            actionPid < 0 -> MotionEvent.ACTION_MOVE
            count == 1 -> if (isDown) MotionEvent.ACTION_DOWN else MotionEvent.ACTION_UP
            else -> (if (isDown) MotionEvent.ACTION_POINTER_DOWN else MotionEvent.ACTION_POINTER_UP) or
                (actionIdx shl MotionEvent.ACTION_POINTER_INDEX_SHIFT)
        }
        lastPassthroughDeviceId = event.deviceId
        lastPassthroughSource = if (event.source != 0) {
            event.source
        } else {
            android.view.InputDevice.SOURCE_TOUCHSCREEN
        }
        val out = MotionEvent.obtain(
            passthroughDownTime, event.eventTime, outAction, count, scratchPointerProps, scratchPointerCoords,
            event.metaState, event.buttonState, 1f, 1f, event.deviceId, 0, event.source, event.flags
        )
        try {
            target.dispatchTouchEvent(out)
        } catch (_: Throwable) {
        } finally {
            out.recycle()
        }
    }

    private fun cancelPassthrough() {
        if (passthroughCount == 0) return
        val target = passthroughTargetProvider?.invoke()
        var dispatched = false
        if (target != null) {
            ensurePointerScratch(passthroughCount)
            var count = 0
            for (i in 0 until passthroughCount) {
                if (!passthroughHasPos[i]) continue
                val prop = scratchPointerProps[count]
                prop.clear()
                prop.id = passthroughPids[i]
                prop.toolType = MotionEvent.TOOL_TYPE_FINGER

                val coord = scratchPointerCoords[count]
                coord.clear()
                coord.x = passthroughLastX[i]
                coord.y = passthroughLastY[i]
                coord.pressure = 1f
                coord.size = 1f
                count++
            }
            if (count > 0) {
                val now = android.os.SystemClock.uptimeMillis()
                val out = MotionEvent.obtain(
                    passthroughDownTime, now, MotionEvent.ACTION_CANCEL, count, scratchPointerProps, scratchPointerCoords,
                    0, 0, 1f, 1f, lastPassthroughDeviceId, 0, lastPassthroughSource, 0
                )
                try {
                    target.dispatchTouchEvent(out)
                    dispatched = true
                } catch (_: Throwable) {
                } finally {
                    out.recycle()
                }
            }
        }
        if (!dispatched) {
            // touch handed to virtual gamepad
        }
        passthroughHasPos.fill(false, 0, passthroughCount)
        passthroughCount = 0
    }

    private fun finishEditorPointer(pid: Int, isCancel: Boolean) {
        parent?.requestDisallowInterceptTouchEvent(false)
        editorPointerId = MotionEvent.INVALID_POINTER_ID
        if (pid != MotionEvent.INVALID_POINTER_ID) {
            val active = activeTouches.get(pid)
            activeTouches.remove(pid)
            if (active != null) {
                val wasDragging = active.dragging
                val cid = active.controlId
                recycleActiveTouch(active)
                if (wasDragging) {
                    listener?.onControlDragChangedInEditor(false)
                }
                val current = profile.virtual.controls.firstOrNull { it.id == cid }
                if (current != null) {
                    if (wasDragging) {
                        listener?.onControlMovedInEditor(current)
                    } else if (!isCancel) {
                        listener?.onControlTappedInEditor(current)
                    }
                }
            }
        }
        invalidate()
    }

    private fun handleEditorTouch(
        event: MotionEvent,
        action: Int,
        geoms: List<ControlGeometry>
    ): Boolean {
        val w = width.toFloat().coerceAtLeast(1f)
        val h = height.toFloat().coerceAtLeast(1f)
        when (action) {
            MotionEvent.ACTION_DOWN -> {
                if (editorPointerId != MotionEvent.INVALID_POINTER_ID) {
                    finishEditorPointer(editorPointerId, isCancel = true)
                }
                val idx = event.actionIndex
                val x = event.getX(idx)
                val y = event.getY(idx)
                val hit = hitTestControl(geoms, x, y)
                if (hit == null) {
                    editorPointerId = MotionEvent.INVALID_POINTER_ID
                    if (selectedControlId != null) {
                        selectedControlId = null
                        invalidate()
                        listener?.onSelectionClearedInEditor()
                    }
                    return true
                }
                parent?.requestDisallowInterceptTouchEvent(true)
                selectedControlId = hit.spec.id
                val pid = event.getPointerId(idx)
                editorPointerId = pid
                activeTouches.get(pid)?.let { oldTouch ->
                    activeTouches.remove(pid)
                    recycleActiveTouch(oldTouch)
                }
                activeTouches.put(
                    pid,
                    obtainActiveTouch(
                        controlId = hit.spec.id,
                        kind = hit.spec.kind,
                        startX = x,
                        startY = y,
                        origXNorm = hit.spec.xNorm,
                        origYNorm = hit.spec.yNorm
                    )
                )
                invalidate()
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                val pid = editorPointerId
                if (pid == MotionEvent.INVALID_POINTER_ID) return true
                val idx = event.findPointerIndex(pid)
                if (idx < 0) return true
                val active = activeTouches.get(pid) ?: return true
                val dx = event.getX(idx) - active.startX
                val dy = event.getY(idx) - active.startY
                if (abs(dx) > dp(6f) || abs(dy) > dp(6f)) {
                    if (!active.dragging) {
                        active.dragging = true
                        listener?.onControlDragChangedInEditor(true)
                    }
                }
                if (active.dragging) {
                    var nx = (active.origXNorm + dx / w).coerceIn(GamepadBridge.POS_X_MIN, GamepadBridge.POS_X_MAX)
                    var ny = (active.origYNorm + dy / h).coerceIn(GamepadBridge.POS_Y_MIN, GamepadBridge.POS_Y_MAX)
                    if (profile.virtual.gridSnap) {
                        val g = GamepadBridge.GRID_STEP
                        nx = ((nx / g).roundToInt() * g).coerceIn(GamepadBridge.POS_X_MIN, GamepadBridge.POS_X_MAX)
                        ny = ((ny / g).roundToInt() * g).coerceIn(GamepadBridge.POS_Y_MIN, GamepadBridge.POS_Y_MAX)
                    }
                    updateControlSpec(active.controlId) { it.copy(xNorm = nx, yNorm = ny) }
                    invalidate()
                }
                return true
            }
            MotionEvent.ACTION_POINTER_UP -> {
                val liftedPid = event.getPointerId(event.actionIndex)
                if (liftedPid == editorPointerId) {
                    finishEditorPointer(liftedPid, isCancel = false)
                }
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                finishEditorPointer(editorPointerId, isCancel = (action == MotionEvent.ACTION_CANCEL))
                return true
            }
        }
        return true
    }

    private fun updateControlSpec(id: String, transform: (VirtualControlSpec) -> VirtualControlSpec) {
        val nextControls = profile.virtual.controls.map { spec ->
            if (spec.id == id) transform(spec) else spec
        }
        profile = profile.copy(virtual = profile.virtual.copy(controls = nextControls))
        geometriesDirty = true
    }

    private fun applyControlTouchUpdate(
        geom: ControlGeometry,
        x: Float,
        y: Float,
        pressed: Boolean,
        isMove: Boolean
    ): Boolean {
        val spec = geom.spec
        when (spec.kind) {
            VirtualControlKind.BUTTON -> {
                val prevCount = buttonPointerCounts[spec.id] ?: 0
                buttonPointerCounts[spec.id] = prevCount + 1
                val wasDown = pressedButtonIds.contains(spec.id)
                if (pressed && prevCount == 0 && !wasDown) {
                    pressedButtonIds.add(spec.id)
                    val effAction = effectiveActionFor(spec)
                    if (effAction.toggleMode && GamepadBridge.isHoldableActionType(effAction.type)) {
                        if (toggledLatchedIds.contains(spec.id)) {
                            toggledLatchedIds.remove(spec.id)
                        } else {
                            toggledLatchedIds.add(spec.id)
                        }
                    }
                    sendButtonNative(spec, true)
                    return true
                }
                return false
            }
            VirtualControlKind.DPAD -> {
                val dx = x - geom.cx
                val dy = y - geom.cy
                val dist = sqrt(dx * dx + dy * dy)
                if (dist > geom.radius * 0.16f) {
                    val threshold = dist * 0.38f
                    tmpDpadDirs[0] = dx < -threshold // Left
                    tmpDpadDirs[1] = dx > threshold  // Right
                    tmpDpadDirs[2] = dy < -threshold // Up
                    tmpDpadDirs[3] = dy > threshold  // Down
                } else {
                    tmpDpadDirs[0] = false
                    tmpDpadDirs[1] = false
                    tmpDpadDirs[2] = false
                    tmpDpadDirs[3] = false
                }
                val changed = dpadDirs[0] != tmpDpadDirs[0] ||
                    dpadDirs[1] != tmpDpadDirs[1] ||
                    dpadDirs[2] != tmpDpadDirs[2] ||
                    dpadDirs[3] != tmpDpadDirs[3]
                if (changed) {
                    dpadDirs[0] = tmpDpadDirs[0]
                    dpadDirs[1] = tmpDpadDirs[1]
                    dpadDirs[2] = tmpDpadDirs[2]
                    dpadDirs[3] = tmpDpadDirs[3]
                }
                if ((changed || !isMove) && ElfEngineBridge.isEngineReady()) {
                    try {
                        GamepadBridge.nativeSetVirtualDPad(
                            spec.stickMode, dpadDirs[0], dpadDirs[1], dpadDirs[2], dpadDirs[3]
                        )
                    } catch (_: Throwable) {
                    }
                }
                return changed
            }
            VirtualControlKind.STICK -> {
                val travel = (geom.radius * 0.68f).coerceAtLeast(1f)
                var dx = x - geom.cx
                var dy = y - geom.cy
                val dist = sqrt(dx * dx + dy * dy)
                if (dist > travel) {
                    val scale = travel / dist
                    dx *= scale
                    dy *= scale
                }
                val nx = (dx / travel).coerceIn(-1f, 1f)
                val ny = (dy / travel).coerceIn(-1f, 1f)
                val state = obtainStickState(spec.id)
                val visualChanged = !state.active ||
                    abs(nx - state.drawnX) >= STICK_VISUAL_EPS ||
                    abs(ny - state.drawnY) >= STICK_VISUAL_EPS
                state.x = nx
                state.y = ny
                state.active = true
                if (visualChanged) {
                    state.drawnX = nx
                    state.drawnY = ny
                }
                val stickIdx = if (spec.id == "stick_r") 1 else 0
                if (ElfEngineBridge.isEngineReady()) {
                    try {
                        GamepadBridge.nativeSetVirtualStick(stickIdx, nx, ny)
                    } catch (_: Throwable) {
                    }
                }
                return visualChanged
            }
        }
    }

    private fun hasOtherActiveTouchForControl(controlId: String): Boolean {
        for (i in 0 until activeTouches.size()) {
            if (activeTouches.valueAt(i).controlId == controlId) return true
        }
        return false
    }

    private fun applyControlTouchRelease(geom: ControlGeometry) {
        val spec = geom.spec
        when (spec.kind) {
            VirtualControlKind.BUTTON -> {
                val nextCount = (buttonPointerCounts[spec.id] ?: 1) - 1
                if (nextCount > 0) {
                    buttonPointerCounts[spec.id] = nextCount
                    return
                }
                buttonPointerCounts.remove(spec.id)
                if (pressedButtonIds.remove(spec.id)) {
                    sendButtonNative(spec, false)
                }
            }
            VirtualControlKind.DPAD -> {
                if (hasOtherActiveTouchForControl(spec.id)) return
                dpadDirs.fill(false)
                if (ElfEngineBridge.isEngineReady()) {
                    try {
                        GamepadBridge.nativeSetVirtualDPad(spec.stickMode, false, false, false, false)
                    } catch (_: Throwable) {
                    }
                }
            }
            VirtualControlKind.STICK -> {
                if (hasOtherActiveTouchForControl(spec.id)) return
                stickStates[spec.id]?.reset()
                val stickIdx = if (spec.id == "stick_r") 1 else 0
                if (ElfEngineBridge.isEngineReady()) {
                    try {
                        GamepadBridge.nativeSetVirtualStick(stickIdx, 0f, 0f)
                    } catch (_: Throwable) {
                    }
                }
            }
        }
    }

    private fun sendButtonNative(spec: VirtualControlSpec, pressed: Boolean) {
        if (!ElfEngineBridge.isEngineReady()) return
        val action = effectiveActionFor(spec)
        try {
            GamepadBridge.nativeSetVirtualButton(
                spec.slotId,
                action.type,
                action.code,
                action.code2,
                action.toggleMode,
                pressed
            )
        } catch (_: Throwable) {
        }
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        if (width <= 0 || height <= 0) return

        if (editMode && profile.virtual.gridSnap) {
            drawEditorGrid(canvas)
        }

        val geoms = getGeometries()
        val globalOpacity = profile.virtual.globalOpacityPct / 100f

        for (i in 0 until geoms.size) {
            val geom = geoms[i]
            val spec = geom.spec
            val baseAlpha = (globalOpacity * spec.opacity).coerceIn(0.15f, 1.0f)
            val alphaInt = when {
                !spec.visible -> 72
                editMode -> (baseAlpha * 255).toInt().coerceIn(145, 255)
                else -> (baseAlpha * 255).toInt().coerceIn(30, 255)
            }
            when (spec.kind) {
                VirtualControlKind.DPAD -> drawDPad(canvas, geom, alphaInt)
                VirtualControlKind.STICK -> drawStick(canvas, geom, alphaInt)
                VirtualControlKind.BUTTON -> drawButton(canvas, geom, alphaInt)
            }
            if (editMode) {
                drawEditorFrame(canvas, geom)
            }
        }
    }

    private fun drawEditorGrid(canvas: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        // Draw exactly the snap lattice: faint lines every GRID_STEP, stronger every 2nd.
        val step = GamepadBridge.GRID_STEP
        val n = (1f / step).roundToInt()
        for (i in 1 until n) {
            val f = i * step
            gridPaint.color = if (i % 2 == 0) 0x16FFFFFF else 0x0BFFFFFF
            canvas.drawLine(w * f, 0f, w * f, h, gridPaint)
            canvas.drawLine(0f, h * f, w, h * f, gridPaint)
        }
        gridPaint.color = 0x3BA9B6FF
        canvas.drawLine(w * 0.5f, 0f, w * 0.5f, h, gridPaint)
        canvas.drawLine(0f, h * 0.5f, w, h * 0.5f, gridPaint)
    }

    private fun drawEditorFrame(canvas: Canvas, geom: ControlGeometry) {
        val isSel = geom.spec.id == selectedControlId
        if (!isSel && geom.spec.visible) return

        val pad = dp(5f)
        val left = geom.cx - geom.halfW - pad
        val top = geom.cy - geom.halfH - pad
        val right = geom.cx + geom.halfW + pad
        val bottom = geom.cy + geom.halfH + pad
        tmpRect.set(left, top, right, bottom)

        if (isSel) {
            strokePaint.color = editorAccentColor
            strokePaint.strokeWidth = dp(1.8f)
            val cr = if (geom.spec.kind == VirtualControlKind.BUTTON && geom.spec.shape == VirtualButtonShape.CIRCLE) {
                (right - left) * 0.5f
            } else {
                dp(12f)
            }
            canvas.drawRoundRect(tmpRect, cr, cr, strokePaint)
            fillPaint.color = editorAccentColor
            val dotR = dp(3.2f)
            canvas.drawCircle(left, top, dotR, fillPaint)
            canvas.drawCircle(right, top, dotR, fillPaint)
            canvas.drawCircle(left, bottom, dotR, fillPaint)
            canvas.drawCircle(right, bottom, dotR, fillPaint)
        } else {
            editorDashPaint.color = 0x77FF9C92
            editorDashPaint.strokeWidth = dp(1.1f)
            canvas.drawRoundRect(tmpRect, dp(10f), dp(10f), editorDashPaint)
        }
    }

    private fun drawDPad(canvas: Canvas, geom: ControlGeometry, alphaInt: Int) {
        val r = geom.radius
        val cx = geom.cx
        val cy = geom.cy
        val armW = r * 0.34f

        // Base backdrop circle
        fillPaint.color = Color.argb((alphaInt * 0.35f).toInt(), 12, 16, 24)
        canvas.drawCircle(cx, cy, r * 0.96f, fillPaint)

        // Cross outline
        tmpPath.reset()
        tmpPath.moveTo(cx - armW, cy - r * 0.92f)
        tmpPath.lineTo(cx + armW, cy - r * 0.92f)
        tmpPath.lineTo(cx + armW, cy - armW)
        tmpPath.lineTo(cx + r * 0.92f, cy - armW)
        tmpPath.lineTo(cx + r * 0.92f, cy + armW)
        tmpPath.lineTo(cx + armW, cy + armW)
        tmpPath.lineTo(cx + armW, cy + r * 0.92f)
        tmpPath.lineTo(cx - armW, cy + r * 0.92f)
        tmpPath.lineTo(cx - armW, cy + armW)
        tmpPath.lineTo(cx - r * 0.92f, cy + armW)
        tmpPath.lineTo(cx - r * 0.92f, cy - armW)
        tmpPath.lineTo(cx - armW, cy - armW)
        tmpPath.close()

        fillPaint.color = Color.argb((alphaInt * 0.68f).toInt(), 24, 28, 38)
        canvas.drawPath(tmpPath, fillPaint)
        strokePaint.color = Color.argb((alphaInt * 0.85f).toInt(), 210, 224, 248)
        strokePaint.strokeWidth = dp(1.4f)
        canvas.drawPath(tmpPath, strokePaint)

        // Direction highlight wedges + arrows
        val arrowOffset = r * 0.62f
        textPaint.textSize = (r * 0.30f).coerceIn(dp(10f), dp(18f))
        textPaint.getFontMetrics(tmpFontMetrics)
        val textCenterOffset = -(tmpFontMetrics.ascent + tmpFontMetrics.descent) * 0.5f

        for (dirIdx in 0 until 4) {
            val active = dpadDirs[dirIdx]
            if (active) {
                fillPaint.color = Color.argb(alphaInt.coerceAtLeast(160), 66, 165, 245)
                when (dirIdx) {
                    0 -> tmpRect.set(cx - r * 0.90f, cy - armW, cx - armW, cy + armW)
                    1 -> tmpRect.set(cx + armW, cy - armW, cx + r * 0.90f, cy + armW)
                    2 -> tmpRect.set(cx - armW, cy - r * 0.90f, cx + armW, cy - armW)
                    else -> tmpRect.set(cx - armW, cy + armW, cx + armW, cy + r * 0.90f)
                }
                canvas.drawRoundRect(tmpRect, dp(4f), dp(4f), fillPaint)
            }
            val ox = when (dirIdx) {
                0 -> -arrowOffset
                1 -> arrowOffset
                else -> 0f
            }
            val oy = when (dirIdx) {
                2 -> -arrowOffset
                3 -> arrowOffset
                else -> 0f
            }
            textPaint.color = if (active) Color.WHITE else Color.argb((alphaInt * 0.9f).toInt(), 230, 238, 250)
            canvas.drawText(DPAD_LABELS[dirIdx], cx + ox, cy + oy + textCenterOffset, textPaint)
        }
    }

    private fun drawStick(canvas: Canvas, geom: ControlGeometry, alphaInt: Int) {
        val r = geom.radius
        val cx = geom.cx
        val cy = geom.cy
        val state = stickStates[geom.spec.id]
        val active = state != null && state.active
        val nx = if (state != null && state.active) state.x else 0f
        val ny = if (state != null && state.active) state.y else 0f

        // Outer ring
        fillPaint.color = Color.argb((alphaInt * 0.45f).toInt(), 16, 20, 30)
        canvas.drawCircle(cx, cy, r, fillPaint)
        strokePaint.color = if (active) {
            Color.argb(alphaInt.coerceAtLeast(180), 100, 181, 246)
        } else {
            Color.argb((alphaInt * 0.72f).toInt(), 210, 224, 248)
        }
        strokePaint.strokeWidth = dp(1.5f)
        canvas.drawCircle(cx, cy, r, strokePaint)

        // Subtle inner deadzone ring
        val travel = r * 0.68f
        val dzFrac = (profile.physical.deadzonePct / 100f).coerceIn(0.05f, 0.45f)
        strokePaint.color = Color.argb((alphaInt * 0.30f).toInt(), 255, 255, 255)
        strokePaint.strokeWidth = dp(1f)
        canvas.drawCircle(cx, cy, travel * dzFrac, strokePaint)

        // Thumb cap
        val kx = cx + nx * travel
        val ky = cy + ny * travel
        val knobR = r * 0.44f
        fillPaint.color = if (active) {
            Color.argb(alphaInt.coerceAtLeast(190), 56, 142, 230)
        } else {
            Color.argb((alphaInt * 0.80f).toInt(), 45, 56, 74)
        }
        canvas.drawCircle(kx, ky, knobR, fillPaint)
        strokePaint.color = Color.argb(alphaInt.coerceAtLeast(140), 235, 245, 255)
        strokePaint.strokeWidth = dp(1.4f)
        canvas.drawCircle(kx, ky, knobR, strokePaint)

        val stickLabel = geom.displayLabel
        if (stickLabel.isNotBlank()) {
            subTextPaint.textSize = (r * 0.24f).coerceIn(dp(9f), dp(13f))
            subTextPaint.color = Color.argb((alphaInt * 0.85f).toInt(), 240, 246, 255)
            subTextPaint.getFontMetrics(tmpFontMetrics)
            canvas.drawText(stickLabel, kx, ky - (tmpFontMetrics.ascent + tmpFontMetrics.descent) * 0.5f, subTextPaint)
        }
    }

    private fun drawButton(canvas: Canvas, geom: ControlGeometry, alphaInt: Int) {
        val spec = geom.spec
        val isCtrlLatched = effectiveActionFor(spec).type == GamepadBridge.ACTION_CTRL_TOGGLE && ctrlToggleLatched
        val isCustomLatched = toggledLatchedIds.contains(spec.id) || isCtrlLatched
        val isPressed = pressedButtonIds.contains(spec.id) || isCustomLatched

        val bgColor = when {
            isCustomLatched -> Color.argb(alphaInt.coerceAtLeast(195), 31, 122, 69)
            isPressed -> Color.argb(alphaInt.coerceAtLeast(195), 53, 122, 214)
            else -> Color.argb((alphaInt * 0.72f).toInt(), 18, 23, 33)
        }
        val borderColor = when {
            isCustomLatched -> Color.argb(240, 129, 230, 165)
            isPressed -> Color.argb(240, 144, 202, 249)
            else -> Color.argb((alphaInt * 0.82f).toInt(), 215, 226, 242)
        }

        fillPaint.color = bgColor
        strokePaint.color = borderColor
        strokePaint.strokeWidth = if (isPressed) dp(2.0f) else dp(1.3f)

        if (spec.shape == VirtualButtonShape.CIRCLE) {
            canvas.drawCircle(geom.cx, geom.cy, geom.radius, fillPaint)
            canvas.drawCircle(geom.cx, geom.cy, geom.radius, strokePaint)
        } else {
            val cr = if (spec.shape == VirtualButtonShape.PILL) geom.halfH else dp(10f)
            tmpRect.set(geom.cx - geom.halfW, geom.cy - geom.halfH, geom.cx + geom.halfW, geom.cy + geom.halfH)
            canvas.drawRoundRect(tmpRect, cr, cr, fillPaint)
            canvas.drawRoundRect(tmpRect, cr, cr, strokePaint)
        }

        val label = geom.displayLabel
        val targetSize = if (spec.shape == VirtualButtonShape.PILL) {
            (geom.halfH * 0.76f).coerceIn(dp(7f), dp(15f))
        } else {
            (geom.radius * (if (label.length > 2) 0.54f else 0.78f)).coerceIn(dp(7f), dp(18f))
        }
        textPaint.textSize = targetSize
        textPaint.color = Color.argb(
            if (isPressed) 255 else alphaInt.coerceAtLeast(170),
            255, 255, 255
        )
        textPaint.getFontMetrics(tmpFontMetrics)
        canvas.drawText(label, geom.cx, geom.cy - (tmpFontMetrics.ascent + tmpFontMetrics.descent) * 0.5f, textPaint)
    }
}

/**
 * Lightweight on-screen virtual mouse cursor overlay driven by physical or virtual analog sticks.
 */
class VirtualCursorOverlayView(context: Context) : View(context) {
    var viewportTargetProvider: (() -> View?)? = null

    private var normX = 0.5f
    private var normY = 0.5f
    private var canvasWidth = 0
    private var canvasHeight = 0
    private var cursorVisible = false
    private val density = resources.displayMetrics.density
    private val tmpSelfLoc = IntArray(2)
    private val tmpTargetLoc = IntArray(2)

    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.FILL
        color = 0xF5FFFFFF.toInt()
    }
    private val strokePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 2.0f * density
        strokeJoin = Paint.Join.ROUND
        color = 0xDD111827.toInt()
    }
    private val ringPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 1.6f * density
        color = 0xAA4FC3F7.toInt()
    }
    private val arrowPath = Path()

    init {
        isClickable = false
        isFocusable = false
        visibility = GONE
    }

    fun updateCanvasPosition(canvasX: Float, canvasY: Float, canvasW: Int, canvasH: Int, visible: Boolean) {
        val nextW = canvasW.coerceAtLeast(0)
        val nextH = canvasH.coerceAtLeast(0)
        val nextX = if (nextW > 1) (canvasX / (nextW - 1).toFloat()).coerceIn(0f, 1f) else 0.5f
        val nextY = if (nextH > 1) (canvasY / (nextH - 1).toFloat()).coerceIn(0f, 1f) else 0.5f
        val changed = visible != cursorVisible || nextX != normX || nextY != normY ||
            nextW != canvasWidth || nextH != canvasHeight
        normX = nextX
        normY = nextY
        canvasWidth = nextW
        canvasHeight = nextH
        cursorVisible = visible
        val targetVis = if (visible) VISIBLE else GONE
        if (visibility != targetVis) visibility = targetVis
        if (visible && changed) invalidate()
    }

    fun updateFromPackedParam(param: Int) {
        val ix = param and 0x3FFF
        val iy = (param ushr 14) and 0x3FFF
        val vis = ((param ushr 28) and 1) != 0
        val nextX = (ix / 16383f).coerceIn(0f, 1f)
        val nextY = (iy / 16383f).coerceIn(0f, 1f)
        val changed = vis != cursorVisible || nextX != normX || nextY != normY
        normX = nextX
        normY = nextY
        canvasWidth = 0
        canvasHeight = 0
        cursorVisible = vis
        val targetVis = if (vis) VISIBLE else GONE
        if (visibility != targetVis) visibility = targetVis
        if (vis && changed) invalidate()
    }

    fun hide() {
        cursorVisible = false
        visibility = GONE
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        if (!cursorVisible || width <= 0 || height <= 0) return
        var baseLeft = 0f
        var baseTop = 0f
        var baseW = width.toFloat()
        var baseH = height.toFloat()
        val target = viewportTargetProvider?.invoke()
        if (target != null && target.width > 0 && target.height > 0 && target.isAttachedToWindow) {
            getLocationOnScreen(tmpSelfLoc)
            target.getLocationOnScreen(tmpTargetLoc)
            baseLeft = (tmpTargetLoc[0] - tmpSelfLoc[0]).toFloat()
            baseTop = (tmpTargetLoc[1] - tmpSelfLoc[1]).toFloat()
            baseW = target.width.toFloat()
            baseH = target.height.toFloat()
        }
        val x: Float
        val y: Float
        if (canvasWidth > 0 && canvasHeight > 0) {
            val scaleX = baseW / canvasWidth.toFloat()
            val scaleY = baseH / canvasHeight.toFloat()
            val scale = min(scaleX, scaleY)
            val vpW = (canvasWidth * scale).coerceAtLeast(1f)
            val vpH = (canvasHeight * scale).coerceAtLeast(1f)
            val vpX = baseLeft + (baseW - vpW) * 0.5f
            val vpY = baseTop + (baseH - vpH) * 0.5f
            x = vpX + normX * vpW
            y = vpY + normY * vpH
        } else {
            x = baseLeft + normX * (baseW - 1f).coerceAtLeast(0f)
            y = baseTop + normY * (baseH - 1f).coerceAtLeast(0f)
        }
        val s = 18f * density

        canvas.drawCircle(x, y, 7f * density, ringPaint)

        arrowPath.reset()
        arrowPath.moveTo(x, y)
        arrowPath.lineTo(x, y + s)
        arrowPath.lineTo(x + s * 0.30f, y + s * 0.72f)
        arrowPath.lineTo(x + s * 0.52f, y + s * 1.10f)
        arrowPath.lineTo(x + s * 0.68f, y + s * 1.02f)
        arrowPath.lineTo(x + s * 0.46f, y + s * 0.64f)
        arrowPath.lineTo(x + s * 0.80f, y + s * 0.62f)
        arrowPath.close()

        canvas.drawPath(arrowPath, fillPaint)
        canvas.drawPath(arrowPath, strokePaint)
    }
}
