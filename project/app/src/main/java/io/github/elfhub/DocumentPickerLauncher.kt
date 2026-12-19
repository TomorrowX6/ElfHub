package io.github.elfhub

import android.app.Activity
import android.content.ActivityNotFoundException
import android.content.Intent
import android.widget.Toast

/**
 * Launches the implicit ACTION_OPEN_DOCUMENT picker first so Android resolves the
 * user's/default OEM document picker. Only when no handler can be opened (or when
 * an OEM ROM / work profile throws SecurityException) do we fall back to the
 * platform ACTION_GET_CONTENT chooser.
 */
internal object DocumentPickerLauncher {
    fun launch(
        activity: Activity,
        requestCode: Int,
        allowMultiple: Boolean,
        fallbackChooserTitle: String? = null
    ): Boolean {
        val documentIntent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
            if (allowMultiple) putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        try {
            @Suppress("DEPRECATION")
            activity.startActivityForResult(documentIntent, requestCode)
            return true
        } catch (_: ActivityNotFoundException) {
            // Fall through to the platform's generic content picker.
        } catch (_: SecurityException) {
            // Some OEM ROMs / work profiles reject ACTION_OPEN_DOCUMENT with SecurityException.
        }

        val fallback = Intent(Intent.ACTION_GET_CONTENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
            if (allowMultiple) putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        val launchIntent = if (fallbackChooserTitle.isNullOrBlank()) {
            fallback
        } else {
            Intent.createChooser(fallback, fallbackChooserTitle)
        }
        return try {
            @Suppress("DEPRECATION")
            activity.startActivityForResult(launchIntent, requestCode)
            true
        } catch (_: ActivityNotFoundException) {
            false
        } catch (_: SecurityException) {
            false
        }
    }

    fun showUnavailable(activity: Activity) {
        val message = GamepadBridge.tr(
            activity,
            "未找到可用的文件选择器",
            "ファイルピッカーが見つかりません",
            "No file picker available"
        )
        Toast.makeText(activity, message, Toast.LENGTH_SHORT).show()
    }
}
