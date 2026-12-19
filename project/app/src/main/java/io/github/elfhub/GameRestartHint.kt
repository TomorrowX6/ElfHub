package io.github.elfhub

import android.content.Context
import android.widget.Toast

/** Toast helper for settings that the running game only reads again on its next launch. */
internal object GameRestartHint {
    fun show(context: Context) {
        Toast.makeText(context, R.string.game_restart_required_toast, Toast.LENGTH_LONG).show()
    }

    /** True when any game process is running and the toast was shown. */
    fun showIfGameRunning(context: Context): Boolean {
        if (!ElfRuntimeUtils.isGameProcessRunning(context)) return false
        show(context)
        return true
    }

    /** Only warn for the game whose launch-time settings were edited, not for another running game. */
    fun showIfSameGameRunning(context: Context, gameId: String): Boolean {
        if (!ElfRuntimeUtils.isGameProcessRunning(context)) return false
        val runningId = AppSettings.getRunningGameId(context) ?: return false
        if (!runningId.equals(gameId, ignoreCase = true)) return false
        show(context)
        return true
    }
}
