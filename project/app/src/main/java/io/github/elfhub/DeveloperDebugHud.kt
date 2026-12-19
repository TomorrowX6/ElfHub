package io.github.elfhub

import android.app.Activity
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Debug
import android.os.Handler
import android.os.Looper
import android.util.TypedValue
import android.view.Choreographer
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.TextView
import java.util.Locale

/**
 * Click-through in-game developer debug overlay attached to [ElfGameActivity] when
 * [DeveloperConfig.Config.showPerfHud] or [DeveloperConfig.Config.showTouchDebug] is enabled.
 *
 * - Performance HUD: displays real-time UI-Hz / frame time via Choreographer, engine type,
 *   resolution, native/JVM heap usage, and active developer overrides in the top-right corner
 *   without blocking input.
 * - Touch Debug Overlay: draws live crosshairs, pointer IDs, raw pixel coordinates, and
 *   normalized viewport coordinates on every touch event without consuming the event.
 */
internal class DeveloperDebugHud(
    private val activity: Activity,
    private val engineLabel: String,
    private val config: DeveloperConfig.Config
) {
    private val mainHandler = Handler(Looper.getMainLooper())
    private var rootContainer: FrameLayout? = null
    private var hudTextView: TextView? = null
    private var touchOverlayView: TouchDebugOverlayView? = null

    private var attached = false
    private var lastFrameNs = 0L
    private var emaFrameMs = 16.67
    private var frameCountWindow = 0
    private var fpsWindowStartNs = 0L
    private var measuredUiHz = 0.0

    private val frameCallback = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            if (!attached || activity.isFinishing || activity.isDestroyed) return
            if (lastFrameNs > 0L) {
                val deltaMs = (frameTimeNanos - lastFrameNs) / 1_000_000.0
                if (deltaMs in 0.5..500.0) {
                    emaFrameMs = emaFrameMs * 0.85 + deltaMs * 0.15
                }
            }
            lastFrameNs = frameTimeNanos
            if (fpsWindowStartNs == 0L) {
                fpsWindowStartNs = frameTimeNanos
                frameCountWindow = 0
            } else {
                frameCountWindow++
                val windowNs = frameTimeNanos - fpsWindowStartNs
                if (windowNs >= 500_000_000L) {
                    measuredUiHz = frameCountWindow * 1_000_000_000.0 / windowNs.toDouble()
                    fpsWindowStartNs = frameTimeNanos
                    frameCountWindow = 0
                    updateHudText()
                }
            }
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    private val hudTicker = object : Runnable {
        override fun run() {
            if (!attached || activity.isFinishing || activity.isDestroyed) return
            updateHudText()
            mainHandler.postDelayed(this, 500L)
        }
    }

    fun attach() {
        if (attached) return
        if (!config.showPerfHud && !config.showTouchDebug) return
        if (activity.isFinishing || activity.isDestroyed) return

        val density = activity.resources.displayMetrics.density
        fun dp(v: Int): Int = (v * density).toInt()

        val container = FrameLayout(activity).apply {
            isClickable = false
            isFocusable = false
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
        }

        if (config.showTouchDebug) {
            val touchView = TouchDebugOverlayView(activity).apply {
                isClickable = false
                isFocusable = false
            }
            container.addView(
                touchView,
                FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.MATCH_PARENT
                )
            )
            touchOverlayView = touchView
        }

        if (config.showPerfHud) {
            val tv = TextView(activity).apply {
                setTextColor(0xFFE8F5E9.toInt())
                setTextSize(TypedValue.COMPLEX_UNIT_DIP, 10.5f)
                typeface = Typeface.MONOSPACE
                setLineSpacing(dp(1).toFloat(), 1.05f)
                setPadding(dp(8), dp(5), dp(8), dp(5))
                isClickable = false
                isFocusable = false
                background = GradientDrawable().apply {
                    cornerRadius = dp(8).toFloat()
                    setColor(0xB8101418.toInt())
                    setStroke(dp(1).coerceAtLeast(1), 0x4D80CBC4)
                }
            }
            val lp = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.END
            ).apply {
                topMargin = dp(10)
                rightMargin = dp(10)
            }
            container.addView(tv, lp)
            hudTextView = tv
        }

        activity.addContentView(
            container,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        )
        rootContainer = container
        attached = true

        if (config.showPerfHud) {
            updateHudText()
            try {
                Choreographer.getInstance().postFrameCallback(frameCallback)
            } catch (_: Throwable) {
            }
            mainHandler.postDelayed(hudTicker, 500L)
        }
    }

    fun observeTouch(event: MotionEvent?) {
        if (!attached || event == null) return
        touchOverlayView?.observeTouch(event)
    }

    fun setTemporarilyHidden(hidden: Boolean) {
        rootContainer?.visibility = if (hidden) View.INVISIBLE else View.VISIBLE
    }

    fun detach() {
        if (!attached) return
        attached = false
        try {
            Choreographer.getInstance().removeFrameCallback(frameCallback)
        } catch (_: Throwable) {
        }
        mainHandler.removeCallbacks(hudTicker)
        rootContainer?.let { view ->
            (view.parent as? ViewGroup)?.removeView(view)
        }
        rootContainer = null
        hudTextView = null
        touchOverlayView = null
    }

    private fun updateHudText() {
        val tv = hudTextView ?: return
        val dm = activity.resources.displayMetrics
        val nativeMb = Debug.getNativeHeapAllocatedSize() / (1024.0 * 1024.0)
        val rt = Runtime.getRuntime()
        val jvmMb = (rt.totalMemory() - rt.freeMemory()) / (1024.0 * 1024.0)
        val flags = buildList {
            if (config.fullLogEnabled) add("LOG")
            if (config.vsyncOverride != DeveloperConfig.VSYNC_AUTO) add("VSYNC:${config.vsyncOverride}")
            if (config.audioDriverOverride != DeveloperConfig.AUDIO_AUTO) add("AUD:${config.audioDriverOverride}")
            if (config.showTouchDebug) add("TOUCH")
        }
        val hzVal = if (measuredUiHz > 0.1) measuredUiHz else (1000.0 / emaFrameMs.coerceAtLeast(1.0))
        val line1 = String.format(
            Locale.US,
            "%s  %.1f UI-Hz (%.1f ms)",
            engineLabel,
            hzVal,
            emaFrameMs
        )
        val line2 = String.format(
            Locale.US,
            "%dx%d  Nat:%.0fM  JVM:%.0fM",
            dm.widthPixels,
            dm.heightPixels,
            nativeMb,
            jvmMb
        )
        tv.text = if (flags.isNotEmpty()) {
            "$line1\n$line2\n${flags.joinToString(" · ")}"
        } else {
            "$line1\n$line2"
        }
    }

    private class TouchDebugOverlayView(context: Context) : View(context) {
        private data class PointerSample(val id: Int, val x: Float, val y: Float)

        private val pointers = ArrayList<PointerSample>(4)
        private val density = context.resources.displayMetrics.density
        private val linePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = 0xAA00E5FF.toInt()
            strokeWidth = maxOf(1f, density * 1.2f)
            style = Paint.Style.STROKE
        }
        private val circlePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = 0xCCFFEB3B.toInt()
            strokeWidth = maxOf(1.5f, density * 1.8f)
            style = Paint.Style.STROKE
        }
        private val labelBgPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = 0xB8101418.toInt()
            style = Paint.Style.FILL
        }
        private val labelTextPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.WHITE
            textSize = density * 10.5f
            typeface = Typeface.MONOSPACE
        }

        fun observeTouch(ev: MotionEvent) {
            pointers.clear()
            val action = ev.actionMasked
            val upIdx = if (action == MotionEvent.ACTION_POINTER_UP || action == MotionEvent.ACTION_UP) {
                ev.actionIndex
            } else {
                -1
            }
            if (action != MotionEvent.ACTION_CANCEL) {
                for (i in 0 until ev.pointerCount) {
                    if (i == upIdx) continue
                    pointers.add(PointerSample(ev.getPointerId(i), ev.getX(i), ev.getY(i)))
                }
            }
            invalidate()
        }

        override fun onDraw(canvas: Canvas) {
            if (pointers.isEmpty()) return
            val w = width.coerceAtLeast(1).toFloat()
            val h = height.coerceAtLeast(1).toFloat()
            val radius = density * 18f
            val padH = density * 6f
            val padV = density * 4f
            for (p in pointers) {
                canvas.drawLine(0f, p.y, w, p.y, linePaint)
                canvas.drawLine(p.x, 0f, p.x, h, linePaint)
                canvas.drawCircle(p.x, p.y, radius, circlePaint)
                val label = String.format(
                    Locale.US,
                    "#%d (%.0f, %.0f) [%.3f, %.3f]",
                    p.id,
                    p.x,
                    p.y,
                    p.x / w,
                    p.y / h
                )
                val textW = labelTextPaint.measureText(label)
                val textH = labelTextPaint.textSize
                val boxLeft = (p.x + radius + density * 6f).coerceIn(
                    density * 6f,
                    (w - textW - padH * 2f - density * 6f).coerceAtLeast(density * 6f)
                )
                val boxTop = (p.y - radius - textH - padV * 2f).coerceIn(
                    density * 6f,
                    (h - textH - padV * 2f - density * 6f).coerceAtLeast(density * 6f)
                )
                canvas.drawRoundRect(
                    boxLeft,
                    boxTop,
                    boxLeft + textW + padH * 2f,
                    boxTop + textH + padV * 2f,
                    density * 5f,
                    density * 5f,
                    labelBgPaint
                )
                canvas.drawText(label, boxLeft + padH, boxTop + padV + textH * 0.85f, labelTextPaint)
            }
        }
    }
}
