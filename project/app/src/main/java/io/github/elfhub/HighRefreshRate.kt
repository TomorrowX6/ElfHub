package io.github.elfhub

import android.app.Activity
import android.app.Dialog
import android.content.Context
import android.hardware.display.DisplayManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.view.Display
import android.view.Window

/**
 * Requests the highest available refresh rate (e.g. 90 / 120 / 144 Hz at the current physical
 * resolution) continuously for all UI activities and dialogs.
 *
 * On Android 11+ (API 30+), requests [android.view.WindowManager.LayoutParams.preferredRefreshRate]
 * without locking [android.view.WindowManager.LayoutParams.preferredDisplayModeId], allowing LTPO
 * OLED panels to downclock during static UI while jumping to peak refresh rate on input/animation.
 */
internal object HighRefreshRate {
    private const val MIN_HIGH_REFRESH_HZ = 60.5f

    private fun useDisplayModeId(): Boolean = Build.VERSION.SDK_INT < 30

    /**
     * Selects the highest-refresh [Display.Mode] at the display's current physical resolution:
     * - Never changes physical width/height.
     * - Always picks the fastest mode above 60 Hz (e.g. 144 Hz > 120 Hz > 90 Hz).
     * - Returns null on 60 Hz-only displays.
     */
    fun selectMode(display: Display): Display.Mode? {
        val current = try {
            display.mode
        } catch (_: Throwable) {
            return null
        } ?: return null
        val modes = try {
            display.supportedModes
        } catch (_: Throwable) {
            return null
        } ?: return null

        var peak: Display.Mode? = null
        for (mode in modes) {
            val hz = mode.refreshRate
            if (hz <= MIN_HIGH_REFRESH_HZ ||
                mode.physicalWidth != current.physicalWidth ||
                mode.physicalHeight != current.physicalHeight
            ) {
                continue
            }
            if (peak == null || hz > peak.refreshRate) {
                peak = mode
            }
        }
        return peak
    }

    fun resolveDisplay(window: Window, context: Context? = null): Display? {
        try {
            window.peekDecorView()?.display?.let { return it }
        } catch (_: Throwable) {
        }
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                (context ?: window.context).display?.let { return it }
            } catch (_: Throwable) {
            }
        }
        return try {
            @Suppress("DEPRECATION")
            window.windowManager?.defaultDisplay
        } catch (_: Throwable) {
            null
        }
    }

    /**
     * Applies the highest available refresh rate hint to a standalone window (e.g. a Dialog),
     * respecting any explicit non-zero preference already set on that window.
     */
    fun apply(window: Window?, context: Context? = null): Boolean {
        if (window == null) return false
        val display = resolveDisplay(window, context) ?: return false
        val selected = selectMode(display) ?: return false
        val attrs = window.attributes ?: return false
        val targetModeId = if (useDisplayModeId()) selected.modeId else 0
        val targetHz = selected.refreshRate
        if (attrs.preferredDisplayModeId != 0 && attrs.preferredDisplayModeId != targetModeId) {
            return false
        }
        if (attrs.preferredDisplayModeId == 0 &&
            attrs.preferredRefreshRate != 0f &&
            attrs.preferredRefreshRate != targetHz
        ) {
            return false
        }
        if (attrs.preferredDisplayModeId == targetModeId &&
            attrs.preferredRefreshRate == targetHz
        ) {
            return true
        }
        attrs.preferredDisplayModeId = targetModeId
        attrs.preferredRefreshRate = targetHz
        window.attributes = attrs
        return true
    }

    fun apply(dialog: Dialog?): Boolean {
        if (dialog == null) return false
        return apply(dialog.window, dialog.context)
    }

    /**
     * Keeps an Activity window continuously requesting high refresh rate across lifecycle
     * transitions, focus changes, configuration changes, and runtime display switches.
     */
    class WindowController(private val activity: Activity) : DisplayManager.DisplayListener {
        private var appliedModeId = 0
        private var appliedHz = 0f
        private var listening = false
        private val handler = Handler(Looper.getMainLooper())

        fun apply() {
            if (activity.isFinishing || activity.isDestroyed) return
            val window = activity.window ?: return
            val display = resolveDisplay(window, activity) ?: return
            val attrs = window.attributes ?: return

            val ownsCurrent =
                (attrs.preferredDisplayModeId == 0 || attrs.preferredDisplayModeId == appliedModeId) &&
                    (attrs.preferredRefreshRate == 0f || attrs.preferredRefreshRate == appliedHz)
            if (!ownsCurrent) return

            val selected = selectMode(display)
            val targetModeId = if (selected != null && useDisplayModeId()) selected.modeId else 0
            val targetHz = selected?.refreshRate ?: 0f
            if (attrs.preferredDisplayModeId != targetModeId || attrs.preferredRefreshRate != targetHz) {
                attrs.preferredDisplayModeId = targetModeId
                attrs.preferredRefreshRate = targetHz
                window.attributes = attrs
            }
            appliedModeId = targetModeId
            appliedHz = targetHz
        }

        fun startListening() {
            apply()
            if (listening) return
            try {
                val dm = activity.getSystemService(Context.DISPLAY_SERVICE) as? DisplayManager ?: return
                dm.registerDisplayListener(this, handler)
                listening = true
            } catch (_: Throwable) {
            }
        }

        fun stopListening() {
            if (!listening) return
            listening = false
            try {
                val dm = activity.getSystemService(Context.DISPLAY_SERVICE) as? DisplayManager ?: return
                dm.unregisterDisplayListener(this)
            } catch (_: Throwable) {
            }
        }

        override fun onDisplayAdded(displayId: Int) = Unit

        override fun onDisplayRemoved(displayId: Int) = Unit

        override fun onDisplayChanged(displayId: Int) {
            val window = activity.window ?: return
            val activeDisplay = resolveDisplay(window, activity)
            if (activeDisplay == null || activeDisplay.displayId == displayId) {
                apply()
            }
        }
    }
}
