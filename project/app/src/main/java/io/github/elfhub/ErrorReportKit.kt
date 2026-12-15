package io.github.elfhub

import android.app.Activity
import android.app.ActivityManager
import android.app.Dialog
import android.content.ClipData
import android.content.Context
import android.content.Intent
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.LayerDrawable
import android.graphics.drawable.RippleDrawable
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.text.TextUtils
import android.util.Log
import android.util.SparseArray
import android.util.TypedValue
import android.view.ContextThemeWrapper
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.view.WindowManager
import android.view.animation.DecelerateInterpolator
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.Space
import android.widget.TextView
import android.widget.Toast
import java.io.File
import java.io.PrintWriter
import java.io.RandomAccessFile
import java.io.StringWriter
import java.lang.ref.WeakReference
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.UUID
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicInteger
import kotlin.math.abs

internal data class ErrorDialogButtonSpec(
    val id: Int,
    val label: String,
    val isPrimary: Boolean,
    val isEscape: Boolean,
    val isReturnDefault: Boolean
)

internal object ErrorReportKit {
    const val REQ_EXPORT_ERROR_REPORT = 9208

    private const val TAG = "ErrorReportKit"
    private const val SEEN_MTIME_FILE = ".crash_seen_mtime"
    private const val PENDING_EXPORT_FILE = ".pending_error_export.txt"
    private const val MAX_EXPORT_BYTES = 512 * 1024
    private const val MAX_DISPLAY_CHARS = 64 * 1024
    private const val STALE_SHARE_MS = 24L * 60L * 60L * 1000L

    enum class ErrorKind(val labelRes: Int) {
        FATAL(R.string.error_report_kind_fatal),
        SIGNAL(R.string.error_report_kind_signal),
        SCRIPT(R.string.error_report_kind_script),
        RUNTIME(R.string.error_report_kind_runtime)
    }

    data class ReportData(
        val kind: ErrorKind,
        val subtitle: String,
        val summary: String,
        val displayLogText: String,
        val exportText: String,
        val totalLines: Int,
        val totalBytes: Long,
        val suggestedFileName: String
    )

    @Volatile
    private var uncaughtHandlerInstalled: Boolean = false

    @Volatile
    private var pendingExportPayload: String? = null

    private var activeStandaloneDialog: Dialog? = null
    private var activeStandaloneDialogOwner: WeakReference<Activity>? = null
    private val mainHandler = Handler(Looper.getMainLooper())
    private var pendingCrashRetryRunnable: Runnable? = null
    private val crashCheckGeneration = AtomicInteger(0)
    private val scanExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "ErrorReportScan").apply { isDaemon = true }
    }

    private const val CRASH_RETRY_MAX_ATTEMPTS = 10
    private const val CRASH_RETRY_DELAY_MS = 150L

    private val epochLineRegex = Regex("""^(Timestamp\s*:\s*)epoch:(\d+)\s*$""", RegexOption.MULTILINE)
    private val timestampLineRegex = Regex("""^Timestamp\s*:\s*(.+?)\s*$""", RegexOption.MULTILINE)
    private val nativeCrashLineRegex = Regex("""^\[(AI6WIN|AI5WIN|AI6|AI5|NATIVE)\]|^=== ElfHub Crash Report ===""", RegexOption.MULTILINE)
    private val whitespaceRegex = Regex("""\s+""")
    private val safeFileNameRegex = Regex("""[^A-Za-z0-9._\-]""")

    fun isLogFile(file: File): Boolean = file.name.endsWith(".log", ignoreCase = true)

    fun installUncaughtExceptionHandler(context: Context) {
        if (uncaughtHandlerInstalled) return
        synchronized(this) {
            if (uncaughtHandlerInstalled) return
            val appCtx = context.applicationContext
            val previous = Thread.getDefaultUncaughtExceptionHandler()
            Thread.setDefaultUncaughtExceptionHandler { thread, throwable ->
                try {
                    writeJvmCrashLog(appCtx, thread, throwable)
                } catch (_: Throwable) {
                } finally {
                    if (previous != null) {
                        previous.uncaughtException(thread, throwable)
                    } else {
                        Process.killProcess(Process.myPid())
                    }
                }
            }
            uncaughtHandlerInstalled = true
        }
    }

    fun ensureSeenBaselineInitialized(context: Context, offsetMs: Long = 0L) {
        val marker = File(context.filesDir, SEEN_MTIME_FILE)
        if (!marker.exists()) {
            writeSeenCrashMtime(context, System.currentTimeMillis() + offsetMs)
        }
    }

    /**
     * Advances the seen-crash watermark to cover any existing crash logs after a storage root
     * switch, onboarding completion, or migration (where FUSE copy may reset file mtime to "now").
     * Never runs while a game process is active so genuine live crashes are not masked.
     */
    fun markExistingCrashesSeen(context: Context) {
        val appCtx = context.applicationContext
        val submitTime = System.currentTimeMillis()
        scanExecutor.execute {
            runCatching {
                if (ElfRuntimeUtils.isGameProcessRunning(appCtx)) return@execute
                val now = maxOf(submitTime, System.currentTimeMillis())
                val seen = readSeenCrashMtime(appCtx)
                var maxObserved = 0L
                for (f in collectCrashLogCandidates(appCtx)) {
                    if (f.isFile && f.length() > 0L) {
                        val m = minOf(f.lastModified(), now + 60_000L)
                        if (m > maxObserved) maxObserved = m
                    }
                }
                writeSeenCrashMtime(appCtx, maxOf(seen, now, maxObserved))
            }
        }
    }

    private fun parseTimestampValueUpperBoundMs(rawTs: String): Long? {
        val clean = rawTs.trim()
        if (clean.isEmpty() || clean.equals("unknown", ignoreCase = true)) return null
        if (clean.startsWith("epoch:", ignoreCase = true)) {
            val sec = clean.substring(6).trim().toLongOrNull() ?: return null
            return if (sec > 0L) sec * 1000L + 999L else null
        }
        return try {
            val sdf = SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).apply {
                isLenient = false
            }
            val parsed = sdf.parse(clean) ?: return null
            if (parsed.time > 0L) parsed.time + 999L else null
        } catch (_: Throwable) {
            null
        }
    }

    fun parseEmbeddedTimestampUpperBoundMs(file: File): Long? {
        val fileLen = file.length()
        if (fileLen <= 0L) return null
        val tail = readFileTailUtf8(file, 8192)
        val head = if (fileLen > 8192L) readFileHeadUtf8(file, 2048) else ""

        var latestMs: Long? = null
        var lastTailTsEnd = -1
        for (m in timestampLineRegex.findAll(tail)) {
            val parsed = parseTimestampValueUpperBoundMs(m.groupValues[1])
            if (parsed != null) {
                if (latestMs == null || parsed > latestMs) {
                    latestMs = parsed
                }
                lastTailTsEnd = m.range.last + 1
            }
        }
        if (head.isNotEmpty()) {
            for (m in timestampLineRegex.findAll(head)) {
                val parsed = parseTimestampValueUpperBoundMs(m.groupValues[1])
                if (parsed != null && (latestMs == null || parsed > latestMs)) {
                    latestMs = parsed
                }
            }
        }
        if (latestMs == null) return null

        // If native engine crash lines or any untimestamped content were appended after the
        // last parsed Timestamp: (or after its closing banner), do not clamp fileMtime to the
        // earlier timestamp — otherwise live native crashes appended to crash.log are suppressed.
        val afterLastTs = if (lastTailTsEnd >= 0) tail.substring(lastTailTsEnd) else tail
        if (nativeCrashLineRegex.containsMatchIn(afterLastTs)) {
            return null
        }
        val closeBanner = "============================================================"
        val closingIdx = afterLastTs.indexOf(closeBanner)
        if (closingIdx >= 0) {
            val trailing = afterLastTs.substring(closingIdx + closeBanner.length).trim()
            if (trailing.isNotEmpty()) {
                return null
            }
        }
        return latestMs
    }

    fun effectiveCrashTimeMs(file: File): Long {
        val fileMtime = file.lastModified()
        if (fileMtime <= 0L) return 0L
        val embeddedUpper = parseEmbeddedTimestampUpperBoundMs(file)
        return if (embeddedUpper != null) minOf(fileMtime, embeddedUpper) else fileMtime
    }

    fun selectPendingCrashFile(candidates: Collection<File>, seenMtime: Long): Pair<File, Long>? {
        var newestFile: File? = null
        var newestEffectiveTime = 0L
        for (f in candidates) {
            if (!f.isFile) continue
            val mtime = f.lastModified()
            if (mtime <= seenMtime || mtime <= newestEffectiveTime) continue
            if (f.length() <= 0L) continue
            val effective = effectiveCrashTimeMs(f)
            if (effective > seenMtime && effective > newestEffectiveTime) {
                newestEffectiveTime = effective
                newestFile = f
            }
        }
        val targetFile = newestFile ?: return null
        return targetFile to newestEffectiveTime
    }

    fun findPendingCrashFile(context: Context): Pair<File, Long>? {
        val marker = File(context.filesDir, SEEN_MTIME_FILE)
        if (!marker.exists()) {
            writeSeenCrashMtime(context, System.currentTimeMillis())
            return null
        }
        val seenMtime = readSeenCrashMtime(context)
        return selectPendingCrashFile(collectCrashLogCandidates(context), seenMtime)
    }

    fun cancelPendingCrashCheck() {
        crashCheckGeneration.incrementAndGet()
        pendingCrashRetryRunnable?.let { mainHandler.removeCallbacks(it) }
        pendingCrashRetryRunnable = null
    }

    fun dismissActiveDialogIfOwnedBy(activity: Activity) {
        if (activeStandaloneDialogOwner?.get() === activity) {
            activeStandaloneDialog?.let { dlg ->
                try {
                    if (dlg.isShowing) dlg.dismiss()
                } catch (_: Throwable) {
                }
            }
            activeStandaloneDialog = null
            activeStandaloneDialogOwner = null
        }
    }

    fun checkAndShowPendingCrash(activity: Activity) {
        checkAndShowPendingCrashInternal(activity, remainingRetries = CRASH_RETRY_MAX_ATTEMPTS)
    }

    private fun checkAndShowPendingCrashInternal(activity: Activity, remainingRetries: Int) {
        cancelPendingCrashCheck()
        val gen = crashCheckGeneration.get()

        if (activity.isFinishing || activity.isDestroyed) return
        if (activeStandaloneDialog?.isShowing == true) return
        if (ElfRuntimeUtils.isGameProcessRunning(activity)) {
            if (remainingRetries > 0) {
                val ref = WeakReference(activity)
                val retry = Runnable {
                    pendingCrashRetryRunnable = null
                    val target = ref.get() ?: return@Runnable
                    checkAndShowPendingCrashInternal(target, remainingRetries - 1)
                }
                pendingCrashRetryRunnable = retry
                mainHandler.postDelayed(retry, CRASH_RETRY_DELAY_MS)
            }
            return
        }

        val appCtx = activity.applicationContext
        val actRef = WeakReference(activity)
        scanExecutor.execute {
            if (crashCheckGeneration.get() != gen) return@execute
            if (ElfRuntimeUtils.isGameProcessRunning(appCtx)) return@execute
            val pending = runCatching { findPendingCrashFile(appCtx) }.getOrNull() ?: return@execute
            val (targetFile, newestEffectiveTime) = pending
            val seenMtime = runCatching { readSeenCrashMtime(appCtx) }.getOrDefault(0L)
            val report = runCatching { buildFromLogFile(appCtx, targetFile) }.getOrNull() ?: return@execute
            mainHandler.post {
                if (crashCheckGeneration.get() != gen) return@post
                val targetActivity = actRef.get() ?: return@post
                if (targetActivity.isFinishing || targetActivity.isDestroyed) return@post
                if (activeStandaloneDialog?.isShowing == true) return@post
                val now = System.currentTimeMillis()
                val nextSeen = maxOf(seenMtime, now, minOf(newestEffectiveTime, now + 60_000L))
                scanExecutor.execute { runCatching { writeSeenCrashMtime(appCtx, nextSeen) } }
                showReportDialog(targetActivity, report)
            }
        }
    }

    fun showFromFile(activity: Activity, file: File) {
        if (activity.isFinishing || activity.isDestroyed) return
        val appCtx = activity.applicationContext
        val actRef = WeakReference(activity)
        scanExecutor.execute {
            if (!file.isFile) return@execute
            val report = runCatching { buildFromLogFile(appCtx, file) }.getOrNull() ?: return@execute
            mainHandler.post {
                val target = actRef.get() ?: return@post
                if (target.isFinishing || target.isDestroyed) return@post
                showReportDialog(target, report)
            }
        }
    }

    fun shareFromFile(activity: Activity, file: File) {
        if (activity.isFinishing || activity.isDestroyed) return
        val appCtx = activity.applicationContext
        val actRef = WeakReference(activity)
        scanExecutor.execute {
            if (!file.isFile) return@execute
            val report = runCatching { buildFromLogFile(appCtx, file) }.getOrNull() ?: return@execute
            mainHandler.post {
                val target = actRef.get() ?: return@post
                if (target.isFinishing || target.isDestroyed) return@post
                shareReport(target, report)
            }
        }
    }

    fun findLatestErrorLogFile(context: Context): File? {
        val newestPrimary = (collectLogCandidates(context, "last_error.log") + collectCrashLogCandidates(context))
            .filter { it.isFile && it.length() > 0L }
            .maxWithOrNull(compareBy<File> { effectiveCrashTimeMs(it) }.thenBy { it.lastModified() })
        val newestHistory = collectCrashHistoryCandidates(context)
            .filter { it.isFile && it.length() > 0L }
            .maxByOrNull { it.lastModified() }
        return when {
            newestPrimary != null && newestHistory != null ->
                if (newestHistory.lastModified() > newestPrimary.lastModified() + 5_000L) newestHistory else newestPrimary
            newestPrimary != null -> newestPrimary
            newestHistory != null -> newestHistory
            else -> null
        }
    }

    fun showLatestOrEmpty(activity: Activity) {
        if (activity.isFinishing || activity.isDestroyed) return
        val appCtx = activity.applicationContext
        val actRef = WeakReference(activity)
        scanExecutor.execute {
            val report = runCatching {
                findLatestErrorLogFile(appCtx)?.let { buildFromLogFile(appCtx, it) }
            }.getOrNull()
            mainHandler.post {
                val target = actRef.get() ?: return@post
                if (target.isFinishing || target.isDestroyed) return@post
                if (report != null) {
                    showReportDialog(target, report)
                } else {
                    val lctx = AppSettings.wrapThemeContext(target)
                    Toast.makeText(lctx, R.string.error_report_empty_toast, Toast.LENGTH_SHORT).show()
                }
            }
        }
    }

    /**
     * Builds an in-memory synthetic error report for testing the report viewer/export UI
     * without overwriting any real persisted `last_error.log`.
     */
    fun buildDeveloperTestReport(context: Context): ReportData {
        val appCtx = context.applicationContext ?: context
        val lctx = AppSettings.wrapThemeContext(appCtx)
        val now = System.currentTimeMillis()
        val tsHuman = formatHumanTime(now)
        val report = buildString {
            append("============================================================\n")
            append("ElfHub Error Report (Developer Test)\n")
            append("============================================================\n")
            append("Timestamp   : ").append(tsHuman).append('\n')
            append("App         : ElfHub ").append(appVersionLabel(lctx)).append('\n')
            append("Device      : ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
                .append(" · Android ").append(Build.VERSION.RELEASE)
                .append(" · SDK ").append(Build.VERSION.SDK_INT).append('\n')
            append("Process     : ").append(currentProcessName(appCtx))
                .append(" (pid=").append(Process.myPid()).append(")\n")
            append("Crash Type  : DEVELOPER DIAGNOSTIC TEST\n")
            append("Error       : Synthetic test error generated from Developer Settings\n")
            append("============================================================\n")
        }
        DeveloperLogger.logIfEnabled(appCtx, "ErrorReportKit", "INFO", "Generated synthetic test error report")
        return DeveloperLogger.buildReportData(
            kind = ErrorKind.RUNTIME,
            subtitle = "DEVELOPER DIAGNOSTIC TEST",
            summary = "Synthetic test error generated from Developer Settings",
            fullText = report,
            filePrefix = "ElfHub_TestError"
        )
    }

    fun buildFromGameMessageBox(
        context: Context,
        rawTitle: String,
        rawMessage: String,
        gameRoot: String?,
        saveDir: String?,
        hasMultipleChoices: Boolean
    ): ReportData {
        val lctx = AppSettings.wrapThemeContext(context)
        val now = System.currentTimeMillis()
        val seenMtime = readSeenCrashMtime(lctx)

        val crashCandidates = ArrayList<File>(4)
        if (!saveDir.isNullOrBlank()) {
            crashCandidates.add(File(saveDir, "crash.log"))
        }
        if (!gameRoot.isNullOrBlank()) {
            crashCandidates.add(File(gameRoot, "crash.log"))
        }
        lctx.getExternalFilesDir(null)?.let { crashCandidates.add(File(it, "crash.log")) }
        crashCandidates.add(File(lctx.filesDir, "crash.log"))

        val mentionsSavedCrash = rawMessage.contains("Crash log saved to:", ignoreCase = true)
        val freshFile = crashCandidates
            .filter { it.isFile && it.length() > 0L }
            .maxByOrNull { effectiveCrashTimeMs(it) }
            ?.takeIf { f ->
                val m = effectiveCrashTimeMs(f)
                (mentionsSavedCrash && abs(now - m) < 60_000L) ||
                    (m > seenMtime && abs(now - m) < 15_000L)
            }

        val maxObservedMtime = crashCandidates
            .filter { it.isFile }
            .maxOfOrNull { minOf(effectiveCrashTimeMs(it), now + 60_000L) } ?: 0L
        writeSeenCrashMtime(lctx, maxOf(seenMtime, now + 1500L, maxObservedMtime))

        val gameTitle = resolveGameDisplayLabel(lctx, gameRoot, saveDir)

        if (freshFile != null) {
            return buildFromLogFile(lctx, freshFile, overrideGameLabel = gameTitle)
        }

        val tsHuman = formatHumanTime(now)
        val tsFile = formatFileTime(now)
        val kind = if (hasMultipleChoices) {
            ErrorKind.SCRIPT
        } else if (rawTitle.contains("Fatal", ignoreCase = true)) {
            ErrorKind.FATAL
        } else {
            ErrorKind.RUNTIME
        }
        val kindEn = when (kind) {
            ErrorKind.FATAL -> "FATAL ERROR"
            ErrorKind.SIGNAL -> "FATAL SIGNAL"
            ErrorKind.SCRIPT -> "SCRIPT ERROR"
            ErrorKind.RUNTIME -> "RUNTIME ERROR"
        }

        val cleanedRawMsg = stripSavedPathNotice(rawMessage).trim().ifEmpty { "Unknown runtime error" }
        val synthesized = buildString {
            append("============================================================\n")
            append("ElfHub Crash Report\n")
            append("============================================================\n")
            append("Timestamp   : ").append(tsHuman).append('\n')
            append("App         : ElfHub ").append(appVersionLabel(lctx)).append('\n')
            append("Device      : ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
                .append(" · Android ").append(Build.VERSION.RELEASE)
                .append(" · SDK ").append(Build.VERSION.SDK_INT).append('\n')
            if (!gameTitle.isNullOrBlank()) {
                append("Game        : ").append(gameTitle).append('\n')
            }
            if (!gameRoot.isNullOrBlank()) {
                append("Game Root   : ").append(gameRoot).append('\n')
            }
            if (!saveDir.isNullOrBlank()) {
                append("Save Dir    : ").append(saveDir).append('\n')
            }
            append("Crash Type  : ").append(kindEn).append('\n')
            append("\n[Error Details]\n")
            append(cleanedRawMsg).append('\n')
            append("============================================================\n")
        }

        val exportBytes = synthesized.toByteArray(Charsets.UTF_8).size.toLong()
        val lineCount = synthesized.lineSequence().count().coerceAtLeast(1)
        val summary = extractSummary(cleanedRawMsg, synthesized, lctx.getString(kind.labelRes))
        val subtitle = if (!gameTitle.isNullOrBlank()) "$gameTitle · $tsHuman" else tsHuman

        return ReportData(
            kind = kind,
            subtitle = sanitizeChromeText(subtitle),
            summary = summary,
            displayLogText = synthesized.trimEnd(),
            exportText = synthesized,
            totalLines = lineCount,
            totalBytes = exportBytes,
            suggestedFileName = "elfhub_error_${tsFile}.txt"
        )
    }

    fun buildFromLogFile(
        context: Context,
        file: File,
        overrideGameLabel: String? = null
    ): ReportData {
        val lctx = AppSettings.wrapThemeContext(context)
        val fallbackMs = file.lastModified().takeIf { it > 0L } ?: System.currentTimeMillis()
        val rawExport = readFileTailUtf8(file, MAX_EXPORT_BYTES)
        val normalized = normalizeCrashLogText(rawExport, fallbackMs)
        val displayLog = if (normalized.length > MAX_DISPLAY_CHARS) {
            "…\n" + normalized.takeLast(MAX_DISPLAY_CHARS)
        } else {
            normalized.trimEnd()
        }

        val latestSection = extractLatestReportSection(normalized)
        val kind = detectErrorKind(latestSection)
        val parsedTs = extractHeaderField(latestSection, "Timestamp")
            ?.takeIf { it.isNotBlank() && !it.equals("unknown", ignoreCase = true) }
            ?: formatHumanTime(fallbackMs)

        val inferredGame = overrideGameLabel ?: inferGameLabelFromFileOrLog(lctx, file, latestSection)
        val subtitle = if (!inferredGame.isNullOrBlank()) {
            "$inferredGame · $parsedTs"
        } else {
            parsedTs
        }

        val summary = extractSummary(null, latestSection, lctx.getString(kind.labelRes))
        val totalBytes = file.length().coerceAtLeast(normalized.toByteArray(Charsets.UTF_8).size.toLong())
        val lineCount = normalized.lineSequence().count().coerceAtLeast(1)
        val fileTs = formatFileTime(fallbackMs)

        return ReportData(
            kind = kind,
            subtitle = sanitizeChromeText(subtitle),
            summary = summary,
            displayLogText = displayLog,
            exportText = normalized,
            totalLines = lineCount,
            totalBytes = totalBytes,
            suggestedFileName = "elfhub_error_${fileTs}.txt"
        )
    }

    fun showReportDialog(activity: Activity, report: ReportData): Dialog? {
        if (activity.isFinishing || activity.isDestroyed) return null
        activeStandaloneDialog?.let { prev ->
            if (prev.isShowing) {
                try {
                    prev.dismiss()
                } catch (_: Throwable) {
                }
            }
        }
        val uiCtx = ContextThemeWrapper(AppSettings.wrapThemeContext(activity), AppSettings.resolveThemeRes(activity))
        val closeSpec = ErrorDialogButtonSpec(
            id = 0,
            label = uiCtx.getString(R.string.error_report_btn_close),
            isPrimary = true,
            isEscape = true,
            isReturnDefault = true
        )
        val dlg = createAndShowDialog(
            activity = activity,
            uiCtx = uiCtx,
            report = report,
            decisionSpecs = listOf(closeSpec),
            dangerPrimary = false,
            immersiveMatchWindow = false,
            onSelected = { _ -> },
            onDismissed = { closedDlg ->
                if (activeStandaloneDialog === closedDlg) {
                    activeStandaloneDialog = null
                    activeStandaloneDialogOwner = null
                }
            }
        )
        activeStandaloneDialog = dlg
        activeStandaloneDialogOwner = if (dlg != null) WeakReference(activity) else null
        return dlg
    }

    fun showInGameErrorDialog(
        activity: Activity,
        report: ReportData,
        decisionSpecs: List<ErrorDialogButtonSpec>,
        onSelected: (Int) -> Unit,
        onDismissed: () -> Unit
    ): Dialog? {
        if (activity.isFinishing || activity.isDestroyed) {
            onDismissed()
            return null
        }
        val uiCtx = ContextThemeWrapper(AppSettings.wrapThemeContext(activity), AppSettings.resolveThemeRes(activity))
        val specs = decisionSpecs.ifEmpty {
            listOf(
                ErrorDialogButtonSpec(
                    id = 0,
                    label = uiCtx.getString(R.string.error_report_btn_close),
                    isPrimary = true,
                    isEscape = true,
                    isReturnDefault = true
                )
            )
        }
        return createAndShowDialog(
            activity = activity,
            uiCtx = uiCtx,
            report = report,
            decisionSpecs = specs,
            dangerPrimary = true,
            immersiveMatchWindow = true,
            onSelected = onSelected,
            onDismissed = { onDismissed() }
        )
    }

    fun startExport(activity: Activity, report: ReportData) {
        startExport(activity, report.exportText, report.suggestedFileName)
    }

    fun startExport(activity: Activity, text: String, suggestedName: String) {
        if (activity.isFinishing || activity.isDestroyed) return
        val appCtx = activity.applicationContext
        val actRef = WeakReference(activity)
        val stagedFile = File(appCtx.filesDir, PENDING_EXPORT_FILE)
        pendingExportPayload = text
        scanExecutor.execute {
            runCatching {
                stagedFile.writeText(text, Charsets.UTF_8)
            }
            mainHandler.post {
                val target = actRef.get() ?: return@post
                if (target.isFinishing || target.isDestroyed) return@post
                val lctx = AppSettings.wrapThemeContext(target)
                try {
                    val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
                        addCategory(Intent.CATEGORY_OPENABLE)
                        type = "text/plain"
                        putExtra(Intent.EXTRA_TITLE, suggestedName)
                    }
                    @Suppress("DEPRECATION")
                    target.startActivityForResult(intent, REQ_EXPORT_ERROR_REPORT)
                } catch (t: Throwable) {
                    Log.w(TAG, "Failed to launch SAF create document for error report", t)
                    pendingExportPayload = null
                    scanExecutor.execute { runCatching { stagedFile.delete() } }
                    Toast.makeText(
                        lctx,
                        R.string.error_report_export_failed_toast,
                        Toast.LENGTH_SHORT
                    ).show()
                }
            }
        }
    }

    fun handleActivityResult(
        activity: Activity,
        requestCode: Int,
        resultCode: Int,
        data: Intent?
    ): Boolean {
        if (requestCode != REQ_EXPORT_ERROR_REPORT) return false
        val appCtx = activity.applicationContext
        val stagedFile = File(appCtx.filesDir, PENDING_EXPORT_FILE)
        val inMemoryPayload = pendingExportPayload
        pendingExportPayload = null
        if (resultCode != Activity.RESULT_OK || data?.data == null) {
            scanExecutor.execute { runCatching { stagedFile.delete() } }
            return true
        }
        val destUri = data.data ?: run {
            scanExecutor.execute { runCatching { stagedFile.delete() } }
            return true
        }
        Thread {
            val payload = inMemoryPayload ?: try {
                if (stagedFile.isFile) stagedFile.readText(Charsets.UTF_8) else null
            } catch (_: Throwable) {
                null
            }
            runCatching { stagedFile.delete() }
            val ok = if (payload != null) {
                try {
                    appCtx.contentResolver.openOutputStream(destUri)?.use { out ->
                        out.write(payload.toByteArray(Charsets.UTF_8))
                        out.flush()
                    } != null
                } catch (t: Throwable) {
                    Log.e(TAG, "Failed to export error report", t)
                    false
                }
            } else {
                false
            }
            Handler(Looper.getMainLooper()).post {
                val lctx = AppSettings.wrapThemeContext(appCtx)
                Toast.makeText(
                    lctx,
                    if (ok) R.string.error_report_exported_toast else R.string.error_report_export_failed_toast,
                    Toast.LENGTH_SHORT
                ).show()
            }
        }.start()
        return true
    }

    fun shareReport(activity: Activity, report: ReportData) {
        if (activity.isFinishing || activity.isDestroyed) return
        val appCtx = activity.applicationContext
        val actRef = WeakReference(activity)
        scanExecutor.execute {
            val prepared = try {
                val sharedDir = File(appCtx.cacheDir, ErrorReportProvider.SHARE_DIR_NAME)
                sharedDir.mkdirs()
                val cutoff = System.currentTimeMillis() - STALE_SHARE_MS
                sharedDir.listFiles()?.forEach { f ->
                    if (f.isFile && f.lastModified() < cutoff) {
                        f.delete()
                    }
                }
                val safeBase = report.suggestedFileName
                    .replace(safeFileNameRegex, "_")
                    .removeSuffix(".txt")
                    .removeSuffix(".TXT")
                    .ifBlank { "elfhub_error" }
                val nonce = UUID.randomUUID().toString().replace("-", "").take(8)
                val safeName = "${safeBase}_${nonce}.txt"
                val outFile = File(sharedDir, safeName)
                outFile.writeText(report.exportText, Charsets.UTF_8)
                outFile
            } catch (t: Throwable) {
                Log.w(TAG, "Failed to prepare shared error report", t)
                null
            }
            mainHandler.post {
                val target = actRef.get() ?: return@post
                if (target.isFinishing || target.isDestroyed) return@post
                val lctx = AppSettings.wrapThemeContext(target)
                if (prepared == null) {
                    Toast.makeText(
                        lctx,
                        R.string.error_report_share_failed_toast,
                        Toast.LENGTH_SHORT
                    ).show()
                    return@post
                }
                try {
                    val uri = Uri.Builder()
                        .scheme("content")
                        .authority(ErrorReportProvider.authority(target))
                        .appendPath(prepared.name)
                        .build()

                    val clip = ClipData.newRawUri(prepared.name, uri)
                    val sendIntent = Intent(Intent.ACTION_SEND).apply {
                        type = "text/plain"
                        putExtra(Intent.EXTRA_SUBJECT, prepared.name.removeSuffix(".txt"))
                        putExtra(Intent.EXTRA_STREAM, uri)
                        clipData = clip
                        addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                    }
                    val chooser = Intent.createChooser(
                        sendIntent,
                        lctx.getString(R.string.error_report_btn_share)
                    ).apply {
                        clipData = clip
                        addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                    }
                    target.startActivity(chooser)
                } catch (t: Throwable) {
                    Log.w(TAG, "Failed to share error report", t)
                    Toast.makeText(
                        lctx,
                        R.string.error_report_share_failed_toast,
                        Toast.LENGTH_SHORT
                    ).show()
                }
            }
        }
    }

    private fun createAndShowDialog(
        activity: Activity,
        uiCtx: Context,
        report: ReportData,
        decisionSpecs: List<ErrorDialogButtonSpec>,
        dangerPrimary: Boolean,
        immersiveMatchWindow: Boolean,
        onSelected: (Int) -> Unit,
        onDismissed: (Dialog) -> Unit
    ): Dialog? {
        val dialog = Dialog(activity)
        var dismissNotified = false
        fun notifyDismissOnce() {
            if (!dismissNotified) {
                dismissNotified = true
                onDismissed(dialog)
            }
        }
        if (activity.isFinishing || activity.isDestroyed) {
            notifyDismissOnce()
            return null
        }
        fun dp(v: Int): Int = UiKit.dpInt(uiCtx, v)

        val dm = uiCtx.resources.displayMetrics
        val isCompactLandscape = dm.heightPixels < dp(460)
        val isWideScreen = dm.widthPixels > dm.heightPixels

        val cardWidth = if (isWideScreen) {
            (dm.widthPixels * 0.78f).toInt()
                .coerceIn(dp(340), dp(580))
                .coerceAtMost((dm.widthPixels - dp(32)).coerceAtLeast(dp(280)))
        } else {
            (dm.widthPixels - dp(32)).coerceIn(dp(276), dp(440))
        }

        val maxLogHeight = if (isCompactLandscape) {
            (dm.heightPixels - dp(218)).coerceIn(dp(88), dp(175))
        } else {
            (dm.heightPixels * 0.35f).toInt().coerceIn(dp(150), dp(310))
        }

        val padH = if (isCompactLandscape) dp(18) else dp(20)
        val padTop = if (isCompactLandscape) dp(15) else dp(20)
        val padBottom = if (isCompactLandscape) dp(14) else dp(18)
        val sectionGap = if (isCompactLandscape) dp(10) else dp(13)

        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE)

        val keyMapping = SparseArray<Button>()
        var escapeButtonId: Int? = null
        var selectionMade = false

        val cardRadius = uiCtx.resources.getDimension(R.dimen.ui_radius_dialog)
        val dangerColor = uiCtx.getColor(R.color.tone_danger_fg)
        val cardSurface = GradientDrawable().apply {
            cornerRadius = cardRadius
            setColor(UiKit.surfaceDialogColor(uiCtx))
            setStroke(dp(1), uiCtx.getColor(R.color.ui_outline))
        }
        val topWashAlpha = if (UiKit.isNight(uiCtx)) 0x26 else 0x16
        val topWash = GradientDrawable(
            GradientDrawable.Orientation.TOP_BOTTOM,
            intArrayOf(
                UiKit.withAlpha(dangerColor, topWashAlpha),
                UiKit.withAlpha(dangerColor, 0),
                UiKit.withAlpha(dangerColor, 0)
            )
        ).apply {
            cornerRadius = cardRadius
        }

        val card = LinearLayout(uiCtx).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(padH, padTop, padH, padBottom)
            elevation = dp(22).toFloat()
            background = LayerDrawable(arrayOf(cardSurface, topWash))
            clipToOutline = true
            isClickable = true
        }

        // 1. Header row: Tonal danger icon + Title/Subtitle + ErrorKind chip
        val headerRow = LinearLayout(uiCtx).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }

        val badgePlateSize = if (isCompactLandscape) dp(36) else dp(40)
        val badgeIconSize = if (isCompactLandscape) dp(19) else dp(21)
        val iconBadge = View(uiCtx).apply {
            val plate = GradientDrawable().apply {
                cornerRadius = UiKit.dp(uiCtx, 12f)
                setColor(uiCtx.getColor(R.color.tone_danger_bg))
            }
            val ic = uiCtx.getDrawable(R.drawable.ic_error_report)!!.mutate().apply {
                setTint(dangerColor)
            }
            background = LayerDrawable(arrayOf(plate, ic)).apply {
                setLayerSize(1, badgeIconSize, badgeIconSize)
                setLayerGravity(1, Gravity.CENTER)
            }
        }
        headerRow.addView(iconBadge, LinearLayout.LayoutParams(badgePlateSize, badgePlateSize))

        val titleCol = LinearLayout(uiCtx).apply {
            orientation = LinearLayout.VERTICAL
        }
        val titleView = TextView(uiCtx).apply {
            text = uiCtx.getString(R.string.error_report_title)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, if (isCompactLandscape) 16.5f else 18f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(uiCtx.getColor(R.color.ui_text_primary))
            isSingleLine = true
            ellipsize = TextUtils.TruncateAt.END
        }
        titleCol.addView(titleView)

        if (report.subtitle.isNotBlank()) {
            val subView = TextView(uiCtx).apply {
                text = report.subtitle
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
                setTextColor(uiCtx.getColor(R.color.ui_text_secondary))
                isSingleLine = true
                ellipsize = TextUtils.TruncateAt.END
            }
            titleCol.addView(
                subView,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    topMargin = dp(2)
                }
            )
        }

        headerRow.addView(
            titleCol,
            LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginStart = dp(12)
                marginEnd = dp(8)
            }
        )

        val mediumFont = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        val kindChip = TextView(uiCtx).apply {
            text = uiCtx.getString(report.kind.labelRes)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            typeface = mediumFont
            setPadding(dp(9), dp(4), dp(10), dp(4))
            isSingleLine = true
        }
        UiKit.styleChip(kindChip, UiKit.Tone.DANGER, dot = true)
        headerRow.addView(
            kindChip,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
        )

        card.addView(
            headerRow,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
        )

        // 2. Concise error summary callout banner
        if (report.summary.isNotBlank()) {
            val summaryBox = TextView(uiCtx).apply {
                text = report.summary
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
                typeface = mediumFont
                setTextColor(dangerColor)
                setLineSpacing(UiKit.dp(uiCtx, 2f), 1.12f)
                maxLines = if (isCompactLandscape) 2 else 3
                ellipsize = TextUtils.TruncateAt.END
                setPadding(dp(12), dp(8), dp(12), dp(8))
                background = GradientDrawable().apply {
                    cornerRadius = UiKit.dp(uiCtx, 12f)
                    setColor(
                        UiKit.withAlpha(
                            uiCtx.getColor(R.color.tone_danger_bg),
                            if (UiKit.isNight(uiCtx)) 0xB8 else 0xDC
                        )
                    )
                    setStroke(dp(1), UiKit.withAlpha(dangerColor, 0x2E))
                }
            }
            card.addView(
                summaryBox,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    topMargin = sectionGap
                }
            )
        }

        // 3. Framed monospace diagnostic log card
        val logCard = LinearLayout(uiCtx).apply {
            orientation = LinearLayout.VERTICAL
            background = GradientDrawable().apply {
                cornerRadius = UiKit.dp(uiCtx, 14f)
                setColor(UiKit.bgColor(uiCtx))
                setStroke(dp(1), uiCtx.getColor(R.color.ui_outline))
            }
            clipToOutline = true
        }

        val logHeader = LinearLayout(uiCtx).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(12), dp(6), dp(12), dp(6))
        }
        val logTitle = TextView(uiCtx).apply {
            text = uiCtx.getString(R.string.error_report_details_label)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(uiCtx.getColor(R.color.ui_text_secondary))
        }
        val logMeta = TextView(uiCtx).apply {
            text = uiCtx.getString(
                R.string.error_report_lines_meta,
                report.totalLines,
                ElfRuntimeUtils.formatSize(report.totalBytes).ifEmpty { "${report.totalBytes} B" }
            )
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f)
            setTextColor(uiCtx.getColor(R.color.ui_text_tertiary))
        }
        logHeader.addView(logTitle, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        logHeader.addView(logMeta)
        logCard.addView(logHeader)

        val logDivider = View(uiCtx).apply {
            setBackgroundColor(uiCtx.getColor(R.color.ui_divider))
        }
        logCard.addView(logDivider, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(1)))

        val logTextView = TextView(uiCtx).apply {
            text = report.displayLogText
            typeface = Typeface.MONOSPACE
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            setTextColor(uiCtx.getColor(R.color.ui_text_primary))
            setLineSpacing(UiKit.dp(uiCtx, 2f), 1.15f)
            setPadding(dp(12), dp(9), dp(12), dp(10))
            setTextIsSelectable(true)
        }

        val logScroll = object : ScrollView(uiCtx) {
            override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
                val cappedSpec = MeasureSpec.makeMeasureSpec(maxLogHeight, MeasureSpec.AT_MOST)
                super.onMeasure(widthMeasureSpec, cappedSpec)
            }
        }.apply {
            isVerticalScrollBarEnabled = true
            isScrollbarFadingEnabled = false
            addView(
                logTextView,
                FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                )
            )
        }
        logCard.addView(
            logScroll,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
        )

        card.addView(
            logCard,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = sectionGap
            }
        )

        // 4. Action buttons: Export + Share + Close/Decision(s)
        val btnMinH = if (isCompactLandscape) dp(38) else dp(40)

        fun buildUtilityButton(
            iconRes: Int,
            labelRes: Int,
            fgColor: Int,
            bgColor: Int,
            onClick: () -> Unit
        ): Button {
            val shape = GradientDrawable().apply {
                cornerRadius = UiKit.dp(uiCtx, 12f)
                setColor(bgColor)
            }
            val ripple = RippleDrawable(
                ColorStateList.valueOf(uiCtx.getColor(R.color.ui_ripple)),
                shape,
                null
            )
            return Button(uiCtx).apply {
                text = UiKit.iconLabel(
                    uiCtx,
                    iconRes,
                    fgColor,
                    uiCtx.getString(labelRes),
                    iconDp = 16,
                    gapDp = 5
                )
                isAllCaps = false
                isSingleLine = true
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f)
                typeface = mediumFont
                setTextColor(fgColor)
                gravity = Gravity.CENTER
                minWidth = 0
                minimumWidth = 0
                minHeight = btnMinH
                minimumHeight = btnMinH
                elevation = 0f
                stateListAnimator = null
                setPadding(dp(12), dp(6), dp(13), dp(6))
                background = ripple
                setOnClickListener { onClick() }
            }
        }

        val exportBtn = buildUtilityButton(
            iconRes = R.drawable.ic_export,
            labelRes = R.string.error_report_btn_export,
            fgColor = uiCtx.getColor(R.color.ui_text_primary),
            bgColor = UiKit.surfaceVariantColor(uiCtx),
            onClick = { startExport(activity, report) }
        )

        val shareBtn = buildUtilityButton(
            iconRes = R.drawable.ic_share,
            labelRes = R.string.error_report_btn_share,
            fgColor = UiKit.primaryToneFgColor(uiCtx),
            bgColor = UiKit.primaryToneBgColor(uiCtx),
            onClick = { shareReport(activity, report) }
        )

        fun buildDecisionButton(spec: ErrorDialogButtonSpec): Button {
            return Button(uiCtx).apply {
                text = spec.label
                isAllCaps = false
                isSingleLine = true
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f)
                typeface = mediumFont
                gravity = Gravity.CENTER
                minWidth = dp(68)
                minimumWidth = dp(68)
                minHeight = btnMinH
                minimumHeight = btnMinH
                elevation = 0f
                stateListAnimator = null
                setPadding(dp(15), dp(6), dp(15), dp(6))
                if (spec.isPrimary) {
                    if (dangerPrimary) {
                        background = uiCtx.getDrawable(R.drawable.bg_btn_danger)?.mutate()
                        setTextColor(uiCtx.getColor(R.color.tone_danger_fg))
                    } else {
                        background = uiCtx.getDrawable(R.drawable.bg_btn_filled)?.mutate()
                        setTextColor(UiKit.onPrimaryColor(uiCtx))
                    }
                } else {
                    background = uiCtx.getDrawable(R.drawable.bg_btn_tonal)?.mutate()
                    setTextColor(uiCtx.getColor(R.color.ui_text_primary))
                }
                setOnClickListener {
                    if (!selectionMade) {
                        selectionMade = true
                        onSelected(spec.id)
                    }
                    if (!activity.isDestroyed && dialog.isShowing) {
                        try {
                            dialog.dismiss()
                        } catch (_: Throwable) {
                            notifyDismissOnce()
                        }
                    } else {
                        notifyDismissOnce()
                    }
                }
            }.also { btn ->
                if (spec.isReturnDefault || spec.isPrimary) {
                    keyMapping.put(KeyEvent.KEYCODE_ENTER, btn)
                    keyMapping.put(KeyEvent.KEYCODE_NUMPAD_ENTER, btn)
                }
                if (spec.isEscape) {
                    escapeButtonId = spec.id
                    keyMapping.put(KeyEvent.KEYCODE_ESCAPE, btn)
                    keyMapping.put(KeyEvent.KEYCODE_BACK, btn)
                }
            }
        }

        val stackRows = decisionSpecs.size >= 2 && cardWidth < dp(410)
        if (stackRows) {
            val topToolsRow = LinearLayout(uiCtx).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
            }
            topToolsRow.addView(
                exportBtn,
                LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            )
            topToolsRow.addView(
                shareBtn,
                LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                    marginStart = dp(8)
                }
            )
            card.addView(
                topToolsRow,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    topMargin = sectionGap + dp(2)
                }
            )

            val bottomDecisionRow = LinearLayout(uiCtx).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
            }
            decisionSpecs.forEachIndexed { idx, spec ->
                val btn = buildDecisionButton(spec)
                bottomDecisionRow.addView(
                    btn,
                    LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                        if (idx > 0) marginStart = dp(8)
                    }
                )
            }
            card.addView(
                bottomDecisionRow,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    topMargin = dp(8)
                }
            )
        } else {
            val actionRow = LinearLayout(uiCtx).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
            }
            actionRow.addView(
                exportBtn,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                )
            )
            actionRow.addView(
                shareBtn,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    marginStart = dp(8)
                }
            )
            actionRow.addView(
                Space(uiCtx),
                LinearLayout.LayoutParams(0, dp(1), 1f)
            )
            decisionSpecs.forEachIndexed { idx, spec ->
                val btn = buildDecisionButton(spec)
                actionRow.addView(
                    btn,
                    LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.WRAP_CONTENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT
                    ).apply {
                        marginStart = if (idx == 0) dp(10) else dp(8)
                    }
                )
            }
            card.addView(
                actionRow,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    topMargin = sectionGap + dp(2)
                }
            )
        }

        val backdrop = FrameLayout(activity).apply {
            setOnClickListener {
                val escId = escapeButtonId
                if (escId != null && !selectionMade) {
                    selectionMade = true
                    onSelected(escId)
                    if (!activity.isDestroyed && dialog.isShowing) {
                        try {
                            dialog.dismiss()
                        } catch (_: Throwable) {
                            notifyDismissOnce()
                        }
                    } else {
                        notifyDismissOnce()
                    }
                }
            }
            addView(
                card,
                FrameLayout.LayoutParams(
                    cardWidth,
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    Gravity.CENTER
                )
            )
        }

        dialog.setContentView(backdrop)
        dialog.setCancelable(escapeButtonId != null)
        dialog.setCanceledOnTouchOutside(escapeButtonId != null)
        dialog.setOnCancelListener {
            val escId = escapeButtonId
            if (!selectionMade && escId != null) {
                selectionMade = true
                onSelected(escId)
            }
        }
        dialog.setOnDismissListener {
            notifyDismissOnce()
        }
        dialog.setOnKeyListener { _, keyCode, event ->
            val mapped = keyMapping.get(keyCode)
            if (mapped != null) {
                if (event.action == KeyEvent.ACTION_UP && !event.isCanceled) {
                    mapped.performClick()
                }
                true
            } else if (keyCode == KeyEvent.KEYCODE_BACK) {
                true
            } else {
                false
            }
        }

        dialog.window?.apply {
            setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
            setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
            setGravity(Gravity.CENTER)
            setDimAmount(0.58f)
            addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND)
            if (immersiveMatchWindow) {
                addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE)
            }
        }

        card.alpha = 0f
        card.scaleX = 0.96f
        card.scaleY = 0.96f

        if (activity.isFinishing || activity.isDestroyed) {
            notifyDismissOnce()
            return null
        }
        try {
            dialog.show()
        } catch (e: WindowManager.BadTokenException) {
            Log.w(TAG, "Cannot show error report dialog: invalid window token", e)
            notifyDismissOnce()
            return null
        } catch (e: Exception) {
            Log.w(TAG, "Failed to show error report dialog", e)
            notifyDismissOnce()
            return null
        }

        if (immersiveMatchWindow) {
            dialog.window?.let { dlgWin ->
                @Suppress("DEPRECATION")
                dlgWin.decorView.systemUiVisibility = activity.window.decorView.systemUiVisibility
                dlgWin.clearFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE)
            }
        }

        card.animate()
            .alpha(1f)
            .scaleX(1f)
            .scaleY(1f)
            .setDuration(160L)
            .setInterpolator(DecelerateInterpolator())
            .start()

        return dialog
    }

    private fun writeJvmCrashLog(context: Context, thread: Thread, throwable: Throwable) {
        val now = System.currentTimeMillis()
        val tsHuman = formatHumanTime(now)
        val sw = StringWriter()
        throwable.printStackTrace(PrintWriter(sw))
        val procName = currentProcessName(context)
        val report = buildString {
            append("============================================================\n")
            append("ElfHub Crash Report\n")
            append("============================================================\n")
            append("Timestamp   : ").append(tsHuman).append('\n')
            append("App         : ElfHub ").append(appVersionLabel(context)).append('\n')
            append("Process     : ").append(procName).append(" · PID ").append(Process.myPid()).append('\n')
            append("Thread      : ").append(thread.name).append('\n')
            append("Device      : ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
                .append(" · Android ").append(Build.VERSION.RELEASE)
                .append(" · SDK ").append(Build.VERSION.SDK_INT).append('\n')
            append("Crash Type  : UNCAUGHT EXCEPTION\n")
            append("Exception   : ").append(throwable.javaClass.name)
            val msg = throwable.message?.trim()
            if (!msg.isNullOrEmpty()) {
                append(" - ").append(msg)
            }
            append("\n\n[JVM Stack Trace]\n")
            append(sw.toString().trimEnd()).append('\n')
            append("============================================================\n\n")
        }
        val bytes = report.toByteArray(Charsets.UTF_8)
        try {
            File(context.filesDir, "crash.log").writeBytes(bytes)
            File(context.filesDir, "crash_history.log").appendBytes(bytes)
        } catch (_: Throwable) {
        }
        try {
            context.getExternalFilesDir(null)?.let { ext ->
                File(ext, "crash.log").writeBytes(bytes)
                File(ext, "crash_history.log").appendBytes(bytes)
            }
        } catch (_: Throwable) {
        }
        try {
            AppStorage.publicRoot(context)?.let { pub ->
                if (pub.canWrite()) {
                    File(pub, "crash.log").writeBytes(bytes)
                }
            }
        } catch (_: Throwable) {
        }
    }

    private fun appVersionLabel(context: Context): String {
        val ver = BuildConfig.VERSION_NAME.takeIf { it.isNotBlank() } ?: try {
            @Suppress("DEPRECATION")
            context.packageManager.getPackageInfo(context.packageName, 0)?.versionName?.takeIf { it.isNotBlank() }
        } catch (_: Throwable) {
            null
        } ?: "unknown"
        val commit = BuildConfig.GIT_COMMIT.trim().take(7)
        return if (commit.isNotEmpty() && commit != "dev" && !ver.contains(commit, ignoreCase = true)) {
            "$ver ($commit)"
        } else {
            ver
        }
    }

    private fun currentProcessName(context: Context): String {
        if (Build.VERSION.SDK_INT >= 28) {
            return android.app.Application.getProcessName()
        }
        val myPid = Process.myPid()
        val am = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager
        return am?.runningAppProcesses?.firstOrNull { it.pid == myPid }?.processName
            ?: context.packageName
    }

    private fun collectLogCandidates(context: Context, fileName: String): List<File> {
        val out = LinkedHashSet<File>()
        val seenPaths = HashSet<String>()
        fun addCandidate(file: File) {
            val key = runCatching { file.canonicalPath }.getOrElse { file.absolutePath }
            if (seenPaths.add(key)) {
                out.add(file)
            }
        }
        addCandidate(File(context.filesDir, fileName))
        context.getExternalFilesDir(null)?.let { addCandidate(File(it, fileName)) }
        AppStorage.publicRoot(context)?.let { addCandidate(File(it, fileName)) }
        for (savesRoot in AppStorage.saveRoots(context)) {
            addCandidate(File(savesRoot, fileName))
            savesRoot.listFiles()?.forEach { sub ->
                if (sub.isDirectory && !sub.name.startsWith(".")) {
                    addCandidate(File(sub, fileName))
                }
            }
        }
        for (gamesRoot in AppStorage.gameRoots(context)) {
            addCandidate(File(gamesRoot, fileName))
            gamesRoot.listFiles()?.forEach { sub ->
                if (sub.isDirectory && !sub.name.startsWith(".")) {
                    addCandidate(File(sub, fileName))
                }
            }
        }
        return out.toList()
    }

    private fun collectCrashLogCandidates(context: Context): List<File> =
        collectLogCandidates(context, "crash.log")

    private fun collectCrashHistoryCandidates(context: Context): List<File> =
        collectLogCandidates(context, "crash_history.log")

    private fun readSeenCrashMtime(context: Context): Long {
        return try {
            val f = File(context.filesDir, SEEN_MTIME_FILE)
            if (f.isFile) f.readText(Charsets.UTF_8).trim().toLongOrNull() ?: 0L else 0L
        } catch (_: Throwable) {
            0L
        }
    }

    private fun writeSeenCrashMtime(context: Context, mtime: Long) {
        val target = File(context.filesDir, SEEN_MTIME_FILE)
        val dir = target.parentFile ?: return
        val tmp = File(dir, ".${SEEN_MTIME_FILE}.${Process.myPid()}.${System.nanoTime()}.tmp")
        try {
            dir.mkdirs()
            val payload = mtime.toString()
            tmp.writeText(payload, Charsets.UTF_8)
            if (!tmp.renameTo(target)) {
                target.writeText(payload, Charsets.UTF_8)
            }
        } catch (_: Throwable) {
        } finally {
            if (tmp.exists()) runCatching { tmp.delete() }
        }
    }

    private fun readFileHeadUtf8(file: File, maxBytes: Int): String {
        return try {
            val len = file.length()
            if (len <= 0L) return ""
            val toRead = minOf(len, maxBytes.toLong()).toInt()
            val buf = ByteArray(toRead)
            RandomAccessFile(file, "r").use { raf ->
                var off = 0
                while (off < toRead) {
                    val n = raf.read(buf, off, toRead - off)
                    if (n <= 0) break
                    off += n
                }
                String(buf, 0, off, Charsets.UTF_8)
            }
        } catch (_: Throwable) {
            ""
        }
    }

    private fun readFileTailUtf8(file: File, maxBytes: Int): String {
        return try {
            val len = file.length()
            if (len <= maxBytes) {
                file.readText(Charsets.UTF_8)
            } else {
                RandomAccessFile(file, "r").use { raf ->
                    val start = len - maxBytes
                    raf.seek(start)
                    val buf = ByteArray(maxBytes)
                    raf.readFully(buf)
                    val text = String(buf, Charsets.UTF_8)
                    val firstNewline = text.indexOf('\n')
                    if (firstNewline in 0..256) text.substring(firstNewline + 1) else text
                }
            }
        } catch (_: Throwable) {
            ""
        }
    }

    private fun normalizeCrashLogText(raw: String, fallbackTimeMs: Long): String {
        if (raw.isBlank()) return "ElfHub Crash Report\nTimestamp   : ${formatHumanTime(fallbackTimeMs)}\n"
        val cleaned = raw.replace("\r\n", "\n")
        return epochLineRegex.replace(cleaned) { m ->
            val prefix = m.groupValues[1]
            val sec = m.groupValues[2].toLongOrNull()
            val formatted = if (sec != null && sec > 0L) {
                formatHumanTime(sec * 1000L)
            } else {
                formatHumanTime(fallbackTimeMs)
            }
            "$prefix$formatted"
        }
    }

    private fun extractLatestReportSection(normalized: String): String {
        val nativeIdx = normalized.lastIndexOf("=== ElfHub Crash Report ===")
        val jvmIdx = normalized.lastIndexOf("ElfHub Crash Report\n====")
        val start = maxOf(nativeIdx, jvmIdx)
        val section = if (start > 0) normalized.substring(start) else normalized
        val closeBanner = "============================================================"
        val lastClose = section.lastIndexOf(closeBanner)
        if (lastClose >= 0) {
            val trailing = section.substring(lastClose + closeBanner.length).trim()
            if (trailing.isNotEmpty() && nativeCrashLineRegex.containsMatchIn(trailing)) {
                return trailing
            }
        }
        return section
    }

    private fun detectErrorKind(text: String): ErrorKind {
        val crashType = extractHeaderField(text, "Crash Type")?.uppercase(Locale.ROOT).orEmpty()
        return when {
            crashType.contains("SIGNAL") ||
                crashType.contains("UNCAUGHT EXCEPTION") ||
                extractHeaderField(text, "Signal")?.isNotBlank() == true -> ErrorKind.SIGNAL
            crashType.contains("FATAL") -> ErrorKind.FATAL
            crashType.contains("SCRIPT") ||
                text.contains("[VM Call Stack]", ignoreCase = true) -> ErrorKind.SCRIPT
            else -> ErrorKind.RUNTIME
        }
    }

    private fun extractHeaderField(text: String, fieldName: String): String? {
        val prefix = fieldName.lowercase(Locale.ROOT)
        for (line in text.lineSequence().take(30)) {
            val colon = line.indexOf(':')
            if (colon <= 0) continue
            val key = line.substring(0, colon).trim().lowercase(Locale.ROOT)
            if (key == prefix) {
                return line.substring(colon + 1).trim()
            }
        }
        return null
    }

    private fun stripSavedPathNotice(raw: String): String {
        val lines = raw.replace("\r\n", "\n").lines()
        val out = ArrayList<String>(lines.size)
        var skipNextPath = false
        for (line in lines) {
            val trimmed = line.trim()
            if (trimmed.equals("Crash log saved to:", ignoreCase = true)) {
                skipNextPath = true
                continue
            }
            if (skipNextPath) {
                skipNextPath = false
                if (trimmed.startsWith("/") || trimmed.endsWith(".log", ignoreCase = true)) {
                    continue
                }
            }
            out.add(line)
        }
        return out.joinToString("\n")
    }

    private fun extractSummary(
        directMessage: String?,
        fullLog: String,
        fallbackLabel: String
    ): String {
        extractHeaderField(fullLog, "Error")?.takeIf { it.isNotBlank() }?.let { err ->
            return sanitizeChromeText(err)
        }
        extractHeaderField(fullLog, "Message")?.takeIf { it.isNotBlank() }?.let { msg ->
            return sanitizeChromeText(msg)
        }
        extractHeaderField(fullLog, "Exception")?.takeIf { it.isNotBlank() }?.let { exc ->
            return sanitizeChromeText(exc)
        }
        extractHeaderField(fullLog, "Signal")?.takeIf { it.isNotBlank() }?.let { sig ->
            val fault = extractHeaderField(fullLog, "Fault Addr")?.takeIf { it.isNotBlank() }
            val combined = if (fault != null) "Signal $sig · $fault" else "Signal $sig"
            return sanitizeChromeText(combined)
        }
        val source = directMessage?.takeIf { it.isNotBlank() } ?: fullLog
        val candidate = source.lineSequence()
            .map { it.trim() }
            .firstOrNull { line ->
                line.isNotEmpty() &&
                    !line.startsWith("===") &&
                    !line.startsWith("[") &&
                    !line.equals("ElfHub Crash Report", ignoreCase = true) &&
                    !line.equals("ElfHub Error Report", ignoreCase = true) &&
                    !line.startsWith("Timestamp", ignoreCase = true) &&
                    !line.startsWith("Engine", ignoreCase = true) &&
                    !line.startsWith("Platform", ignoreCase = true) &&
                    !line.startsWith("App ", ignoreCase = true) &&
                    !line.startsWith("App:", ignoreCase = true) &&
                    !line.startsWith("Process", ignoreCase = true) &&
                    !line.startsWith("Thread", ignoreCase = true) &&
                    !line.startsWith("Device", ignoreCase = true) &&
                    !line.startsWith("PID", ignoreCase = true) &&
                    !line.startsWith("Crash Type", ignoreCase = true) &&
                    !line.startsWith("Game ", ignoreCase = true) &&
                    !line.startsWith("Game:", ignoreCase = true) &&
                    !line.startsWith("Save Dir", ignoreCase = true) &&
                    !line.startsWith("Fault Addr", ignoreCase = true)
            }
        return sanitizeChromeText(candidate ?: fallbackLabel)
    }

    private fun resolveGameTitleByToken(context: Context, token: String?): String? {
        val clean = token?.trim()?.takeIf { it.isNotEmpty() } ?: return null
        if (clean.equals("unknown", ignoreCase = true) || clean.equals("none", ignoreCase = true)) {
            return null
        }
        GameCatalog.findById(clean)?.let { return it.localizedTitle(context) }
        GameCatalog.findById(clean.lowercase(Locale.ROOT))?.let { return it.localizedTitle(context) }
        GameCatalog.entries.firstOrNull { desc ->
            desc.titleZh.equals(clean, ignoreCase = true) ||
                desc.titleJa.equals(clean, ignoreCase = true) ||
                desc.titleEn.equals(clean, ignoreCase = true) ||
                desc.ai5GameId.equals(clean, ignoreCase = true)
        }?.let { return it.localizedTitle(context) }
        if (clean.startsWith("custom_")) {
            GameList.findInstalledById(context, clean)?.entry?.let {
                return it.localizedTitle(context)
            }
        }
        return null
    }

    private fun resolveGameDisplayLabel(
        context: Context,
        gameRoot: String?,
        saveDir: String?
    ): String? {
        val gDir = gameRoot?.takeIf { it.isNotBlank() }?.let { File(it) }
        val sDir = saveDir?.takeIf { it.isNotBlank() }?.let { File(it) }
        sDir?.name?.let { resolveGameTitleByToken(context, it)?.let { title -> return title } }
        gDir?.name?.let { resolveGameTitleByToken(context, it)?.let { title -> return title } }
        if (gDir != null && gDir.isDirectory) {
            GameCatalog.matchDirectory(gDir)?.let {
                return it.localizedTitle(context)
            }
        }
        return gDir?.name ?: sDir?.name
    }

    private fun inferGameLabelFromFileOrLog(
        context: Context,
        file: File,
        logText: String
    ): String? {
        extractHeaderField(logText, "Game")?.takeIf { it.isNotBlank() }?.let { rawGame ->
            resolveGameTitleByToken(context, rawGame)?.let { return it }
            if (!rawGame.equals("unknown", ignoreCase = true) && !rawGame.equals("none", ignoreCase = true)) {
                return rawGame
            }
        }
        extractHeaderField(logText, "Save Dir")?.takeIf { it.isNotBlank() }?.let { savePath ->
            val dir = File(savePath)
            resolveGameTitleByToken(context, dir.name)?.let { return it }
        }
        extractHeaderField(logText, "Game Root")?.takeIf { it.isNotBlank() }?.let { gamePath ->
            val dir = File(gamePath)
            resolveGameTitleByToken(context, dir.name)?.let { return it }
        }
        val parent = file.parentFile
        if (parent != null &&
            parent.name != "files" &&
            parent.name != "saves" &&
            parent.name != "games" &&
            parent.name != "ElfHub" &&
            !parent.name.startsWith(".")
        ) {
            resolveGameTitleByToken(context, parent.name)?.let { return it }
            val grandName = parent.parentFile?.name
            if (grandName == "saves" || grandName == "games") {
                return parent.name
            }
        }
        val lower = logText.lowercase(Locale.ROOT)
        for (desc in GameCatalog.entries) {
            if ((desc.titleZh.isNotBlank() && lower.contains(desc.titleZh.lowercase(Locale.ROOT))) ||
                (desc.titleJa.isNotBlank() && lower.contains(desc.titleJa.lowercase(Locale.ROOT))) ||
                (desc.titleEn.isNotBlank() && lower.contains(desc.titleEn.lowercase(Locale.ROOT))) ||
                lower.contains("/${desc.id}/") ||
                lower.contains("/${desc.id}\n")
            ) {
                return desc.localizedTitle(context)
            }
        }
        return null
    }

    private fun sanitizeChromeText(raw: String): String {
        return raw
            .replace('(', ' ')
            .replace(')', ' ')
            .replace('（', ' ')
            .replace('）', ' ')
            .replace(whitespaceRegex, " ")
            .trim()
    }

    private fun formatHumanTime(ms: Long): String =
        SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date(ms))

    private fun formatFileTime(ms: Long): String =
        SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date(ms))
}
