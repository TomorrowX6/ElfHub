package io.github.elfhub

import android.animation.ValueAnimator
import android.annotation.SuppressLint
import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.DashPathEffect
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.MotionEvent
import android.view.VelocityTracker
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup
import android.view.WindowManager
import android.view.accessibility.AccessibilityNodeInfo
import android.view.animation.LinearInterpolator
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import org.libsdl.app.SDLActivity
import java.io.File
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.sin

enum class TouchGuideEngine {
    AI6WIN,
    AI5WIN
}

enum class TouchGestureAnimation(val staticPhase: Float) {
    TAP_AND_DRAG(0.28f),
    TWO_FINGER_TAP(0.36f),
    BACKLOG_SWIPE(0.46f),
    FLOATING_TOOLS(0.54f),
    SYSTEM_BACK(0.50f)
}

data class TouchControlMapping(
    val animation: TouchGestureAnimation,
    val action: String,
    val gesture: String,
    val emphasized: Boolean = false
)

data class TouchGuideSection(
    val engine: TouchGuideEngine,
    val tabLabel: String,
    val items: List<TouchControlMapping>
)

object TouchControlsGuide {

    @JvmStatic
    fun fromGameEngine(engine: ElfEngine): TouchGuideEngine = when (engine) {
        ElfEngine.AI6WIN -> TouchGuideEngine.AI6WIN
        ElfEngine.AI5WIN -> TouchGuideEngine.AI5WIN
    }

    @JvmStatic
    @JvmOverloads
    fun resolveEngine(
        gameDir: File? = null,
        gameId: String? = null,
        engine: ElfEngine? = null
    ): TouchGuideEngine {
        if (engine != null) {
            return fromGameEngine(engine)
        }
        if (gameDir != null && gameDir.isDirectory) {
            GameCatalog.detectEngine(gameDir)?.let { detected ->
                return fromGameEngine(detected)
            }
        }
        val normalizedId = gameId?.trim()?.lowercase().orEmpty()
        if (normalizedId.isNotEmpty()) {
            GameCatalog.findById(normalizedId)?.let { entry ->
                return fromGameEngine(entry.engine)
            }
        }
        return TouchGuideEngine.AI6WIN
    }

    private fun tr(isZh: Boolean, isJa: Boolean, zh: String, ja: String, en: String): String =
        when {
            isZh -> zh
            isJa -> ja
            else -> en
        }

    @JvmStatic
    fun sectionFor(engine: TouchGuideEngine, isZh: Boolean, isJa: Boolean): TouchGuideSection {
        fun t(zh: String, ja: String, en: String) = tr(isZh, isJa, zh, ja, en)
        return when (engine) {
            TouchGuideEngine.AI6WIN -> TouchGuideSection(
                engine = engine,
                tabLabel = "AI6WIN",
                items = listOf(
                    TouchControlMapping(
                        animation = TouchGestureAnimation.TAP_AND_DRAG,
                        action = t("左键 / 移动", "左クリック", "Left Click"),
                        gesture = t("单指点拖", "1本指操作", "1-Finger")
                    ),
                    TouchControlMapping(
                        animation = TouchGestureAnimation.TWO_FINGER_TAP,
                        action = t("右键 / 隐藏", "右クリック", "Right Click"),
                        gesture = t("双指轻点", "2本指タップ", "2-Finger Tap"),
                        emphasized = true
                    ),
                    TouchControlMapping(
                        animation = TouchGestureAnimation.BACKLOG_SWIPE,
                        action = t("回看滚动", "履歴スクロール", "Backlog Scroll"),
                        gesture = t("回看单指滑动", "履歴スワイプ", "Swipe Backlog")
                    ),
                    TouchControlMapping(
                        animation = TouchGestureAnimation.FLOATING_TOOLS,
                        action = t("快捷菜单", "メニュー", "Quick Menu"),
                        gesture = t("悬浮图标", "浮遊アイコン", "Floating Icon")
                    ),
                    TouchControlMapping(
                        animation = TouchGestureAnimation.SYSTEM_BACK,
                        action = t("菜单 / 退出", "メニュー・終了", "Menu / Quit"),
                        gesture = t("系统返回", "戻る", "Back")
                    )
                )
            )

            TouchGuideEngine.AI5WIN -> TouchGuideSection(
                engine = engine,
                tabLabel = "AI5WIN",
                items = listOf(
                    TouchControlMapping(
                        animation = TouchGestureAnimation.TAP_AND_DRAG,
                        action = t("左键 / 确认", "左クリック", "Left Click"),
                        gesture = t("单指点拖", "1本指操作", "1-Finger")
                    ),
                    TouchControlMapping(
                        animation = TouchGestureAnimation.TWO_FINGER_TAP,
                        action = t("右键 / 菜单", "右クリック", "Right Click"),
                        gesture = t("双指轻点", "2本指タップ", "2-Finger Tap"),
                        emphasized = true
                    ),
                    TouchControlMapping(
                        animation = TouchGestureAnimation.FLOATING_TOOLS,
                        action = t("虚拟手柄", "仮想パッド", "Virtual Pad"),
                        gesture = t("悬浮图标", "浮遊アイコン", "Floating Icon")
                    ),
                    TouchControlMapping(
                        animation = TouchGestureAnimation.SYSTEM_BACK,
                        action = t("菜单 / 退出", "メニュー・終了", "Menu / Quit"),
                        gesture = t("系统返回", "戻る", "Back")
                    )
                )
            )
        }
    }

    @JvmStatic
    fun dialogTitle(isZh: Boolean, isJa: Boolean): String =
        tr(isZh, isJa, "触屏操作说明", "タッチ操作ガイド", "Touch Controls Guide")

    private fun isDarkColor(color: Int): Boolean {
        val lum = 0.299 * Color.red(color) + 0.587 * Color.green(color) + 0.114 * Color.blue(color)
        return lum < 128.0
    }

    fun showDialog(
        activity: Activity,
        initialEngine: TouchGuideEngine? = null,
        accentColor: Int? = null,
        immersiveFullscreen: Boolean = false,
        onDialogCreated: ((AlertDialog) -> Unit)? = null
    ): AlertDialog {
        val themedCtx: Context = AppSettings.wrapDialogContext(activity)
        val locale = AppSettings.resolveLocale(activity)
        val isZh = locale.language.startsWith("zh")
        val isJa = locale.language.startsWith("ja")
        val dm = themedCtx.resources.displayMetrics
        val density = dm.density
        fun dp(v: Int): Int = (v * density).toInt()

        val rawAccent = accentColor ?: UiKit.primaryColor(themedCtx)
        val accent = UiKit.accentOnSurface(themedCtx, rawAccent)
        val onAccent = UiKit.contrastOn(accent)
        val textPrimary = themedCtx.getColor(R.color.ui_text_primary)
        val textSecondary = themedCtx.getColor(R.color.ui_text_secondary)
        val surfaceBg = UiKit.surfaceColor(themedCtx)
        val cardTonalBg = UiKit.btnTonalColor(themedCtx)
        val outlineColor = themedCtx.getColor(R.color.ui_outline)
        val dividerColor = themedCtx.getColor(R.color.ui_divider)
        val isDark = isDarkColor(surfaceBg)

        val screenHeightDp = dm.heightPixels / density
        val compactHeight = screenHeightDp < 460f
        val stageHeightPx = dp(if (compactHeight) 142 else 192)

        var selectedEngine = initialEngine ?: TouchGuideEngine.AI6WIN
        var currentPage = 0
        var pageCount = 0

        val engines = listOf(
            TouchGuideEngine.AI6WIN,
            TouchGuideEngine.AI5WIN
        )

        val outerScroll = ScrollView(themedCtx).apply {
            isVerticalScrollBarEnabled = false
            overScrollMode = View.OVER_SCROLL_IF_CONTENT_SCROLLS
        }
        val root = LinearLayout(themedCtx).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(8), dp(16), dp(6))
        }
        outerScroll.addView(root)

        val tabBar = LinearLayout(themedCtx).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(3), dp(3), dp(3), dp(3))
            background = GradientDrawable().apply {
                cornerRadius = dp(12).toFloat()
                setColor(cardTonalBg)
                setStroke(dp(1).coerceAtLeast(1), dividerColor)
            }
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                bottomMargin = dp(if (compactHeight) 10 else 14)
            }
        }
        root.addView(tabBar)

        lateinit var updateNavControls: () -> Unit
        val pager = GestureSnapPager(themedCtx) { pageIdx ->
            if (currentPage != pageIdx) {
                currentPage = pageIdx
                updateNavControls()
            }
        }.apply {
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
        }
        root.addView(pager)

        val navRow = LinearLayout(themedCtx).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = dp(if (compactHeight) 8 else 12)
                bottomMargin = dp(2)
            }
        }

        fun makeNavButton(symbol: String, desc: String, onTap: () -> Unit): TextView = TextView(themedCtx).apply {
            text = symbol
            contentDescription = desc
            gravity = Gravity.CENTER
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 18f)
            setTextColor(textPrimary)
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(cardTonalBg)
            }
            isClickable = true
            isFocusable = true
            layoutParams = LinearLayout.LayoutParams(dp(40), dp(40))
            setOnClickListener { onTap() }
        }

        val prevBtn = makeNavButton("‹", tr(isZh, isJa, "上一页", "前のページ", "Previous Page")) {
            if (currentPage > 0) {
                currentPage -= 1
                pager.scrollToPage(currentPage, animated = true)
                updateNavControls()
            }
        }
        val dotsRow = object : LinearLayout(themedCtx) {
            override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
                val count = childCount
                if (count > 0 && MeasureSpec.getMode(widthMeasureSpec) != MeasureSpec.UNSPECIFIED) {
                    val availWidth = (MeasureSpec.getSize(widthMeasureSpec) - paddingLeft - paddingRight)
                        .coerceAtLeast(1)
                    val slotW = minOf(dp(28), availWidth / count).coerceAtLeast(1)
                    val activeCapW = minOf(dp(20), (slotW - dp(2)).coerceAtLeast(dp(6))).coerceAtMost(slotW)
                    val inactiveCapW = minOf(dp(6), slotW)
                    for (i in 0 until count) {
                        val holder = getChildAt(i)
                        val hlp = holder.layoutParams
                        if (hlp != null && hlp.width != slotW) {
                            hlp.width = slotW
                        }
                        if (holder is FrameLayout && holder.childCount > 0) {
                            val cap = holder.getChildAt(0)
                            val clp = cap.layoutParams
                            val wantW = if (holder.isSelected) activeCapW else inactiveCapW
                            if (clp != null && clp.width != wantW) {
                                clp.width = wantW
                            }
                        }
                    }
                }
                super.onMeasure(widthMeasureSpec, heightMeasureSpec)
            }
        }.apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            layoutParams = LinearLayout.LayoutParams(
                0,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                1f
            ).apply {
                marginStart = dp(6)
                marginEnd = dp(6)
            }
        }
        val nextBtn = makeNavButton("›", tr(isZh, isJa, "下一页", "次のページ", "Next Page")) {
            if (currentPage < pageCount - 1) {
                currentPage += 1
                pager.scrollToPage(currentPage, animated = true)
                updateNavControls()
            }
        }
        navRow.addView(prevBtn)
        navRow.addView(dotsRow)
        navRow.addView(nextBtn)
        root.addView(navRow)

        val dotCapsules = mutableListOf<View>()
        val dotHolders = mutableListOf<FrameLayout>()
        val stageViews = mutableListOf<TouchGestureAnimationView>()
        val tabViews = mutableMapOf<TouchGuideEngine, TextView>()

        fun styleTabs() {
            for ((eng, tv) in tabViews) {
                val active = (eng == selectedEngine)
                tv.setTextColor(if (active) onAccent else textSecondary)
                tv.setTypeface(null, if (active) Typeface.BOLD else Typeface.NORMAL)
                tv.background = GradientDrawable().apply {
                    cornerRadius = dp(9).toFloat()
                    setColor(if (active) accent else Color.TRANSPARENT)
                }
            }
        }

        updateNavControls = {
            prevBtn.isEnabled = currentPage > 0
            prevBtn.alpha = if (currentPage > 0) 1f else 0.28f
            nextBtn.isEnabled = currentPage < pageCount - 1
            nextBtn.alpha = if (currentPage < pageCount - 1) 1f else 0.28f

            for ((idx, stage) in stageViews.withIndex()) {
                stage.setPageActive(idx == currentPage)
            }

            for ((idx, capsule) in dotCapsules.withIndex()) {
                val active = (idx == currentPage)
                dotHolders.getOrNull(idx)?.isSelected = active
                val lp = capsule.layoutParams as FrameLayout.LayoutParams
                lp.width = dp(if (active) 20 else 6)
                lp.height = dp(6)
                capsule.layoutParams = lp
                capsule.background = GradientDrawable().apply {
                    cornerRadius = dp(3).toFloat()
                    setColor(if (active) accent else UiKit.withAlpha(textSecondary, 72))
                }
            }
        }

        fun buildPage(item: TouchControlMapping): View {
            val pageWrap = LinearLayout(themedCtx).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_HORIZONTAL
                setPadding(dp(2), 0, dp(2), 0)
            }

            val card = LinearLayout(themedCtx).apply {
                orientation = LinearLayout.VERTICAL
                gravity = Gravity.CENTER_HORIZONTAL
                setPadding(dp(12), dp(12), dp(12), dp(if (compactHeight) 12 else 18))
                background = GradientDrawable().apply {
                    cornerRadius = dp(20).toFloat()
                    setColor(surfaceBg)
                    setStroke(dp(1).coerceAtLeast(1), outlineColor)
                }
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                )
            }

            val stageView = TouchGestureAnimationView(
                context = themedCtx,
                kind = item.animation,
                accentColor = accent,
                isDark = isDark
            ).apply {
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    stageHeightPx
                )
            }
            stageViews.add(stageView)
            card.addView(stageView)

            val actionTv = TextView(themedCtx).apply {
                text = item.action
                gravity = Gravity.CENTER
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
                setTextColor(textPrimary)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, if (compactHeight) 16f else 18f)
                setTypeface(null, Typeface.BOLD)
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    topMargin = dp(if (compactHeight) 10 else 16)
                }
            }
            card.addView(actionTv)

            val gesturePill = TextView(themedCtx).apply {
                text = item.gesture
                gravity = Gravity.CENTER
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
                setTextColor(if (item.emphasized) accent else textSecondary)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
                setTypeface(null, if (item.emphasized) Typeface.BOLD else Typeface.NORMAL)
                setPadding(dp(12), dp(4), dp(12), dp(4))
                background = GradientDrawable().apply {
                    cornerRadius = dp(100).toFloat()
                    setColor(if (item.emphasized) UiKit.withAlpha(accent, if (isDark) 42 else 28) else cardTonalBg)
                }
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    topMargin = dp(if (compactHeight) 6 else 8)
                }
            }
            card.addView(gesturePill)

            pageWrap.addView(card)
            return pageWrap
        }

        fun renderSection() {
            val section = sectionFor(selectedEngine, isZh, isJa)
            currentPage = 0
            pageCount = section.items.size
            stageViews.clear()
            pager.setPages(section.items.map { buildPage(it) })

            dotsRow.removeAllViews()
            dotCapsules.clear()
            dotHolders.clear()
            val totalPages = section.items.size
            for (idx in section.items.indices) {
                val capsule = View(themedCtx).apply {
                    layoutParams = FrameLayout.LayoutParams(dp(6), dp(6), Gravity.CENTER)
                }
                val holder = FrameLayout(themedCtx).apply {
                    isClickable = true
                    isFocusable = true
                    contentDescription = tr(
                        isZh,
                        isJa,
                        "第 ${idx + 1} / $totalPages 页",
                        "${idx + 1} / $totalPages ページ",
                        "Page ${idx + 1} of $totalPages"
                    )
                    layoutParams = LinearLayout.LayoutParams(dp(28), dp(44))
                    addView(capsule)
                    setOnClickListener {
                        if (currentPage != idx) {
                            currentPage = idx
                            pager.scrollToPage(idx, animated = true)
                            updateNavControls()
                        }
                    }
                }
                dotCapsules.add(capsule)
                dotHolders.add(holder)
                dotsRow.addView(holder)
            }
            updateNavControls()
        }

        for (eng in engines) {
            val sec = sectionFor(eng, isZh, isJa)
            val tv = TextView(themedCtx).apply {
                text = sec.tabLabel
                gravity = Gravity.CENTER
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
                setPadding(dp(6), dp(7), dp(6), dp(7))
                isClickable = true
                isFocusable = true
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                setOnClickListener {
                    if (selectedEngine != eng) {
                        selectedEngine = eng
                        styleTabs()
                        renderSection()
                    }
                }
            }
            tabViews[eng] = tv
            tabBar.addView(tv)
        }

        styleTabs()
        renderSection()

        val dialog = AlertDialog.Builder(themedCtx)
            .setTitle(dialogTitle(isZh, isJa))
            .setView(outerScroll)
            .setPositiveButton(R.string.ok, null)
            .create()
        if (immersiveFullscreen) {
            dialog.window?.addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE)
        }
        dialog.show()
        if (immersiveFullscreen) {
            dialog.window?.let { win ->
                SDLActivity.applyWindowFullscreenStyle(win, true)
                win.clearFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE)
            }
        }
        UiKit.tintAlertDialog(dialog, rawAccent)
        dialog.window?.let { win ->
            val maxDialogWidth = dp(480)
            val targetWidth = min((dm.widthPixels * 0.92f).toInt(), maxDialogWidth)
            win.setLayout(targetWidth, ViewGroup.LayoutParams.WRAP_CONTENT)
        }
        onDialogCreated?.invoke(dialog)
        return dialog
    }
}

@SuppressLint("ViewConstructor")
private class GestureSnapPager(
    context: Context,
    private val onPageSelected: (Int) -> Unit
) : HorizontalScrollView(context) {

    private val track = LinearLayout(context).apply {
        orientation = LinearLayout.HORIZONTAL
    }
    private val minFlingVelocity = ViewConfiguration.get(context).scaledMinimumFlingVelocity
    private var velocityTracker: VelocityTracker? = null
    private var activePage = 0
    private var downScrollX = 0
    private var isTouching = false
    private val settleSyncRunnable = Runnable {
        val count = track.childCount
        val pageW = width
        if (count <= 0 || pageW <= 0 || isTouching) return@Runnable
        val nearest = (scrollX.toFloat() / pageW).roundToInt().coerceIn(0, count - 1)
        if (scrollX != nearest * pageW) {
            smoothScrollTo(nearest * pageW, 0)
        }
        if (activePage != nearest) {
            activePage = nearest
            onPageSelected(nearest)
        }
    }

    init {
        isHorizontalScrollBarEnabled = false
        overScrollMode = OVER_SCROLL_NEVER
        addView(
            track,
            LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        )
    }

    fun setPages(pages: List<View>) {
        removeCallbacks(settleSyncRunnable)
        track.removeAllViews()
        activePage = 0
        val pageWidth = width
        for (page in pages) {
            val lp = LinearLayout.LayoutParams(
                if (pageWidth > 0) pageWidth else ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
            track.addView(page, lp)
        }
        scrollTo(0, 0)
        requestLayout()
    }

    fun scrollToPage(index: Int, animated: Boolean) {
        val count = track.childCount
        if (count == 0) return
        val clamped = index.coerceIn(0, count - 1)
        activePage = clamped
        val targetX = clamped * width
        if (animated) {
            smoothScrollTo(targetX, 0)
        } else {
            scrollTo(targetX, 0)
        }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val availWidth = MeasureSpec.getSize(widthMeasureSpec) - paddingLeft - paddingRight
        if (availWidth > 0) {
            for (i in 0 until track.childCount) {
                val child = track.getChildAt(i)
                val lp = child.layoutParams
                if (lp.width != availWidth) {
                    lp.width = availWidth
                    child.layoutParams = lp
                }
            }
        }
        super.onMeasure(widthMeasureSpec, heightMeasureSpec)
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        if (w > 0 && w != oldw) {
            post { scrollTo(activePage * w, 0) }
        }
    }

    override fun onInterceptTouchEvent(ev: MotionEvent): Boolean {
        if (ev.actionMasked == MotionEvent.ACTION_DOWN) {
            downScrollX = scrollX
        }
        return super.onInterceptTouchEvent(ev)
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(ev: MotionEvent): Boolean {
        val count = track.childCount
        if (count <= 1 || width <= 0) return super.onTouchEvent(ev)

        if (velocityTracker == null) {
            velocityTracker = VelocityTracker.obtain()
        }
        velocityTracker?.addMovement(ev)

        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                isTouching = true
                removeCallbacks(settleSyncRunnable)
                downScrollX = scrollX
            }
            MotionEvent.ACTION_MOVE -> {
                isTouching = true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                isTouching = false
                velocityTracker?.computeCurrentVelocity(1000)
                val vx = velocityTracker?.xVelocity ?: 0f
                velocityTracker?.recycle()
                velocityTracker = null

                val handled = super.onTouchEvent(ev)
                val pageW = width
                val basePage = (downScrollX.toFloat() / pageW).roundToInt().coerceIn(0, count - 1)
                val deltaX = scrollX - downScrollX
                val target = when {
                    abs(vx) >= minFlingVelocity * 1.4f -> if (vx < 0f) basePage + 1 else basePage - 1
                    abs(deltaX) > pageW * 0.22f -> if (deltaX > 0) basePage + 1 else basePage - 1
                    else -> (scrollX.toFloat() / pageW).roundToInt()
                }.coerceIn(0, count - 1)

                activePage = target
                smoothScrollTo(target * pageW, 0)
                onPageSelected(target)
                return handled || true
            }
        }
        return super.onTouchEvent(ev)
    }

    override fun performAccessibilityAction(action: Int, arguments: Bundle?): Boolean {
        val count = track.childCount
        if (count > 1 && width > 0) {
            when (action) {
                AccessibilityNodeInfo.ACTION_SCROLL_FORWARD -> {
                    val next = (activePage + 1).coerceAtMost(count - 1)
                    if (next != activePage) {
                        scrollToPage(next, animated = true)
                        onPageSelected(next)
                        return true
                    }
                    return false
                }
                AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD -> {
                    val prev = (activePage - 1).coerceAtLeast(0)
                    if (prev != activePage) {
                        scrollToPage(prev, animated = true)
                        onPageSelected(prev)
                        return true
                    }
                    return false
                }
            }
        }
        return super.performAccessibilityAction(action, arguments)
    }

    override fun pageScroll(direction: Int): Boolean {
        val count = track.childCount
        if (count > 1 && width > 0) {
            val delta = if (direction == FOCUS_RIGHT) 1 else -1
            val target = (activePage + delta).coerceIn(0, count - 1)
            if (target != activePage) {
                scrollToPage(target, animated = true)
                onPageSelected(target)
                return true
            }
            return false
        }
        return super.pageScroll(direction)
    }

    override fun onScrollChanged(l: Int, t: Int, oldl: Int, oldt: Int) {
        super.onScrollChanged(l, t, oldl, oldt)
        if (!isTouching && width > 0 && track.childCount > 1) {
            removeCallbacks(settleSyncRunnable)
            postDelayed(settleSyncRunnable, 120L)
        }
    }

    override fun fling(velocityX: Int) {
        // Handled cleanly by snap-to-page on ACTION_UP
    }

    override fun onDetachedFromWindow() {
        removeCallbacks(settleSyncRunnable)
        velocityTracker?.recycle()
        velocityTracker = null
        super.onDetachedFromWindow()
    }
}

private class TouchGestureAnimationView(
    context: Context,
    private val kind: TouchGestureAnimation,
    private val accentColor: Int,
    private val isDark: Boolean
) : View(context) {

    private var phase: Float = kind.staticPhase
    private var animator: ValueAnimator? = null
    private var pageActive: Boolean = false

    fun setPageActive(active: Boolean) {
        if (pageActive == active) return
        pageActive = active
        if (active && isAttachedToWindow && visibility == VISIBLE) {
            phase = if (ValueAnimator.areAnimatorsEnabled()) 0f else kind.staticPhase
            startAnim()
        } else {
            stopAnim()
            phase = kind.staticPhase
            invalidate()
        }
    }

    private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val strokePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeCap = Paint.Cap.ROUND
        strokeJoin = Paint.Join.ROUND
    }
    private val dashedPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeCap = Paint.Cap.ROUND
    }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        textAlign = Paint.Align.CENTER
        typeface = Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD)
    }

    private var cachedDashUnit = -1f
    private val stageRect = RectF()
    private val screenRect = RectF()
    private val tmpRect = RectF()
    private val subRect = RectF()
    private val clipPath = Path()
    private val tmpPath = Path()

    private val stageBg = if (isDark) Color.parseColor("#11141B") else Color.parseColor("#ECEFF6")
    private val screenFill = if (isDark) Color.parseColor("#1C212F") else Color.parseColor("#FFFFFF")
    private val screenBorder = if (isDark) Color.argb(46, 255, 255, 255) else Color.argb(28, 20, 26, 42)
    private val subtleUi = if (isDark) Color.argb(38, 255, 255, 255) else Color.argb(30, 24, 32, 54)
    private val subtleUiStrong = if (isDark) Color.argb(80, 255, 255, 255) else Color.argb(66, 24, 32, 54)
    private val mouseOutline = if (isDark) Color.argb(150, 232, 236, 246) else Color.argb(150, 44, 52, 74)
    private val mouseBg = if (isDark) Color.argb(215, 22, 26, 36) else Color.argb(235, 255, 255, 255)

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        startAnim()
    }

    override fun onDetachedFromWindow() {
        stopAnim()
        super.onDetachedFromWindow()
    }

    override fun onVisibilityChanged(changedView: View, visibility: Int) {
        super.onVisibilityChanged(changedView, visibility)
        if (visibility == VISIBLE && isAttachedToWindow) {
            startAnim()
        } else {
            stopAnim()
        }
    }

    private fun startAnim() {
        if (!pageActive || !ValueAnimator.areAnimatorsEnabled()) {
            phase = kind.staticPhase
            invalidate()
            return
        }
        if (animator?.isRunning == true) return
        animator = ValueAnimator.ofFloat(0f, 1f).apply {
            duration = 2600L
            repeatCount = ValueAnimator.INFINITE
            interpolator = LinearInterpolator()
            addUpdateListener { va ->
                phase = va.animatedValue as Float
                invalidate()
            }
            start()
        }
    }

    private fun stopAnim() {
        animator?.cancel()
        animator = null
    }

    private fun clamp01(v: Float): Float = v.coerceIn(0f, 1f)
    private fun seg(t: Float, start: Float, end: Float): Float =
        if (end <= start) 0f else clamp01((t - start) / (end - start))
    private fun easeOut(x: Float): Float = 1f - (1f - clamp01(x)).pow(3)
    private fun easeInOut(x: Float): Float {
        val c = clamp01(x)
        return if (c < 0.5f) 4f * c * c * c else 1f - (-2f * c + 2f).pow(3) / 2f
    }
    private fun pulse(t: Float, start: Float, end: Float): Float {
        val s = seg(t, start, end)
        return if (s <= 0f || s >= 1f) 0f else sin(s * PI.toFloat())
    }
    private fun withAlpha(color: Int, alphaFraction: Float): Int =
        Color.argb((clamp01(alphaFraction) * 255f).toInt(), Color.red(color), Color.green(color), Color.blue(color))

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0f || h <= 0f) return

        val u = min(w / 180f, h / 112f)
        if (abs(cachedDashUnit - u) > 0.05f) {
            cachedDashUnit = u
            dashedPaint.pathEffect = DashPathEffect(floatArrayOf(3.2f * u, 3.2f * u), 0f)
        }

        stageRect.set(0f, 0f, w, h)
        fillPaint.color = stageBg
        canvas.drawRoundRect(stageRect, 14f * u, 14f * u, fillPaint)

        val targetW = min(w * 0.84f, h * 0.78f * 1.62f)
        val targetH = targetW / 1.62f
        val sx = (w - targetW) / 2f
        val sy = (h - targetH) / 2f
        screenRect.set(sx, sy, sx + targetW, sy + targetH)
        val scrR = 9f * u
        val t = phase

        when (kind) {
            TouchGestureAnimation.TAP_AND_DRAG -> drawTapAndDrag(canvas, scrR, u, t)
            TouchGestureAnimation.TWO_FINGER_TAP -> drawTwoFingerTap(canvas, scrR, u, t)
            TouchGestureAnimation.BACKLOG_SWIPE -> drawBacklogSwipe(canvas, scrR, u, t)
            TouchGestureAnimation.FLOATING_TOOLS -> drawFloatingTools(canvas, scrR, u, t)
            TouchGestureAnimation.SYSTEM_BACK -> drawSystemBack(canvas, scrR, u, t)
        }
    }

    private fun drawStandardScreen(canvas: Canvas, scrR: Float, u: Float, drawDialogHint: Boolean = true) {
        fillPaint.color = screenFill
        canvas.drawRoundRect(screenRect, scrR, scrR, fillPaint)
        if (drawDialogHint) {
            tmpRect.set(
                screenRect.left + screenRect.width() * 0.08f,
                screenRect.bottom - screenRect.height() * 0.24f,
                screenRect.right - screenRect.width() * 0.08f,
                screenRect.bottom - screenRect.height() * 0.08f
            )
            fillPaint.color = subtleUi
            canvas.drawRoundRect(tmpRect, 3.2f * u, 3.2f * u, fillPaint)
        }
        strokePaint.color = screenBorder
        strokePaint.strokeWidth = 1f * u
        canvas.drawRoundRect(screenRect, scrR, scrR, strokePaint)
    }

    private fun drawFinger(canvas: Canvas, x: Float, y: Float, press: Float, ripple: Float, alpha: Float, u: Float) {
        val a = clamp01(alpha)
        if (a <= 0.01f) return
        val p = clamp01(press)

        if (ripple > 0.01f && ripple < 0.99f) {
            val r = (7f + 16f * easeOut(ripple)) * u
            val ra = a * 0.68f * (1f - ripple).pow(1.4f)
            strokePaint.color = withAlpha(accentColor, ra)
            strokePaint.strokeWidth = (1.8f - 0.9f * ripple) * u
            canvas.drawCircle(x, y, r, strokePaint)
        }

        fillPaint.color = withAlpha(accentColor, a * (0.18f + 0.16f * p))
        canvas.drawCircle(x, y, (11.2f - 1.2f * p) * u, fillPaint)

        val coreR = (6f - 0.8f * p) * u
        fillPaint.color = withAlpha(accentColor, a * 0.96f)
        canvas.drawCircle(x, y, coreR, fillPaint)
        strokePaint.color = withAlpha(Color.WHITE, a * 0.92f)
        strokePaint.strokeWidth = 1.4f * u
        canvas.drawCircle(x, y, coreR - 0.6f * u, strokePaint)
    }

    // highlight: 0=none, 1=left, 2=right, 3=wheel
    private fun drawMicroMouse(canvas: Canvas, cx: Float, cy: Float, highlight: Int, intensity: Float, u: Float) {
        val mw = 15f * u
        val mh = 21.5f * u
        val mr = 7f * u
        val left = cx - mw / 2f
        val top = cy - mh / 2f
        tmpRect.set(left, top, left + mw, top + mh)

        if (intensity > 0.05f) {
            fillPaint.color = withAlpha(accentColor, 0.20f * intensity)
            subRect.set(left - 2.2f * u, top - 2.2f * u, left + mw + 2.2f * u, top + mh + 2.2f * u)
            canvas.drawRoundRect(subRect, mr + 2.2f * u, mr + 2.2f * u, fillPaint)
        }

        fillPaint.color = mouseBg
        canvas.drawRoundRect(tmpRect, mr, mr, fillPaint)

        clipPath.reset()
        clipPath.addRoundRect(tmpRect, mr, mr, Path.Direction.CW)
        canvas.save()
        canvas.clipPath(clipPath)
        val splitY = top + mh * 0.44f
        if (highlight == 1) {
            fillPaint.color = withAlpha(accentColor, 0.30f + 0.70f * intensity)
            canvas.drawRect(left, top, cx, splitY, fillPaint)
        } else if (highlight == 2) {
            fillPaint.color = withAlpha(accentColor, 0.30f + 0.70f * intensity)
            canvas.drawRect(cx, top, left + mw, splitY, fillPaint)
        }
        canvas.restore()

        strokePaint.color = if (intensity > 0.2f) withAlpha(accentColor, 0.65f + 0.35f * intensity) else mouseOutline
        strokePaint.strokeWidth = 1.2f * u
        canvas.drawRoundRect(tmpRect, mr, mr, strokePaint)
        canvas.drawLine(left + 0.5f * u, splitY, left + mw - 0.5f * u, splitY, strokePaint)
        canvas.drawLine(cx, top + 0.5f * u, cx, splitY, strokePaint)

        if (highlight == 3) {
            val wheelH = 5.5f * u
            val wheelW = 3f * u
            fillPaint.color = withAlpha(accentColor, 0.45f + 0.55f * intensity)
            subRect.set(cx - wheelW / 2f, top + 2.5f * u, cx + wheelW / 2f, top + 2.5f * u + wheelH)
            canvas.drawRoundRect(subRect, 1.5f * u, 1.5f * u, fillPaint)
        }
    }

    private fun drawTapAndDrag(canvas: Canvas, scrR: Float, u: Float, t: Float) {
        drawStandardScreen(canvas, scrR, u)
        val sx = screenRect.left + screenRect.width() * 0.26f
        val sy = screenRect.top + screenRect.height() * 0.58f
        val ex = screenRect.left + screenRect.width() * 0.66f
        val ey = screenRect.top + screenRect.height() * 0.40f

        val move = easeInOut(seg(t, 0.38f, 0.78f))
        val fx = sx + (ex - sx) * move
        val fy = sy + (ey - sy) * move - sin(move * PI.toFloat()) * screenRect.height() * 0.08f
        val alpha = easeOut(seg(t, 0.0f, 0.10f)) * (1f - seg(t, 0.82f, 0.96f))
        val press = if (t < 0.38f) pulse(t, 0.06f, 0.34f) else 0.75f * (1f - seg(t, 0.78f, 0.88f))
        val ripple = seg(t, 0.14f, 0.40f)
        val clickGlow = pulse(t, 0.12f, 0.42f)

        if (move > 0.03f) {
            dashedPaint.color = withAlpha(accentColor, 0.48f * alpha)
            dashedPaint.strokeWidth = 2f * u
            tmpPath.reset()
            tmpPath.moveTo(sx, sy)
            val mx = (sx + fx) / 2f
            val my = (sy + fy) / 2f - sin(move * PI.toFloat()) * screenRect.height() * 0.06f
            tmpPath.quadTo(mx, my, fx, fy)
            canvas.drawPath(tmpPath, dashedPaint)
        }

        drawMicroMouse(canvas, screenRect.right - 15f * u, screenRect.top + 17f * u, 1, clickGlow, u)
        drawFinger(canvas, fx, fy, press, ripple, alpha, u)
    }

    private fun drawTwoFingerTap(canvas: Canvas, scrR: Float, u: Float, t: Float) {
        drawStandardScreen(canvas, scrR, u)
        val alpha = easeOut(seg(t, 0.02f, 0.12f)) * (1f - seg(t, 0.74f, 0.92f))
        val p1 = pulse(t, 0.08f, 0.46f)
        val p2 = pulse(t, 0.12f, 0.50f)
        val r1 = seg(t, 0.16f, 0.56f)
        val r2 = seg(t, 0.20f, 0.60f)
        val glow = pulse(t, 0.16f, 0.60f)

        val x1 = screenRect.left + screenRect.width() * 0.34f
        val y1 = screenRect.top + screenRect.height() * 0.56f
        val x2 = screenRect.left + screenRect.width() * 0.56f
        val y2 = screenRect.top + screenRect.height() * 0.46f

        drawMicroMouse(canvas, screenRect.right - 15f * u, screenRect.top + 17f * u, 2, glow, u)
        drawFinger(canvas, x1, y1, p1, r1, alpha, u)
        drawFinger(canvas, x2, y2, p2, r2, alpha, u)
    }

    private fun drawBacklogSwipe(canvas: Canvas, scrR: Float, u: Float, t: Float) {
        drawStandardScreen(canvas, scrR, u, drawDialogHint = false)

        val up = easeInOut(seg(t, 0.14f, 0.48f))
        val down = easeInOut(seg(t, 0.52f, 0.84f))
        val travel = up - down
        val alpha = easeOut(seg(t, 0.02f, 0.12f)) * (1f - seg(t, 0.86f, 0.97f))
        val wheelGlow = maxOf(pulse(t, 0.14f, 0.48f), pulse(t, 0.52f, 0.84f))

        clipPath.reset()
        clipPath.addRoundRect(screenRect, scrR, scrR, Path.Direction.CW)
        canvas.save()
        canvas.clipPath(clipPath)
        val scrollOffset = -travel * 15f * u
        for (i in 0..4) {
            val rowY = screenRect.top + (11f + i * 14f) * u + scrollOffset
            val barW = screenRect.width() * (if (i % 2 == 0) 0.54f else 0.40f)
            tmpRect.set(screenRect.left + 11f * u, rowY, screenRect.left + 11f * u + barW, rowY + 5.4f * u)
            fillPaint.color = if (i == 2) withAlpha(accentColor, 0.26f) else subtleUi
            canvas.drawRoundRect(tmpRect, 2.7f * u, 2.7f * u, fillPaint)
        }
        canvas.restore()

        val yStart = screenRect.top + screenRect.height() * 0.68f
        val yEnd = screenRect.top + screenRect.height() * 0.30f
        val fy = yStart + (yEnd - yStart) * travel
        val cx = screenRect.left + screenRect.width() * 0.48f

        strokePaint.color = withAlpha(accentColor, 0.36f * alpha)
        strokePaint.strokeWidth = 1.9f * u
        canvas.drawLine(cx, yStart, cx, fy, strokePaint)

        drawMicroMouse(canvas, screenRect.right - 15f * u, screenRect.top + 17f * u, 3, wheelGlow, u)
        drawFinger(canvas, cx, fy, 0.7f, 0f, alpha, u)
    }

    private fun drawFloatingTools(canvas: Canvas, scrR: Float, u: Float, t: Float) {
        drawStandardScreen(canvas, scrR, u, drawDialogHint = false)

        val orbX = screenRect.left + 14f * u
        val orbY = screenRect.top + 14f * u
        val tapGlow = pulse(t, 0.10f, 0.42f)
        fillPaint.color = withAlpha(accentColor, 0.25f + 0.65f * tapGlow)
        canvas.drawCircle(orbX, orbY, 6.5f * u, fillPaint)
        strokePaint.color = withAlpha(accentColor, 0.85f)
        strokePaint.strokeWidth = 1.2f * u
        canvas.drawCircle(orbX, orbY, 6.5f * u, strokePaint)

        val padVis = easeOut(seg(t, 0.26f, 0.44f)) * (1f - seg(t, 0.80f, 0.94f))
        if (padVis > 0.02f) {
            val dCx = screenRect.left + 23f * u
            val dCy = screenRect.bottom - 19f * u
            val arm = 9.5f * u * (0.8f + 0.2f * padVis)
            val thick = 3.6f * u
            fillPaint.color = withAlpha(subtleUiStrong, padVis)
            subRect.set(dCx - arm, dCy - thick / 2f, dCx + arm, dCy + thick / 2f)
            canvas.drawRoundRect(subRect, 1.8f * u, 1.8f * u, fillPaint)
            subRect.set(dCx - thick / 2f, dCy - arm, dCx + thick / 2f, dCy + arm)
            canvas.drawRoundRect(subRect, 1.8f * u, 1.8f * u, fillPaint)

            val rCx = screenRect.right - 21f * u
            val rCy = screenRect.bottom - 19f * u
            val rRad = 9f * u * (0.8f + 0.2f * padVis)
            fillPaint.color = withAlpha(accentColor, 0.28f * padVis)
            canvas.drawCircle(rCx, rCy, rRad, fillPaint)
            strokePaint.color = withAlpha(accentColor, 0.90f * padVis)
            strokePaint.strokeWidth = 1.3f * u
            canvas.drawCircle(rCx, rCy, rRad, strokePaint)
            textPaint.color = withAlpha(accentColor, padVis)
            textPaint.textSize = 8.5f * u
            canvas.drawText("R", rCx, rCy + 3f * u, textPaint)
        }

        val fingerAlpha = easeOut(seg(t, 0.02f, 0.12f)) * (1f - seg(t, 0.50f, 0.66f))
        drawFinger(canvas, orbX, orbY, tapGlow, seg(t, 0.16f, 0.48f), fingerAlpha, u)
    }

    private fun drawSystemBack(canvas: Canvas, scrR: Float, u: Float, t: Float) {
        drawStandardScreen(canvas, scrR, u, drawDialogHint = false)

        val sweep = easeOut(seg(t, 0.10f, 0.42f))
        val fingerAlpha = easeOut(seg(t, 0.02f, 0.10f)) * (1f - seg(t, 0.46f, 0.62f))
        val fx = screenRect.left + 2f * u + sweep * 29f * u
        val fy = screenRect.centerY()

        val pillAlpha = pulse(t, 0.10f, 0.52f)
        if (pillAlpha > 0.02f) {
            val bx = screenRect.left + 11f * u * sweep
            strokePaint.color = withAlpha(accentColor, 0.90f * pillAlpha)
            strokePaint.strokeWidth = 2f * u
            tmpPath.reset()
            tmpPath.moveTo(bx + 4.5f * u, fy - 5.5f * u)
            tmpPath.lineTo(bx - 1f * u, fy)
            tmpPath.lineTo(bx + 4.5f * u, fy + 5.5f * u)
            canvas.drawPath(tmpPath, strokePaint)
        }

        val dialogVis = easeOut(seg(t, 0.38f, 0.54f)) * (1f - seg(t, 0.82f, 0.95f))
        if (dialogVis > 0.02f) {
            val dw = 54f * u * (0.85f + 0.15f * dialogVis)
            val dh = 32f * u * (0.85f + 0.15f * dialogVis)
            val cx = screenRect.centerX() + 8f * u
            val cy = screenRect.centerY()
            tmpRect.set(cx - dw / 2f, cy - dh / 2f, cx + dw / 2f, cy + dh / 2f)
            fillPaint.color = withAlpha(mouseBg, dialogVis)
            canvas.drawRoundRect(tmpRect, 6.5f * u, 6.5f * u, fillPaint)
            strokePaint.color = withAlpha(accentColor, 0.68f * dialogVis)
            strokePaint.strokeWidth = 1.2f * u
            canvas.drawRoundRect(tmpRect, 6.5f * u, 6.5f * u, strokePaint)

            fillPaint.color = withAlpha(subtleUiStrong, dialogVis)
            subRect.set(tmpRect.left + 8f * u, tmpRect.top + 7.5f * u, tmpRect.right - 13f * u, tmpRect.top + 11.5f * u)
            canvas.drawRoundRect(subRect, 2f * u, 2f * u, fillPaint)
            fillPaint.color = withAlpha(accentColor, 0.85f * dialogVis)
            subRect.set(tmpRect.right - 22f * u, tmpRect.bottom - 11.5f * u, tmpRect.right - 7f * u, tmpRect.bottom - 5.5f * u)
            canvas.drawRoundRect(subRect, 2.8f * u, 2.8f * u, fillPaint)
        }

        drawFinger(canvas, fx, fy, 0.75f, 0f, fingerAlpha, u)
    }
}
