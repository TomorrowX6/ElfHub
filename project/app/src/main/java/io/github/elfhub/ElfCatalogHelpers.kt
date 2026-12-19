package io.github.elfhub

import android.app.Activity
import android.app.ActivityManager
import android.app.AlertDialog
import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.os.Process
import android.widget.Toast
import java.io.File
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap

private val MONOGRAM_CLEAN_REGEX = Regex("[～〜・\\s]")
private val COVER_SAFE_ID_REGEX = Regex("[^a-z0-9_]")
private val coverResIdCache = ConcurrentHashMap<String, Int>()

/**
 * Helper extensions and process/import utilities decoupled from GameCatalog.kt
 * so that swapping in the full 44-game GameCatalog.kt never breaks UI code.
 */
fun ElfCatalogEntry.localizedTitle(context: Context): String {
    val lang = AppSettings.resolveLocale(context).language
    return when {
        lang.startsWith("zh") -> titleZh.ifBlank { titleJa.ifBlank { titleEn } }
        lang.startsWith("ja") -> titleJa.ifBlank { titleEn.ifBlank { titleZh } }
        else -> titleEn.ifBlank { titleJa.ifBlank { titleZh } }
    }
}

fun ElfCatalogEntry.effectiveIconFrameColor(): Int =
    UiKit.blend(accentColor, 0xFF0E1320.toInt(), 0.58f)

fun ElfCatalogEntry.effectiveMonogram(): String {
    val src = titleZh.ifBlank { titleJa.ifBlank { titleEn } }.trim()
    if (src.isEmpty()) return engine.displayName.take(3)
    val clean = src.replace(MONOGRAM_CLEAN_REGEX, "")
    return if (clean.length <= 2) clean else clean.take(2)
}

fun ElfCatalogEntry.resolveCoverResId(context: Context): Int {
    coverResIdCache[id]?.let { return it }
    val resolved = run {
        if (coverResName.isNotBlank()) {
            val byRes = context.resources.getIdentifier(coverResName, "drawable", context.packageName)
            if (byRes != 0) return@run byRes
        }
        val safeId = id.lowercase(Locale.ROOT).replace(COVER_SAFE_ID_REGEX, "_")
        val byId = context.resources.getIdentifier("cover_$safeId", "drawable", context.packageName)
        if (byId != 0) byId else 0
    }
    coverResIdCache[id] = resolved
    return resolved
}

object ElfRuntimeUtils {
    const val ACTION_GAME_PROCESS_EXITED = "io.github.elfhub.ACTION_GAME_PROCESS_EXITED"

    fun formatSize(bytes: Long): String {
        if (bytes < 0L) return ""
        val kb = 1024.0
        val mb = kb * 1024.0
        val gb = mb * 1024.0
        return when {
            bytes >= gb -> String.format(Locale.US, "%.2f GB", bytes / gb)
            bytes >= mb -> String.format(Locale.US, "%.1f MB", bytes / mb)
            bytes >= kb -> String.format(Locale.US, "%.1f KB", bytes / kb)
            else -> "$bytes B"
        }
    }

    fun isBuiltInGameId(id: String): Boolean = GameCatalog.findById(id) != null

    fun entryFor(context: Context, id: String): ElfCatalogEntry {
        GameCatalog.findById(id)?.let { return it }
        val cleanName = id.removePrefix("custom_").removePrefix("imported_")
            .replace('_', ' ')
            .ifBlank { context.getString(R.string.app_name) }
        return ElfCatalogEntry(
            id = id,
            titleJa = cleanName,
            titleZh = cleanName,
            titleEn = cleanName,
            year = 0,
            engine = ElfEngine.AI6WIN,
            accentColor = 0xFF546E7A.toInt()
        )
    }

    fun isGameProcessRunning(context: Context): Boolean {
        val am = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager ?: return false
        val targetProc = "${context.packageName}:game"
        return try {
            am.runningAppProcesses?.any { it.processName == targetProc } == true
        } catch (_: Throwable) {
            false
        }
    }

    internal fun removeGameTasks(context: Context) {
        val am = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager ?: return
        val gameClassName = ElfGameActivity::class.java.name
        try {
            for (task in am.appTasks.orEmpty()) {
                val info = try {
                    task.taskInfo
                } catch (_: Throwable) {
                    null
                } ?: continue
                val matchesGameTask =
                    info.baseIntent.component?.className == gameClassName ||
                        info.baseActivity?.className == gameClassName ||
                        info.topActivity?.className == gameClassName
                if (matchesGameTask) {
                    try {
                        task.finishAndRemoveTask()
                    } catch (_: Throwable) {
                    }
                }
            }
        } catch (_: Throwable) {
        }
    }

    fun killGameProcess(context: Context) {
        val am = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager ?: return
        val targetProc = "${context.packageName}:game"
        try {
            am.runningAppProcesses?.filter { it.processName == targetProc }?.forEach { proc ->
                Process.killProcess(proc.pid)
            }
        } catch (_: Throwable) {
        }
        removeGameTasks(context)
    }

    private val DEFAULT_SYSTEM_FONT_CANDIDATES = arrayOf(
        "/system/fonts/NotoSansCJK-Regular.ttc",
        "/system/fonts/NotoSerifCJK-Regular.ttc",
        "/system/fonts/NotoSansSC-Regular.otf",
        "/system/fonts/NotoSansHans-Regular.otf",
        "/system/fonts/NotoSansJP-Regular.otf",
        "/system/fonts/SEC-NotoSansCJK-Regular.ttc",
        "/system/fonts/MiSans-Regular.ttf",
        "/system/fonts/HarmonyOS_Sans_SC_Regular.ttf",
        "/system/fonts/SysSans-Hans-Regular.ttf",
        "/system/fonts/OPPOSans-Regular.ttf",
        "/system/fonts/DroidSansFallback.ttf"
    )

    @JvmOverloads
    fun resolveFontPath(
        context: Context,
        customFontPath: String? = null,
        systemCandidates: Array<String> = DEFAULT_SYSTEM_FONT_CANDIDATES,
        systemFontsDir: File = File("/system/fonts")
    ): String {
        val explicit = customFontPath?.trim().orEmpty()
        if (explicit.isNotEmpty()) {
            val customFile = File(explicit)
            if (customFile.isFile) return customFile.absolutePath
        }

        for (path in systemCandidates) {
            if (File(path).isFile) return path
        }
        if (systemFontsDir.isDirectory) {
            val scanned = systemFontsDir.listFiles()
                ?.asSequence()
                ?.filter { f ->
                    if (!f.isFile) return@filter false
                    val name = f.name
                    val low = name.lowercase(Locale.ROOT)
                    val extOk = low.endsWith(".ttf") || low.endsWith(".otf") || low.endsWith(".ttc") || low.endsWith(".otc")
                    extOk && (
                        low.contains("cjk") ||
                            low.contains("hans") ||
                            low.contains("fallback") ||
                            name.contains("SC")
                        )
                }
                ?.sortedBy { it.name }
                ?.firstOrNull()
            if (scanned != null) return scanned.absolutePath
        }
        val roboto = File(systemFontsDir, "Roboto-Regular.ttf")
        if (roboto.isFile) return roboto.absolutePath

        // Last-resort fallback only when no system font exists on the device at all.
        val userFontDir = AppStorage.fontsDir(context)
        val userFont = userFontDir.listFiles()
            ?.asSequence()
            ?.filter { f -> f.isFile && GameFontSettings.isSupportedFontName(f.name) && f.length() > 0L }
            ?.sortedBy { it.name }
            ?.firstOrNull()
        if (userFont != null) return userFont.absolutePath
        return ""
    }

    fun showLocalGameImportDialog(
        activity: Activity,
        titleRes: Int,
        archiveReqCode: Int,
        dirReqCode: Int,
        accentColor: Int,
        onLinkDirectPath: (() -> Unit)? = null
    ): AlertDialog {
        val options = buildList {
            add(activity.getString(R.string.import_option_archive))
            add(activity.getString(R.string.import_option_folder))
            if (onLinkDirectPath != null) {
                add(activity.getString(R.string.game_opt_link_path))
            }
        }.toTypedArray()
        val dlg = AlertDialog.Builder(activity)
            .setTitle(titleRes)
            .setItems(options) { _, which ->
                if (which == 2 && onLinkDirectPath != null) {
                    onLinkDirectPath()
                    return@setItems
                }
                if (which == 0) {
                    if (!DocumentPickerLauncher.launch(
                            activity = activity,
                            requestCode = archiveReqCode,
                            allowMultiple = false,
                            fallbackChooserTitle = activity.getString(titleRes)
                        )
                    ) {
                        DocumentPickerLauncher.showUnavailable(activity)
                    }
                    return@setItems
                }
                val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).apply {
                    addFlags(
                        Intent.FLAG_GRANT_READ_URI_PERMISSION or
                            Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION
                    )
                }
                try {
                    @Suppress("DEPRECATION")
                    activity.startActivityForResult(intent, dirReqCode)
                } catch (_: ActivityNotFoundException) {
                    Toast.makeText(activity, R.string.picker_unavailable, Toast.LENGTH_SHORT).show()
                }
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
        UiKit.tintAlertDialog(dlg, accentColor)
        return dlg
    }
}
