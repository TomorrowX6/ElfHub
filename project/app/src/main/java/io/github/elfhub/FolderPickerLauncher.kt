package io.github.elfhub

import android.app.Activity
import android.content.ActivityNotFoundException
import android.content.Intent

/**
 * Launches the folder picker used for the custom public storage directory.
 *
 * The implicit ACTION_OPEN_DOCUMENT_TREE intent lets Android resolve the OEM file
 * picker first (matching the file-picker behavior). If no handler can be opened,
 * explicitly try the AOSP DocumentsUI packages as the platform fallback.
 */
internal object FolderPickerLauncher {
    private val nativeDocumentsPackages = listOf(
        "com.android.documentsui",
        "com.google.android.documentsui"
    )

    fun launch(activity: Activity, requestCode: Int): Boolean {
        val baseIntent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).apply {
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            addFlags(Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION)
            addFlags(Intent.FLAG_GRANT_PREFIX_URI_PERMISSION)
        }
        try {
            @Suppress("DEPRECATION")
            activity.startActivityForResult(baseIntent, requestCode)
            return true
        } catch (_: ActivityNotFoundException) {
            // Try the platform DocumentsUI below.
        } catch (_: SecurityException) {
            // Some OEM ROMs / work profiles reject implicit ACTION_OPEN_DOCUMENT_TREE.
        }
        for (packageName in nativeDocumentsPackages) {
            try {
                @Suppress("DEPRECATION")
                activity.startActivityForResult(Intent(baseIntent).setPackage(packageName), requestCode)
                return true
            } catch (_: ActivityNotFoundException) {
                // Try the next native package.
            } catch (_: SecurityException) {
                // Try the next native package.
            }
        }
        return false
    }
}
