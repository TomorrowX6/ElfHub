package io.github.elfhub

import android.content.Context
import android.view.Window
import android.view.WindowManager

/**
 * Keeps the display awake while a game Activity is in the foreground.
 *
 * [WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON] is the platform's permission-free
 * mechanism for this and is honored on all supported Android releases. The preference
 * lives in [DeveloperConfig] because Settings edits it in the main process while the
 * game reads and toggles it in the `:game` process.
 */
object GameScreenOn {
    fun isEnabled(context: Context): Boolean = DeveloperConfig.load(context).keepScreenOn

    fun apply(window: Window, enabled: Boolean) {
        val flag = WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON
        if (enabled) {
            window.addFlags(flag)
        } else {
            window.clearFlags(flag)
        }
        // Keep the View flag in sync as well: ViewRootImpl re-applies keepScreenOn from
        // the view hierarchy during window traversals, so a later attribute update won't
        // silently leave the window without the keep-awake request.
        window.decorView.keepScreenOn = enabled
    }

    fun applyFromSettings(context: Context, window: Window) {
        apply(window, isEnabled(context))
    }
}
