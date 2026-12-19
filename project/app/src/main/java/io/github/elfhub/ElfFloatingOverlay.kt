package io.github.elfhub

import android.app.AlertDialog
import android.app.Dialog
import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.util.TypedValue
import android.view.ContextThemeWrapper
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.WindowManager
import android.widget.Button
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import org.libsdl.app.SDLActivity
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Draggable in-game floating button (ElfHub crest icon + live speed badge),
 * optional draggable clean-screenshot camera button,
 * plus a rich dual-engine quick menu triggered from the floating button or Android Back button.
 */
class ElfFloatingOverlay(
    private val activity: ElfGameActivity,
    private val gameId: String,
    private val gameTitle: String,
    private val engine: ElfEngine,
    private val onToggleSkip: () -> Boolean,
    private val onToggleAuto: () -> Boolean,
    private val onOpenBacklog: () -> Unit,
    private val onQuickSave: () -> Unit,
    private val onQuickLoad: () -> Unit,
    private val onOpenSaveMenu: (Boolean) -> Unit,
    private val onOpenConfig: () -> Unit,
    private val onSpeedChanged: (Int) -> Unit,
    private val onToggleVirtualPad: () -> Boolean,
    private val onOpenGamepadConfig: () -> Unit,
    private val onOpenTouchGuide: () -> Unit = {},
    private val onScreenshot: () -> Unit,
    private val onReturnToTitle: () -> Unit,
    private val onExitGame: () -> Unit
) {
    companion object {
        private const val SCREENSHOT_PREFS_NAME = "elfhub_screenshot_overlay"
        private const val POS_UNSET = -1f

        private fun keyPrefix(gameId: String?): String =
            "game_${AudioMixerDialog.normalizeGameKey(gameId)}_"

        @JvmStatic
        fun isScreenshotOverlayEnabled(context: Context, gameId: String?): Boolean {
            val prefs = context.getSharedPreferences(SCREENSHOT_PREFS_NAME, Context.MODE_PRIVATE)
            return prefs.getBoolean("${keyPrefix(gameId)}enabled", false)
        }

        @JvmStatic
        fun setScreenshotOverlayEnabled(context: Context, gameId: String?, enabled: Boolean) {
            val prefs = context.getSharedPreferences(SCREENSHOT_PREFS_NAME, Context.MODE_PRIVATE)
            prefs.edit().putBoolean("${keyPrefix(gameId)}enabled", enabled).apply()
        }

        @JvmStatic
        fun getScreenshotOverlayPosition(context: Context, gameId: String?): Pair<Float, Float> {
            val prefs = context.getSharedPreferences(SCREENSHOT_PREFS_NAME, Context.MODE_PRIVATE)
            val p = keyPrefix(gameId)
            return prefs.getFloat("${p}pos_x", POS_UNSET) to prefs.getFloat("${p}pos_y", POS_UNSET)
        }

        @JvmStatic
        fun setScreenshotOverlayPosition(context: Context, gameId: String?, nx: Float, ny: Float) {
            val prefs = context.getSharedPreferences(SCREENSHOT_PREFS_NAME, Context.MODE_PRIVATE)
            val p = keyPrefix(gameId)
            prefs.edit()
                .putFloat("${p}pos_x", nx.coerceIn(0f, 1f))
                .putFloat("${p}pos_y", ny.coerceIn(0f, 1f))
                .apply()
        }

        @JvmStatic
        fun hasCustomScreenshotOverlayPosition(pos: Pair<Float, Float>): Boolean =
            pos.first in 0f..1f && pos.second in 0f..1f
    }

    private var rootOverlay: FrameLayout? = null
    private var floatingBtn: View? = null
    private var screenshotBtn: ImageView? = null
    private var screenshotBtnDragging: Boolean = false
    private var temporarilyHidden: Boolean = false
    private var speedBadge: TextView? = null
    private var speedBadgeBg: GradientDrawable? = null
    private var skipLatched: Boolean = false
    private var autoLatched: Boolean = false
    private var virtualPadVisible: Boolean = false
    private var cutoutLeft: Int = 0
    private var cutoutTop: Int = 0
    private var cutoutRight: Int = 0
    private var cutoutBottom: Int = 0
    private var userDraggedButton: Boolean = false
    private val trackedDialogs = mutableListOf<Dialog>()

    private fun dp(v: Int): Int = UiKit.dpInt(activity, v)

    private fun gameAccent(): Int = ElfRuntimeUtils.entryFor(activity, gameId).accentColor

    private fun themedContext(): ContextThemeWrapper = ContextThemeWrapper(
        AppSettings.wrapThemeContext(activity),
        AppSettings.resolveThemeRes(activity)
    )

    private fun showDialogSafely(
        builder: AlertDialog.Builder,
        onDismiss: (() -> Unit)? = null
    ): AlertDialog? {
        if (activity.isFinishing || activity.isDestroyed) return null
        val accent = gameAccent()
        return try {
            val dlg = builder.create()
            dlg.setOnDismissListener {
                trackedDialogs.remove(dlg)
                onDismiss?.invoke()
                activity.reapplyImmersiveFullscreen(scheduleFollowUps = true)
            }
            dlg.window?.addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE)
            dlg.show()
            dlg.window?.let { dlgWin ->
                SDLActivity.applyWindowFullscreenStyle(dlgWin, true)
                dlgWin.clearFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE)
            }
            UiKit.tintAlertDialog(dlg, accent)
            trackedDialogs.removeAll { !it.isShowing }
            trackedDialogs.add(dlg)
            dlg
        } catch (_: WindowManager.BadTokenException) {
            null
        }
    }

    fun dismissTrackedDialogs() {
        val copy = trackedDialogs.toList()
        trackedDialogs.clear()
        for (dlg in copy) {
            try { if (!activity.isDestroyed && dlg.isShowing) dlg.dismiss() } catch (_: Throwable) {}
        }
    }

    fun isMenuShowing(): Boolean = trackedDialogs.any { it.isShowing }

    private fun updateCutoutInsets(insets: WindowInsets?) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.P || insets == null) return
        val cutout = insets.displayCutout
        val nextL = cutout?.safeInsetLeft ?: 0
        val nextT = cutout?.safeInsetTop ?: 0
        val nextR = cutout?.safeInsetRight ?: 0
        val nextB = cutout?.safeInsetBottom ?: 0
        if (nextL != cutoutLeft || nextT != cutoutTop || nextR != cutoutRight || nextB != cutoutBottom) {
            cutoutLeft = nextL
            cutoutTop = nextT
            cutoutRight = nextR
            cutoutBottom = nextB
            applyFloatingButtonBounds(reapplyInitialPosition = !userDraggedButton)
            applyScreenshotButtonPosition()
        }
    }

    private fun applyFloatingButtonBounds(reapplyInitialPosition: Boolean = false) {
        val container = rootOverlay ?: return
        val target = floatingBtn ?: return
        if (target.translationX != 0f || target.translationY != 0f) return
        val lp = target.layoutParams as? FrameLayout.LayoutParams ?: return
        val pad = dp(12)
        val minLeft = cutoutLeft
        val minTop = cutoutTop
        val desiredLeft = if (reapplyInitialPosition) cutoutLeft + pad else lp.leftMargin
        val desiredTop = if (reapplyInitialPosition) cutoutTop + pad else lp.topMargin
        val clampedLeft = if (container.width > 0) {
            val maxLeft = (container.width - target.width - cutoutRight).coerceAtLeast(minLeft)
            desiredLeft.coerceIn(minLeft, maxLeft)
        } else {
            desiredLeft.coerceAtLeast(minLeft)
        }
        val clampedTop = if (container.height > 0) {
            val maxTop = (container.height - target.height - cutoutBottom).coerceAtLeast(minTop)
            desiredTop.coerceIn(minTop, maxTop)
        } else {
            desiredTop.coerceAtLeast(minTop)
        }
        if (clampedLeft != lp.leftMargin || clampedTop != lp.topMargin) {
            lp.leftMargin = clampedLeft
            lp.topMargin = clampedTop
            target.layoutParams = lp
        }
    }

    fun attach(parent: FrameLayout) {
        val container = FrameLayout(activity).apply {
            isClickable = false
            isFocusable = false
        }
        rootOverlay = container

        val btn = buildFloatingButton()
        floatingBtn = btn
        container.addView(btn)

        val camBtn = buildScreenshotButton()
        screenshotBtn = camBtn
        container.addView(camBtn)

        container.setOnApplyWindowInsetsListener { v, insets ->
            updateCutoutInsets(insets)
            v.onApplyWindowInsets(insets)
        }
        container.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ ->
            applyFloatingButtonBounds(reapplyInitialPosition = !userDraggedButton)
            applyScreenshotButtonPosition()
        }

        parent.addView(
            container,
            FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
        )
        updateCutoutInsets(parent.rootWindowInsets)
        container.requestApplyInsets()
        syncVisibility()
        applyScreenshotButtonPosition()
        refreshSpeedBadge()
    }

    fun detach() {
        dismissTrackedDialogs()
        GamepadConfigDialog.dismissForContext(activity)
        speedBadge = null
        speedBadgeBg = null
        floatingBtn = null
        screenshotBtn = null
        rootOverlay = null
    }

    fun setTemporarilyHidden(hidden: Boolean) {
        temporarilyHidden = hidden
        rootOverlay?.visibility = if (hidden) View.INVISIBLE else View.VISIBLE
    }

    fun syncVisibility() {
        floatingBtn?.visibility = if (AppSettings.isFloatingMenuEnabled(activity)) View.VISIBLE else View.GONE
        val shotEnabled = isScreenshotOverlayEnabled(activity, gameId)
        screenshotBtn?.visibility = if (shotEnabled) View.VISIBLE else View.GONE
        if (shotEnabled) {
            applyScreenshotButtonPosition()
        }
        if (temporarilyHidden) {
            rootOverlay?.visibility = View.INVISIBLE
        }
    }

    fun setSkipLatched(latched: Boolean) {
        skipLatched = latched
    }

    fun setAutoLatched(latched: Boolean) {
        autoLatched = latched
    }

    fun setVirtualPadVisible(visible: Boolean) {
        virtualPadVisible = visible
    }

    fun refreshSpeedBadge(previewMult: Int? = null) {
        val badge = speedBadge ?: return
        val mult = AppSettings.clampSpeedMult(previewMult ?: AppSettings.getGameSpeedMult(activity, gameId))
        if (mult <= 1 || engine != ElfEngine.AI6WIN) {
            badge.visibility = View.GONE
            return
        }
        val accent = gameAccent()
        badge.text = "${mult}x"
        badge.setTextColor(UiKit.contrastOn(accent))
        val bg = speedBadgeBg ?: GradientDrawable().apply {
            cornerRadius = dp(8).toFloat()
            setStroke(dp(1).coerceAtLeast(1), 0xAA000000.toInt())
        }.also {
            speedBadgeBg = it
            badge.background = it
        }
        bg.setColor(accent)
        badge.visibility = View.VISIBLE
    }

    fun openMainMenu() {
        showMainMenuDialog()
    }

    private fun buildFloatingButton(): View {
        val sizePx = dp(42)
        val padPx = dp(4)
        val wrapper = FrameLayout(activity).apply {
            alpha = 0.84f
            clipChildren = false
            clipToPadding = false
            contentDescription = activity.getString(R.string.ingame_menu_title)
        }

        val iconView = ImageView(activity).apply {
            setImageResource(R.drawable.ic_launcher)
            scaleType = ImageView.ScaleType.FIT_CENTER
            setPadding(padPx, padPx, padPx, padPx)
            background = GradientDrawable().apply {
                cornerRadius = dp(21).toFloat()
                setColor(0x9912161E.toInt())
                setStroke(dp(1), 0x66FFFFFF)
            }
            layoutParams = FrameLayout.LayoutParams(sizePx, sizePx, Gravity.TOP or Gravity.CENTER_HORIZONTAL)
        }
        wrapper.addView(iconView)

        val badge = TextView(activity).apply {
            setTextSize(TypedValue.COMPLEX_UNIT_DIP, 9.5f)
            typeface = Typeface.DEFAULT_BOLD
            gravity = Gravity.CENTER
            includeFontPadding = false
            setPadding(dp(5), dp(1), dp(5), dp(1))
            visibility = View.GONE
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.CENTER_HORIZONTAL
            ).apply { topMargin = dp(32) }
        }
        speedBadge = badge
        wrapper.addView(badge)

        wrapper.layoutParams = FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.WRAP_CONTENT,
            FrameLayout.LayoutParams.WRAP_CONTENT,
            Gravity.TOP or Gravity.START
        ).apply {
            leftMargin = dp(12)
            topMargin = dp(12)
        }

        attachDraggableClick(wrapper) { showMainMenuDialog() }
        return wrapper
    }

    private fun applyScreenshotButtonPosition() {
        val container = rootOverlay ?: return
        val btn = screenshotBtn ?: return
        if (screenshotBtnDragging) return
        val btnSizePx = dp(44)
        val parentW = container.width.takeIf { it > 0 } ?: activity.resources.displayMetrics.widthPixels
        val parentH = container.height.takeIf { it > 0 } ?: activity.resources.displayMetrics.heightPixels
        val btnW = btn.width.takeIf { it > 0 } ?: btnSizePx
        val btnH = btn.height.takeIf { it > 0 } ?: btnSizePx
        val minLeft = cutoutLeft
        val minTop = cutoutTop
        val maxLeft = (parentW - btnW - cutoutRight).coerceAtLeast(minLeft)
        val maxTop = (parentH - btnH - cutoutBottom).coerceAtLeast(minTop)
        val pos = getScreenshotOverlayPosition(activity, gameId)
        val targetLeft: Int
        val targetTop: Int
        if (hasCustomScreenshotOverlayPosition(pos)) {
            val spanX = (maxLeft - minLeft).coerceAtLeast(0)
            val spanY = (maxTop - minTop).coerceAtLeast(0)
            targetLeft = (minLeft + (pos.first * spanX).roundToInt()).coerceIn(minLeft, maxLeft)
            targetTop = (minTop + (pos.second * spanY).roundToInt()).coerceIn(minTop, maxTop)
        } else {
            targetLeft = (parentW - btnW - cutoutRight - dp(16)).coerceIn(minLeft, maxLeft)
            targetTop = (cutoutTop + dp(16)).coerceIn(minTop, maxTop)
        }
        val lp = btn.layoutParams as FrameLayout.LayoutParams
        if (lp.leftMargin != targetLeft || lp.topMargin != targetTop) {
            lp.leftMargin = targetLeft
            lp.topMargin = targetTop
            btn.layoutParams = lp
        }
    }

    private fun buildScreenshotButton(): ImageView {
        val btnSizePx = dp(44)
        val iconPadPx = dp(11)
        val touchSlop = ViewConfiguration.get(activity).scaledTouchSlop
        val enabled = isScreenshotOverlayEnabled(activity, gameId)

        val btn = ImageView(activity).apply {
            setImageResource(R.drawable.ic_camera)
            scaleType = ImageView.ScaleType.FIT_CENTER
            setPadding(iconPadPx, iconPadPx, iconPadPx, iconPadPx)
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(0x8C000000.toInt())
                setStroke(dp(1).coerceAtLeast(1), 0x66FFFFFF)
            }
            alpha = 0.85f
            contentDescription = GamepadBridge.tr(
                activity,
                "一键纯净截图",
                "ワンタップクリーンショット",
                "One-Tap Clean Screenshot"
            )
            visibility = if (enabled) View.VISIBLE else View.GONE
            layoutParams = FrameLayout.LayoutParams(
                btnSizePx,
                btnSizePx,
                Gravity.TOP or Gravity.START
            )
        }

        var downRawX = 0f
        var downRawY = 0f
        var startLeft = 0
        var startTop = 0

        btn.setOnTouchListener { v, event ->
            val params = v.layoutParams as FrameLayout.LayoutParams
            val container = rootOverlay
            val parentW = container?.width?.takeIf { it > 0 } ?: activity.resources.displayMetrics.widthPixels
            val parentH = container?.height?.takeIf { it > 0 } ?: activity.resources.displayMetrics.heightPixels
            val btnW = v.width.takeIf { it > 0 } ?: btnSizePx
            val btnH = v.height.takeIf { it > 0 } ?: btnSizePx
            val minLeft = cutoutLeft
            val minTop = cutoutTop
            val maxLeft = (parentW - btnW - cutoutRight).coerceAtLeast(minLeft)
            val maxTop = (parentH - btnH - cutoutBottom).coerceAtLeast(minTop)
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    downRawX = event.rawX
                    downRawY = event.rawY
                    startLeft = params.leftMargin
                    startTop = params.topMargin
                    screenshotBtnDragging = false
                    v.animate().cancel()
                    v.animate().scaleX(0.90f).scaleY(0.90f).alpha(1.0f).setDuration(80L).start()
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = event.rawX - downRawX
                    val dy = event.rawY - downRawY
                    if (!screenshotBtnDragging && (abs(dx) > touchSlop || abs(dy) > touchSlop)) {
                        screenshotBtnDragging = true
                    }
                    if (screenshotBtnDragging) {
                        val targetLeft = (startLeft + dx.roundToInt()).coerceIn(minLeft, maxLeft)
                        val targetTop = (startTop + dy.roundToInt()).coerceIn(minTop, maxTop)
                        v.translationX = (targetLeft - startLeft).toFloat()
                        v.translationY = (targetTop - startTop).toFloat()
                    }
                    true
                }
                MotionEvent.ACTION_UP -> {
                    val wasDragging = screenshotBtnDragging
                    screenshotBtnDragging = false
                    v.animate().cancel()
                    if (!wasDragging) {
                        v.animate()
                            .scaleX(1.06f)
                            .scaleY(1.06f)
                            .alpha(0.85f)
                            .setDuration(70L)
                            .withEndAction {
                                v.animate().scaleX(1.0f).scaleY(1.0f).setDuration(90L).start()
                            }
                            .start()
                        onScreenshot()
                    } else {
                        v.animate().scaleX(1.0f).scaleY(1.0f).alpha(0.85f).setDuration(100L).start()
                        val committedLeft = (startLeft + v.translationX).roundToInt().coerceIn(minLeft, maxLeft)
                        val committedTop = (startTop + v.translationY).roundToInt().coerceIn(minTop, maxTop)
                        v.translationX = 0f
                        v.translationY = 0f
                        params.leftMargin = committedLeft
                        params.topMargin = committedTop
                        v.layoutParams = params
                        val spanX = (maxLeft - minLeft).coerceAtLeast(0)
                        val spanY = (maxTop - minTop).coerceAtLeast(0)
                        val nx = if (spanX > 0) ((committedLeft - minLeft).toFloat() / spanX.toFloat()).coerceIn(0f, 1f) else 0f
                        val ny = if (spanY > 0) ((committedTop - minTop).toFloat() / spanY.toFloat()).coerceIn(0f, 1f) else 0f
                        setScreenshotOverlayPosition(activity, gameId, nx, ny)
                    }
                    true
                }
                MotionEvent.ACTION_CANCEL -> {
                    screenshotBtnDragging = false
                    v.animate().cancel()
                    v.animate().scaleX(1.0f).scaleY(1.0f).alpha(0.85f).setDuration(100L).start()
                    v.translationX = 0f
                    v.translationY = 0f
                    true
                }
                else -> false
            }
        }
        return btn
    }

    private fun attachDraggableClick(target: View, onClick: () -> Unit) {
        var downRawX = 0f
        var downRawY = 0f
        var startLeft = 0
        var startTop = 0
        var dragging = false
        val touchSlopPx = dp(6)

        fun commitDragPosition(v: View, params: FrameLayout.LayoutParams) {
            val parentW = rootOverlay?.width?.takeIf { it > 0 } ?: activity.resources.displayMetrics.widthPixels
            val parentH = rootOverlay?.height?.takeIf { it > 0 } ?: activity.resources.displayMetrics.heightPixels
            val maxLeft = (parentW - v.width - cutoutRight).coerceAtLeast(cutoutLeft)
            val maxTop = (parentH - v.height - cutoutBottom).coerceAtLeast(cutoutTop)
            val committedLeft = (startLeft + v.translationX).roundToInt().coerceIn(cutoutLeft, maxLeft)
            val committedTop = (startTop + v.translationY).roundToInt().coerceIn(cutoutTop, maxTop)
            v.translationX = 0f
            v.translationY = 0f
            if (params.leftMargin != committedLeft || params.topMargin != committedTop) {
                params.leftMargin = committedLeft
                params.topMargin = committedTop
                v.layoutParams = params
            }
        }

        target.setOnTouchListener { v, event ->
            val params = v.layoutParams as FrameLayout.LayoutParams
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    downRawX = event.rawX
                    downRawY = event.rawY
                    startLeft = params.leftMargin
                    startTop = params.topMargin
                    dragging = false
                    v.alpha = 1.0f
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = event.rawX - downRawX
                    val dy = event.rawY - downRawY
                    if (!dragging && (abs(dx) > touchSlopPx || abs(dy) > touchSlopPx)) {
                        dragging = true
                        userDraggedButton = true
                    }
                    if (dragging) {
                        val parentW = rootOverlay?.width?.takeIf { it > 0 } ?: activity.resources.displayMetrics.widthPixels
                        val parentH = rootOverlay?.height?.takeIf { it > 0 } ?: activity.resources.displayMetrics.heightPixels
                        val maxLeft = (parentW - v.width - cutoutRight).coerceAtLeast(cutoutLeft)
                        val maxTop = (parentH - v.height - cutoutBottom).coerceAtLeast(cutoutTop)
                        val targetLeft = (startLeft + dx).coerceIn(cutoutLeft.toFloat(), maxLeft.toFloat())
                        val targetTop = (startTop + dy).coerceIn(cutoutTop.toFloat(), maxTop.toFloat())
                        v.translationX = targetLeft - startLeft
                        v.translationY = targetTop - startTop
                    }
                    true
                }
                MotionEvent.ACTION_UP -> {
                    v.alpha = 0.84f
                    if (dragging) {
                        commitDragPosition(v, params)
                        dragging = false
                    } else {
                        onClick()
                    }
                    true
                }
                MotionEvent.ACTION_CANCEL -> {
                    v.alpha = 0.84f
                    if (dragging) {
                        commitDragPosition(v, params)
                        dragging = false
                    }
                    true
                }
                else -> false
            }
        }
    }

    private fun showMainMenuDialog() {
        if (activity.isFinishing || activity.isDestroyed) return
        activity.syncSkipAndAutoFromNative()
        val curSpeed = AppSettings.getGameSpeedMult(activity, gameId)
        val entries = mutableListOf<Pair<String, () -> Unit>>()

        entries += "${activity.getString(R.string.ingame_skip)} · ${if (skipLatched) "ON" else "OFF"}" to {
            skipLatched = onToggleSkip()
        }
        if (engine == ElfEngine.AI6WIN) {
            entries += "${activity.getString(R.string.ingame_auto)} · ${if (autoLatched) "ON" else "OFF"}" to {
                autoLatched = onToggleAuto()
            }
            entries += activity.getString(R.string.ingame_backlog) to { onOpenBacklog() }
            entries += "${activity.getString(R.string.ingame_quick_save)} / ${activity.getString(R.string.ingame_quick_load)}" to {
                showQuickSaveLoadDialog()
            }
            entries += "${activity.getString(R.string.ingame_save_menu)} / ${activity.getString(R.string.ingame_load_menu)}" to {
                showSaveLoadMenuDialog()
            }
            entries += "${activity.getString(R.string.ingame_speed)} · ${curSpeed}x" to {
                showSpeedPickerDialog()
            }
            entries += activity.getString(R.string.ingame_config) to { onOpenConfig() }
        } else if (gameId == "isaku" || ElfRuntimeUtils.entryFor(activity, gameId).ai5GameId == "isaku") {
            entries += GamepadBridge.tr(activity, "道具栏", "アイテムウィンドウ", "Item Window") to {
                ElfEngineBridge.pulseSdlKeySafe(ElfEngineBridge.SDLK_SPACE)
            }
            entries += "${activity.getString(R.string.ingame_save_menu)} / ${activity.getString(R.string.ingame_load_menu)}" to {
                showIsakuSaveLoadDialog()
            }
            entries += GamepadBridge.tr(activity, "隐藏对话框", "メッセージ非表示", "Hide Message") to {
                ElfEngineBridge.pulseSdlKeySafe(ElfEngineBridge.SDLK_TAB)
            }
        }

        entries += "${activity.getString(R.string.ingame_toggle_vpad)} · ${if (virtualPadVisible) "ON" else "OFF"}" to {
            virtualPadVisible = onToggleVirtualPad()
        }
        entries += activity.getString(R.string.ingame_gamepad) to { onOpenGamepadConfig() }
        entries += activity.getString(R.string.settings_touch_guide) to { onOpenTouchGuide() }

        val mixerCfg = AudioMixerDialog.load(activity, gameId)
        val mixerLabel = if (mixerCfg.isDefault()) {
            GamepadBridge.tr(activity, "独立混音器", "オーディオミキサー", "Audio Mixer")
        } else if (mixerCfg.isMuted(AudioMixerDialog.MUTE_MASTER)) {
            GamepadBridge.tr(activity, "独立混音器 · 已静音", "オーディオミキサー · 消音", "Audio Mixer · Muted")
        } else {
            GamepadBridge.tr(
                activity,
                "独立混音器 · ${mixerCfg.masterPct}%",
                "オーディオミキサー · ${mixerCfg.masterPct}%",
                "Audio Mixer · ${mixerCfg.masterPct}%"
            )
        }
        entries += mixerLabel to { openAudioMixerDialog() }

        val keepScreenOn = DeveloperConfig.load(activity).keepScreenOn
        entries += "${activity.getString(R.string.settings_keep_screen_on_title)} · ${if (keepScreenOn) "ON" else "OFF"}" to {
            val updated = DeveloperConfig.update(activity) { it.copy(keepScreenOn = !it.keepScreenOn) }
            activity.applyKeepScreenOn()
            Toast.makeText(
                activity,
                if (updated.keepScreenOn) {
                    GamepadBridge.tr(activity, "屏幕常亮已开启", "画面常時点灯 ON", "Keep Screen On: ON")
                } else {
                    GamepadBridge.tr(activity, "屏幕常亮已关闭", "画面常時点灯 OFF", "Keep Screen On: OFF")
                },
                Toast.LENGTH_SHORT
            ).show()
        }

        val aiCfg = activity.currentAiTranslateEffectiveConfig()
        val aiModeShort = if (aiCfg.isInjectMode) {
            GamepadBridge.tr(activity, "注入", "注入", "Inject")
        } else {
            GamepadBridge.tr(activity, "浮窗", "字幕", "Overlay")
        }
        val aiLabel = if (activity.isAiTranslateEnabled()) {
            GamepadBridge.tr(
                activity,
                "AI 翻译 · 开（$aiModeShort）",
                "AI 翻訳 · ON（$aiModeShort）",
                "AI Translate · ON ($aiModeShort)"
            )
        } else {
            GamepadBridge.tr(activity, "AI 翻译 · 关", "AI 翻訳 · OFF", "AI Translate · OFF")
        }
        entries += aiLabel to {
            val updated = activity.toggleAiTranslateEnabled()
            val enabledNow = updated.enabled
            val modeNow = if (updated.isInjectMode) {
                GamepadBridge.tr(activity, "注入", "注入", "Inject")
            } else {
                GamepadBridge.tr(activity, "浮窗", "字幕", "Overlay")
            }
            val msg = when {
                enabledNow && !updated.isReadyToTranslate() ->
                    activity.getString(R.string.ai_translate_overlay_need_setup)
                enabledNow ->
                    GamepadBridge.tr(
                        activity,
                        "AI 翻译已开启（$modeNow）",
                        "AI 翻訳 ON（$modeNow）",
                        "AI Translate ON ($modeNow)"
                    )
                else ->
                    GamepadBridge.tr(activity, "AI 翻译已关闭", "AI 翻訳 OFF", "AI Translate OFF")
            }
            val duration = if (enabledNow && !updated.isReadyToTranslate()) Toast.LENGTH_LONG else Toast.LENGTH_SHORT
            Toast.makeText(activity, msg, duration).show()
        }
        if (activity.isAiOverlayActive()) {
            val transLabel = if (activity.isAiOverlayTransparent()) {
                GamepadBridge.tr(
                    activity,
                    "译文透明模式（仅译文）· 开",
                    "透明字幕モード（訳文のみ）· ON",
                    "Transparent Subtitle · ON"
                )
            } else {
                GamepadBridge.tr(
                    activity,
                    "译文透明模式（仅译文）· 关",
                    "透明字幕モード（訳文のみ）· OFF",
                    "Transparent Subtitle · OFF"
                )
            }
            entries += transLabel to {
                val updated = activity.toggleAiOverlayTransparent()
                Toast.makeText(
                    activity,
                    if (updated.overlayTransparent) {
                        GamepadBridge.tr(activity, "已开启透明模式（仅显示译文）", "透明モードON（訳文のみ表示）", "Transparent mode ON")
                    } else {
                        GamepadBridge.tr(activity, "已关闭透明模式（恢复控制栏）", "透明モードOFF（ツールバー表示）", "Transparent mode OFF")
                    },
                    Toast.LENGTH_SHORT
                ).show()
            }
            val lockLabel = if (activity.isAiOverlayLocked()) {
                GamepadBridge.tr(activity, "译文位置锁定 · 开", "字幕位置ロック · ON", "Subtitle Position Lock · ON")
            } else {
                GamepadBridge.tr(activity, "译文位置锁定 · 关", "字幕位置ロック · OFF", "Subtitle Position Lock · OFF")
            }
            entries += lockLabel to {
                val updated = activity.toggleAiOverlayLocked()
                Toast.makeText(
                    activity,
                    if (updated.overlayLocked) activity.getString(R.string.ai_translate_locked_toast)
                    else activity.getString(R.string.ai_translate_unlocked_toast),
                    Toast.LENGTH_SHORT
                ).show()
            }
        }

        entries += GamepadBridge.tr(
            activity,
            "一键纯净截图",
            "ワンタップクリーンショット",
            "One-Tap Clean Screenshot"
        ) to {
            dismissTrackedDialogs()
            val decor = activity.window?.decorView
            if (decor != null) {
                decor.postDelayed({
                    if (!activity.isFinishing && !activity.isDestroyed) {
                        onScreenshot()
                    }
                }, 120L)
            } else {
                onScreenshot()
            }
        }
        val shotOverlayEnabled = isScreenshotOverlayEnabled(activity, gameId)
        val shotOverlayLabel = if (shotOverlayEnabled) {
            GamepadBridge.tr(activity, "纯净截图悬浮窗 · 开", "スクショ浮遊ボタン · ON", "Screenshot Overlay · ON")
        } else {
            GamepadBridge.tr(activity, "纯净截图悬浮窗 · 关", "スクショ浮遊ボタン · OFF", "Screenshot Overlay · OFF")
        }
        entries += shotOverlayLabel to {
            val next = !isScreenshotOverlayEnabled(activity, gameId)
            setScreenshotOverlayEnabled(activity, gameId, next)
            syncVisibility()
            Toast.makeText(
                activity,
                if (next) {
                    GamepadBridge.tr(activity, "纯净截图悬浮窗已开启", "スクショ浮遊ボタンを表示しました", "Screenshot Overlay ON")
                } else {
                    GamepadBridge.tr(activity, "纯净截图悬浮窗已关闭", "スクショ浮遊ボタンを非表示にしました", "Screenshot Overlay OFF")
                },
                Toast.LENGTH_SHORT
            ).show()
        }
        if (engine == ElfEngine.AI6WIN) {
            entries += activity.getString(R.string.ingame_return_title) to { onReturnToTitle() }
        }
        entries += activity.getString(R.string.ingame_exit) to { onExitGame() }

        showDialogSafely(
            AlertDialog.Builder(themedContext())
                .setTitle("$gameTitle · ${engine.displayName}")
                .setItems(entries.map { it.first }.toTypedArray()) { _, which ->
                    entries[which].second.invoke()
                }
                .setNegativeButton(R.string.cancel, null)
        )
    }

    private fun showQuickSaveLoadDialog() {
        val options = arrayOf(
            activity.getString(R.string.ingame_quick_save),
            activity.getString(R.string.ingame_quick_load)
        )
        showDialogSafely(
            AlertDialog.Builder(themedContext())
                .setTitle("${activity.getString(R.string.ingame_quick_save)} / ${activity.getString(R.string.ingame_quick_load)}")
                .setItems(options) { _, which ->
                    if (which == 0) onQuickSave() else onQuickLoad()
                }
                .setNegativeButton(R.string.cancel, null)
        )
    }

    private fun showSaveLoadMenuDialog() {
        val options = arrayOf(
            activity.getString(R.string.ingame_save_menu),
            activity.getString(R.string.ingame_load_menu)
        )
        showDialogSafely(
            AlertDialog.Builder(themedContext())
                .setTitle("${activity.getString(R.string.ingame_save_menu)} / ${activity.getString(R.string.ingame_load_menu)}")
                .setItems(options) { _, which ->
                    onOpenSaveMenu(which == 0)
                }
                .setNegativeButton(R.string.cancel, null)
        )
    }

    private fun showIsakuSaveLoadDialog() {
        val options = arrayOf(
            activity.getString(R.string.ingame_save_menu),
            activity.getString(R.string.ingame_load_menu)
        )
        showDialogSafely(
            AlertDialog.Builder(themedContext())
                .setTitle("${activity.getString(R.string.ingame_save_menu)} / ${activity.getString(R.string.ingame_load_menu)}")
                .setItems(options) { _, which ->
                    ElfEngineBridge.pulseSdlKeySafe(
                        if (which == 0) ElfEngineBridge.SDLK_s else ElfEngineBridge.SDLK_l
                    )
                }
                .setNegativeButton(R.string.cancel, null)
        )
    }

    private fun showSpeedPickerDialog() {
        val ctx = themedContext()
        val accent = gameAccent()
        val cur = AppSettings.getGameSpeedMult(activity, gameId)

        val row = LinearLayout(ctx).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            setPadding(dp(20), dp(16), dp(20), dp(12))
        }

        var dlgRef: AlertDialog? = null
        for (mult in 1..4) {
            val btn = Button(ctx).apply {
                text = "${mult}x"
                textSize = 15f
                isAllCaps = false
                if (mult == cur) {
                    background = UiKit.accentButtonBackground(ctx, accent, 12f)
                    setTextColor(UiKit.contrastOn(accent))
                } else {
                    UiKit.styleTonalAccentButton(this, accent)
                }
                setOnClickListener {
                    AppSettings.setGameSpeedMult(activity, gameId, mult)
                    refreshSpeedBadge(mult)
                    onSpeedChanged(mult)
                    dlgRef?.dismiss()
                }
            }
            row.addView(btn, LinearLayout.LayoutParams(0, dp(44), 1f).apply {
                if (mult < 4) marginEnd = dp(8)
            })
        }

        dlgRef = showDialogSafely(
            AlertDialog.Builder(ctx)
                .setTitle(R.string.ingame_speed)
                .setView(row)
                .setNegativeButton(R.string.cancel, null)
        )
    }

    private fun openAudioMixerDialog() {
        val initial = AudioMixerDialog.load(activity, gameId)
        AudioMixerDialog.show(
            activity = activity,
            accentColor = gameAccent(),
            initialConfig = initial,
            isLiveSession = true,
            showDialog = { builder, onDismiss -> showDialogSafely(builder, onDismiss) },
            onLivePreview = { cfg -> AudioMixerDialog.applyToEngine(cfg) },
            onSave = { cfg, isReset ->
                val saved = if (isReset) {
                    AudioMixerDialog.reset(activity, gameId)
                } else {
                    AudioMixerDialog.save(activity, gameId, cfg)
                }
                AudioMixerDialog.applyToEngine(saved)
            }
        )
    }
}
