package io.github.elfhub

import android.app.ActivityManager
import android.content.Context
import android.os.Build
import android.os.Process
import android.util.Log
import java.io.BufferedReader
import java.io.File
import java.io.FileOutputStream
import java.io.InputStreamReader
import java.io.RandomAccessFile
import java.text.SimpleDateFormat
import java.util.ArrayDeque
import java.util.Date
import java.util.Locale
import java.util.concurrent.TimeUnit

/**
 * Persistent full debug log recorder, live logcat collector, process recovery helper,
 * and all-in-one diagnostic bundle builder shared by the main UI process and `:game`.
 */
object DeveloperLogger {
    private const val TAG = "ElfHubDev"
    const val FULL_LOG_FILE_NAME = "full_debug.log"
    private const val MAX_LOG_BYTES = 6L * 1024L * 1024L
    private const val DEFAULT_READ_LIMIT_BYTES = 512 * 1024
    private const val MAX_DISPLAY_CHARS = 64 * 1024

    private val writeLock = Any()

    data class LogStats(
        val file: File,
        val activeBytes: Long,
        val backupBytes: Long,
        val activeLines: Int
    ) {
        val totalBytes: Long get() = activeBytes + backupBytes
        val exists: Boolean get() = activeBytes > 0L || backupBytes > 0L
    }

    fun fullLogFile(context: Context): File {
        val appCtx = context.applicationContext ?: context
        return File(appCtx.filesDir, FULL_LOG_FILE_NAME)
    }

    fun backupLogFile(context: Context): File {
        val primary = fullLogFile(context)
        return File(primary.parentFile, "${primary.name}.1")
    }

    fun logIfEnabled(context: Context, tag: String, level: String, message: String) {
        if (!DeveloperConfig.load(context).fullLogEnabled) return
        appendLine(context, tag, level, message)
    }

    fun appendLine(context: Context, tag: String, level: String, message: String) {
        val cleaned = message.replace("\r\n", "\n").replace('\r', '\n').trimEnd()
        if (cleaned.isEmpty()) return
        val ts = SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS", Locale.US).format(Date())
        val pid = Process.myPid()
        val formatted = buildString {
            for (line in cleaned.lineSequence()) {
                append(ts)
                append(" [").append(level).append('/').append(tag).append("] (pid=").append(pid).append(") ")
                append(line).append('\n')
            }
        }
        synchronized(writeLock) {
            try {
                val target = fullLogFile(context)
                target.parentFile?.mkdirs()
                if (target.isFile && target.length() >= MAX_LOG_BYTES) {
                    val backup = backupLogFile(context)
                    if (backup.exists()) backup.delete()
                    target.renameTo(backup)
                }
                FileOutputStream(target, true).use { out ->
                    out.write(formatted.toByteArray(Charsets.UTF_8))
                }
            } catch (t: Throwable) {
                Log.w(TAG, "Failed writing developer full log", t)
            }
        }
    }

    fun stats(context: Context): LogStats {
        val primary = fullLogFile(context)
        val backup = backupLogFile(context)
        val activeBytes = if (primary.isFile) primary.length() else 0L
        val backupBytes = if (backup.isFile) backup.length() else 0L
        val activeLines = if (primary.isFile && activeBytes > 0L) countLinesBounded(primary) else 0
        return LogStats(
            file = primary,
            activeBytes = activeBytes,
            backupBytes = backupBytes,
            activeLines = activeLines
        )
    }

    private fun countLinesBounded(file: File): Int {
        var count = 0
        val buf = ByteArray(16 * 1024)
        return try {
            file.inputStream().use { input ->
                while (true) {
                    val n = input.read(buf)
                    if (n <= 0) break
                    for (i in 0 until n) {
                        if (buf[i] == '\n'.code.toByte()) count++
                    }
                }
            }
            if (count == 0 && file.length() > 0L) 1 else count
        } catch (_: Throwable) {
            0
        }
    }

    fun readFullLogText(context: Context, maxBytes: Int = DEFAULT_READ_LIMIT_BYTES): String {
        val primary = fullLogFile(context)
        val backup = backupLogFile(context)
        val primaryText = readTailUtf8(primary, maxBytes)
        if (primaryText.length >= maxBytes / 2 || !backup.isFile || backup.length() <= 0L) {
            return primaryText
        }
        val remaining = (maxBytes - primaryText.toByteArray(Charsets.UTF_8).size).coerceAtLeast(0)
        if (remaining < 4096) return primaryText
        val backupText = readTailUtf8(backup, remaining)
        if (backupText.isEmpty()) return primaryText
        return buildString {
            append("--- [Rotated Backup: ").append(backup.name).append("] ---\n")
            append(backupText)
            if (!backupText.endsWith('\n')) append('\n')
            append("--- [Active Log: ").append(primary.name).append("] ---\n")
            append(primaryText)
        }
    }

    fun clearDebugLogs(context: Context): Int {
        var deleted = 0
        val appCtx = context.applicationContext ?: context
        synchronized(writeLock) {
            val targets = LinkedHashSet<File>()
            targets.add(fullLogFile(appCtx))
            targets.add(backupLogFile(appCtx))
            appCtx.getExternalFilesDir(null)?.let { extDir ->
                targets.add(File(extDir, FULL_LOG_FILE_NAME))
                targets.add(File(extDir, "${FULL_LOG_FILE_NAME}.1"))
            }
            for (f in targets) {
                if (f.isFile && f.delete()) deleted++
            }
        }
        return deleted
    }

    internal fun readTailLinesBounded(reader: BufferedReader, maxBytes: Int): String {
        val limit = maxBytes.coerceAtLeast(1)
        val ring = ArrayDeque<Pair<String, Int>>()
        var totalBytes = 0
        var line: String?
        while (reader.readLine().also { line = it } != null) {
            val l = line ?: break
            val lineBytes = l.toByteArray(Charsets.UTF_8).size + 1
            if (lineBytes >= limit) {
                ring.clear()
                val trimmed = if (l.length > limit) l.takeLast(limit) else l
                val trimmedBytes = trimmed.toByteArray(Charsets.UTF_8).size + 1
                ring.addLast(trimmed to trimmedBytes)
                totalBytes = trimmedBytes
                continue
            }
            while (ring.isNotEmpty() && totalBytes + lineBytes > limit) {
                totalBytes -= ring.removeFirst().second
            }
            ring.addLast(l to lineBytes)
            totalBytes += lineBytes
        }
        if (ring.isEmpty()) return ""
        val sb = StringBuilder(totalBytes.coerceAtLeast(64))
        for ((l, _) in ring) {
            sb.append(l).append('\n')
        }
        return sb.toString().trimEnd()
    }

    fun captureLogcat(maxLines: Int = 2500): String {
        val clamped = maxLines.coerceIn(100, 10_000)
        return try {
            val proc = ProcessBuilder("logcat", "-d", "-v", "threadtime", "-t", clamped.toString())
                .redirectErrorStream(true)
                .start()
            var captured = ""
            val readerThread = Thread {
                try {
                    BufferedReader(InputStreamReader(proc.inputStream, Charsets.UTF_8)).use { reader ->
                        captured = readTailLinesBounded(reader, DEFAULT_READ_LIMIT_BYTES)
                    }
                } catch (_: Throwable) {
                }
            }
            readerThread.start()
            val finished = proc.waitFor(4, TimeUnit.SECONDS)
            if (!finished) {
                proc.destroyForcibly()
            }
            readerThread.join(1000L)
            captured
        } catch (t: Throwable) {
            "logcat unavailable: ${t.javaClass.simpleName}: ${t.message}"
        }
    }

    fun findGameProcessPids(context: Context): List<Int> {
        return try {
            val am = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager
                ?: return emptyList()
            val target = "${context.packageName}:game"
            am.runningAppProcesses.orEmpty()
                .filter { it.processName == target }
                .map { it.pid }
        } catch (_: Throwable) {
            emptyList()
        }
    }

    fun killGameProcesses(context: Context): Int {
        val pids = findGameProcessPids(context)
        var killed = 0
        for (pid in pids) {
            try {
                Process.killProcess(pid)
                killed++
            } catch (_: Throwable) {
            }
        }
        if (killed > 0) {
            logIfEnabled(context, TAG, "WARN", "Killed :game process pids=$pids via Developer Settings")
        }
        return killed
    }

    internal fun buildReportData(
        kind: ErrorReportKit.ErrorKind,
        subtitle: String,
        summary: String,
        fullText: String,
        filePrefix: String
    ): ErrorReportKit.ReportData {
        val normalized = fullText.replace("\r\n", "\n").replace('\r', '\n').ifBlank { "(empty)" }
        val display = if (normalized.length > MAX_DISPLAY_CHARS) {
            "... (showing tail ${MAX_DISPLAY_CHARS / 1024} KB of ${normalized.length / 1024} KB; copy/export/share includes full text)\n\n" +
                normalized.takeLast(MAX_DISPLAY_CHARS)
        } else {
            normalized
        }
        val ts = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val bytes = normalized.toByteArray(Charsets.UTF_8).size.toLong()
        val lines = normalized.lineSequence().count().coerceAtLeast(1)
        return ErrorReportKit.ReportData(
            kind = kind,
            subtitle = subtitle,
            summary = summary,
            displayLogText = display,
            exportText = normalized,
            totalLines = lines,
            totalBytes = bytes,
            suggestedFileName = "${filePrefix}_${ts}.txt"
        )
    }

    fun formatBytes(bytes: Long): String {
        if (bytes < 1024L) return "$bytes B"
        val kb = bytes / 1024.0
        if (kb < 1024.0) return String.format(Locale.US, "%.1f KB", kb)
        val mb = kb / 1024.0
        if (mb < 1024.0) return String.format(Locale.US, "%.1f MB", mb)
        return String.format(Locale.US, "%.2f GB", mb / 1024.0)
    }

    @JvmOverloads
    fun buildDiagnosticBundleText(
        context: Context,
        includeLogcat: Boolean = true
    ): String {
        val appCtx = context.applicationContext ?: context
        val devCfg = DeveloperConfig.load(appCtx)
        val ts = SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date())
        val latestErrorFile = ErrorReportKit.findLatestErrorLogFile(appCtx)
        val fullLogText = readFullLogText(appCtx, 256 * 1024)
        val logcatText = if (includeLogcat) captureLogcat(1500) else ""
        val am = appCtx.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager
        val memInfo = ActivityManager.MemoryInfo()
        val ramSummary = if (am != null && run { am.getMemoryInfo(memInfo); memInfo.totalMem > 0L }) {
            "${formatBytes(memInfo.availMem)} / ${formatBytes(memInfo.totalMem)}"
        } else {
            "N/A"
        }

        return buildString {
            append("============================================================\n")
            append("ElfHub Diagnostic Bundle\n")
            append("============================================================\n")
            append("Generated   : ").append(ts).append('\n')
            append("App Version : ").append(BuildConfig.VERSION_NAME)
                .append(" (code=").append(BuildConfig.VERSION_CODE)
                .append(", debug=").append(BuildConfig.DEBUG).append(")\n")
            append("Package     : ").append(appCtx.packageName).append('\n')
            append("Device      : ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
                .append(" (").append(Build.DEVICE).append(" / ").append(Build.HARDWARE).append(")\n")
            append("Android     : ").append(Build.VERSION.RELEASE)
                .append(" (SDK ").append(Build.VERSION.SDK_INT).append(")\n")
            append("ABIs        : ").append(Build.SUPPORTED_ABIS.joinToString(", "))
                .append(" | 64-bit=").append(Process.is64Bit()).append('\n')
            append("RAM         : ").append(ramSummary).append('\n')
            append("Storage Mode: ").append(if (AppSettings.prefersPublicStorage(appCtx)) "Public" else "Private")
                .append(" | Active=").append(AppStorage.activeDisplayPath(appCtx)).append('\n')
            append("Dev Settings: ").append(DeveloperConfig.toJson(devCfg).toString()).append("\n\n")

            append("============================================================\n")
            append("Latest Crash / Error Log\n")
            append("============================================================\n")
            if (latestErrorFile != null && latestErrorFile.isFile) {
                append("File: ").append(latestErrorFile.absolutePath)
                    .append(" (").append(latestErrorFile.length()).append(" B)\n")
                append(readTailUtf8(latestErrorFile, 64 * 1024)).append("\n\n")
            } else {
                append("(none)\n\n")
            }

            append("============================================================\n")
            append("Persistent Full Debug Log\n")
            append("============================================================\n")
            if (fullLogText.isNotBlank()) {
                append("File: ").append(fullLogFile(appCtx).absolutePath).append('\n')
                append(fullLogText)
                if (!fullLogText.endsWith('\n')) append('\n')
                append('\n')
            } else {
                append("(empty - enable Full Log in Developer Settings to record)\n\n")
            }

            if (includeLogcat) {
                append("============================================================\n")
                append("Live Logcat Snapshot\n")
                append("============================================================\n")
                append(logcatText.ifBlank { "(empty)" }).append('\n')
            }
        }
    }

    private fun readTailUtf8(file: File, maxBytes: Int): String {
        if (!file.isFile || maxBytes <= 0) return ""
        return try {
            val len = file.length()
            if (len <= 0L) return ""
            RandomAccessFile(file, "r").use { raf ->
                val start = (len - maxBytes.toLong()).coerceAtLeast(0L)
                raf.seek(start)
                val toRead = (len - start).toInt()
                val bytes = ByteArray(toRead)
                raf.readFully(bytes)
                val raw = String(bytes, Charsets.UTF_8)
                if (start > 0L) {
                    val firstNl = raw.indexOf('\n')
                    val trimmed = if (firstNl in 0 until raw.length - 1) raw.substring(firstNl + 1) else raw
                    "... (truncated earlier $start bytes)\n$trimmed"
                } else {
                    raw
                }
            }
        } catch (_: Throwable) {
            ""
        }
    }
}
