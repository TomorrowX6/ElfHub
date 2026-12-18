package io.github.elfhub

import android.app.AlertDialog
import android.app.Dialog
import android.content.ActivityNotFoundException
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.StatFs
import android.provider.DocumentsContract
import android.view.LayoutInflater
import android.view.MenuItem
import android.view.View
import android.view.ViewGroup
import android.widget.BaseAdapter
import android.widget.Button
import android.widget.ListView
import android.widget.TextView
import android.widget.Toast
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.io.RandomAccessFile
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream

/**
 * Save Manager supporting ZIP backup/restore and inspection of AI6WIN `FLAG000..FLAG100`,
 * `Thm001..Thm100`, `onemes.dat`, and AI5WIN save files.
 */
class SaveManagerActivity : ThemedActivity(), GameAccentHost {
    companion object {
        private const val REQ_EXPORT_ZIP = 3001
        private const val REQ_IMPORT_ZIP = 3002
        private const val REQ_IMPORT_DIR = 3003
        private const val SAVE_BACKUP_KEEP = 5
        private const val SAVE_SPACE_MARGIN_BYTES = 16L * 1024L * 1024L
        private val FLAG_SLOT_REGEX = Regex("^flag(\\d{2,3})(?:\\.dat)?$", RegexOption.IGNORE_CASE)
        private val QFLAG_REGEX = Regex("^qflag(?:\\.dat)?$", RegexOption.IGNORE_CASE)
        private val SAVEDATA_SLOT_REGEX = Regex("^savedata(\\d{2,3})\\.dat$", RegexOption.IGNORE_CASE)
        private val QSAVEDATA_REGEX = Regex("^qsavedata\\.dat$", RegexOption.IGNORE_CASE)
        private val THUMB_SLOT_REGEX = Regex("^thm(\\d{2,3})(?:\\.(?:bmp|png|dat))?$", RegexOption.IGNORE_CASE)
        private val QTHM_REGEX = Regex("^qthm(?:\\.(?:bmp|png|dat))?$", RegexOption.IGNORE_CASE)
        private val DAT_SLOT_REGEX = Regex("^(?:save|data|slot)?(\\d{1,3})\\.dat$", RegexOption.IGNORE_CASE)
        private val ARCHIVE_EXTS = setOf("zip", "rar", "7z", "tar", "tgz", "gz", "bz2", "xz", "cbz", "cbr")
        private val NON_SAVE_EXTS = setOf(
            "txt", "md", "rtf", "url", "lnk", "exe", "dll", "bat", "cmd", "sh",
            "html", "htm", "pdf", "jpg", "jpeg", "gif", "webp", "mp3", "mp4", "avi",
            "zip", "rar", "7z", "tar", "tgz", "gz", "bz2", "xz", "cbz", "cbr"
        )

        @JvmStatic
        fun canonicalizeAi6SaveFileName(fileName: String): String {
            val flagMatch = FLAG_SLOT_REGEX.matchEntire(fileName)
            if (flagMatch != null && !fileName.contains('.') && flagMatch.groupValues[1].length == 3) {
                return "FLAG${flagMatch.groupValues[1]}"
            }
            if (QFLAG_REGEX.matches(fileName) && !fileName.contains('.')) {
                return "QFLAG"
            }
            val sdMatch = SAVEDATA_SLOT_REGEX.matchEntire(fileName)
            if (sdMatch != null && sdMatch.groupValues[1].length == 3) {
                return "SaveData${sdMatch.groupValues[1]}.dat"
            }
            if (QSAVEDATA_REGEX.matches(fileName)) {
                return "QSaveData.dat"
            }
            val thmMatch = THUMB_SLOT_REGEX.matchEntire(fileName)
            if (thmMatch != null && !fileName.contains('.') && thmMatch.groupValues[1].length == 3) {
                return "Thm${thmMatch.groupValues[1]}"
            }
            if (QTHM_REGEX.matches(fileName) && !fileName.contains('.')) {
                return "QThm"
            }
            if (fileName.equals("onemes.dat", ignoreCase = true)) {
                return "onemes.dat"
            }
            return fileName
        }

        @JvmStatic
        fun isAi6SaveFileName(fileName: String): Boolean {
            if (QFLAG_REGEX.matches(fileName) ||
                QSAVEDATA_REGEX.matches(fileName) ||
                SAVEDATA_SLOT_REGEX.matches(fileName) ||
                QTHM_REGEX.matches(fileName) ||
                THUMB_SLOT_REGEX.matches(fileName) ||
                fileName.equals("onemes.dat", ignoreCase = true)
            ) {
                return true
            }
            val flagMatch = FLAG_SLOT_REGEX.matchEntire(fileName)
            return flagMatch != null && flagMatch.groupValues[1].length == 3 && !fileName.contains('.')
        }

        @JvmStatic
        fun isRecognizedSaveFileName(fileName: String): Boolean {
            if (fileName.isBlank() || fileName.startsWith(".")) return false
            if (isAi6SaveFileName(fileName) ||
                FLAG_SLOT_REGEX.matches(fileName) ||
                DAT_SLOT_REGEX.matches(fileName) ||
                fileName.equals("ai6_user.ini", ignoreCase = true) ||
                fileName.equals("ai6_ini_store.ini", ignoreCase = true)
            ) {
                return true
            }
            val ext = fileName.substringAfterLast('.', "").lowercase(Locale.ROOT)
            if (ext.isEmpty() || ext in NON_SAVE_EXTS) return false
            return ext == "sav" || ext == "dat" || ext == "asd" || ext == "save" ||
                (ext.length == 3 && ext[0] == 's' && ext[1].isDigit() && ext[2].isDigit())
        }

        @JvmStatic
        fun isLikelyArchiveFile(displayName: String?, header: ByteArray, headerLen: Int): Boolean {
            if (headerLen >= 4) {
                val b0 = header[0].toInt() and 0xFF
                val b1 = header[1].toInt() and 0xFF
                val b2 = header[2].toInt() and 0xFF
                val b3 = header[3].toInt() and 0xFF
                // ZIP (local header, empty archive, spanned)
                if (b0 == 0x50 && b1 == 0x4B && ((b2 == 0x03 && b3 == 0x04) || (b2 == 0x05 && b3 == 0x06) || (b2 == 0x07 && b3 == 0x08))) {
                    return true
                }
                // RAR4 / RAR5 ("Rar!")
                if (b0 == 0x52 && b1 == 0x61 && b2 == 0x72 && b3 == 0x21) return true
                // 7-Zip
                if (headerLen >= 6 && b0 == 0x37 && b1 == 0x7A && b2 == 0xBC && b3 == 0xAF &&
                    (header[4].toInt() and 0xFF) == 0x27 && (header[5].toInt() and 0xFF) == 0x1C
                ) {
                    return true
                }
                // GZIP / BZIP2 / XZ / ZSTD
                if (b0 == 0x1F && b1 == 0x8B) return true
                if (b0 == 0x42 && b1 == 0x5A && b2 == 0x68) return true
                if (headerLen >= 6 && b0 == 0xFD && b1 == 0x37 && b2 == 0x7A && b3 == 0x58 &&
                    (header[4].toInt() and 0xFF) == 0x5A && (header[5].toInt() and 0xFF) == 0x00
                ) {
                    return true
                }
                if (b0 == 0x28 && b1 == 0xB5 && b2 == 0x2F && b3 == 0xFD) return true
            }
            val ext = displayName?.substringAfterLast('.', "")?.lowercase(Locale.ROOT).orEmpty()
            return ext.isNotEmpty() && ext in ARCHIVE_EXTS
        }

        private fun isIgnoredStageEntry(f: File): Boolean {
            val low = f.name.lowercase(Locale.ROOT)
            return low.startsWith(".") || low == "__macosx" || low == "thumbs.db" || low == "desktop.ini"
        }

        @JvmStatic
        @Throws(IOException::class)
        fun unwrapSaveStageDir(stageDir: File): File = unwrapSaveStageDir(stageDir, null)

        private fun matchPathToBuiltInGameId(stageRoot: File, dir: File, targetEngine: ElfEngine?): String? {
            val rel = runCatching { dir.relativeTo(stageRoot).path.replace('\\', '/') }.getOrDefault("")
            if (rel.isBlank() || rel == ".") return null
            val segments = rel.split('/').filter {
                it.isNotBlank() && !it.equals("save", ignoreCase = true) && !it.equals("saves", ignoreCase = true)
            }
            for (seg in segments.asReversed()) {
                val matched = GameCatalog.matchHintName(seg, targetEngine)
                if (matched != null) return matched.id
            }
            return null
        }

        private fun isBinikuFlag000File(file: File): Boolean {
            if (!file.isFile || file.length() < 5000L) return false
            return try {
                RandomAccessFile(file, "r").use { raf ->
                    val buf = ByteArray(4)
                    fun readLe32(): Long? {
                        if (raf.read(buf, 0, 4) != 4) return null
                        return (buf[0].toLong() and 0xFFL) or
                            ((buf[1].toLong() and 0xFFL) shl 8) or
                            ((buf[2].toLong() and 0xFFL) shl 16) or
                            ((buf[3].toLong() and 0xFFL) shl 24)
                    }
                    raf.seek(260L)
                    val g0 = readLe32() ?: return false
                    if (g0 > 4096L) return false
                    for (i in 0 until g0.toInt()) {
                        readLe32() ?: return false
                        readLe32() ?: return false
                        val sl = readLe32() ?: return false
                        if (sl > 65536L) return false
                        if (sl > 0L) raf.seek(raf.filePointer + sl)
                    }
                    val bc = readLe32() ?: return false
                    if (bc > 65536L) return false
                    if (bc > 0L) raf.seek(raf.filePointer + bc)
                    val wc = readLe32() ?: return false
                    if (wc < 83L || wc > 16384L) return false
                    val wBytes = ByteArray(83 * 2)
                    if (raf.read(wBytes, 0, wBytes.size) != wBytes.size) return false
                    var inRange = 0
                    var outRange = 0
                    for (i in 11..82) {
                        val w = (wBytes[i * 2].toInt() and 0xFF) or ((wBytes[i * 2 + 1].toInt() and 0xFF) shl 8)
                        if (w in 1..6) inRange++ else if (w != 0) outRange++
                    }
                    inRange >= 48 && outRange == 0
                }
            } catch (_: Throwable) {
                false
            }
        }

        @JvmStatic
        @Throws(IOException::class)
        fun unwrapSaveStageDir(stageDir: File, targetGameId: String?): File {
            val targetEntry = targetGameId?.takeIf { it.isNotBlank() }?.let { GameCatalog.findById(it) }
            val targetEngine = targetEntry?.engine

            var cur = stageDir
            for (depth in 0 until 4) {
                val entries = cur.listFiles()?.filterNot { isIgnoredStageEntry(it) } ?: break
                if (entries.size == 1 && entries[0].isDirectory) {
                    cur = entries[0]
                } else {
                    break
                }
            }
            val directSaves = cur.listFiles()?.count { it.isFile && isRecognizedSaveFileName(it.name) } ?: 0
            if (directSaves > 0) {
                val directMatch = matchPathToBuiltInGameId(stageDir, cur, targetEngine)
                if (targetEntry != null && directMatch != null && directMatch != targetEntry.id) {
                    val other = GameCatalog.findById(directMatch)?.titleZh ?: directMatch
                    throw IOException("检测到压缩包为《$other》的存档，与当前游戏《${targetEntry.titleZh}》不匹配")
                }
                return cur
            }

            // PC save archives often place readme.txt / 说明.txt / AI6Win.ini next to save/FLAG000,
            // or bundle multiple games' save folders. Scan child directories up to depth 4 and prefer
            // any directory whose path matches targetGameId, never silently importing another game's saves.
            data class Cand(
                val dir: File,
                val saveCount: Int,
                val namedSave: Boolean,
                val depth: Int,
                val matchedGameId: String?
            )
            val cands = ArrayList<Cand>()
            fun scan(dir: File, depth: Int) {
                if (depth > 4) return
                val children = dir.listFiles()?.filterNot { isIgnoredStageEntry(it) } ?: return
                if (depth > 0) {
                    val saveCount = children.count { it.isFile && isRecognizedSaveFileName(it.name) }
                    if (saveCount > 0) {
                        val namedSave = dir.name.equals("save", ignoreCase = true) ||
                            dir.name.equals("saves", ignoreCase = true)
                        val mId = matchPathToBuiltInGameId(stageDir, dir, targetEngine)
                        cands.add(Cand(dir, saveCount, namedSave, depth, mId))
                    }
                }
                for (child in children) {
                    if (child.isDirectory) scan(child, depth + 1)
                }
            }
            scan(cur, 0)
            if (cands.isEmpty()) return cur

            val pool = if (targetEntry != null) {
                val exact = cands.filter { it.matchedGameId == targetEntry.id }
                if (exact.isNotEmpty()) {
                    exact
                } else {
                    val neutral = cands.filter { it.matchedGameId == null }
                    if (neutral.isNotEmpty()) {
                        neutral
                    } else {
                        val otherId = cands.first().matchedGameId!!
                        val otherTitle = GameCatalog.findById(otherId)?.titleZh ?: otherId
                        throw IOException("检测到压缩包为《$otherTitle》的存档，与当前游戏《${targetEntry.titleZh}》不匹配")
                    }
                }
            } else {
                cands
            }

            return pool.minWith(
                compareByDescending<Cand> { it.saveCount }
                    .thenByDescending { it.namedSave }
                    .thenBy { it.depth }
            ).dir
        }

        @JvmStatic
        fun normalizeImportRelPath(rawRel: String, ai6Context: Boolean): String? {
            val sanitized = ArchiveExtractor.sanitizeRelPath(rawRel) ?: return null
            val slash = sanitized.lastIndexOf('/')
            val parent = if (slash >= 0) sanitized.substring(0, slash + 1) else ""
            val leaf = if (slash >= 0) sanitized.substring(slash + 1) else sanitized
            val canonLeaf = if (ai6Context || isAi6SaveFileName(leaf)) {
                canonicalizeAi6SaveFileName(leaf)
            } else {
                leaf
            }
            return parent + canonLeaf
        }

        // Application-scoped single-thread executor and global lock for ALL save reads/writes so
        // Activity recreation never races with an in-progress clear/export/import/delete transaction.
        private val saveTxExecutor = Executors.newSingleThreadExecutor { r ->
            Thread(r, "SaveManagerTx").apply { isDaemon = true }
        }
        private val globalTxInProgress = AtomicBoolean(false)

        @JvmStatic
        fun isTransactionInProgress(): Boolean = globalTxInProgress.get()

        private fun isBackupableSaveFile(file: File): Boolean =
            file.isFile && !file.name.startsWith(".") && !SaveBackupRestore.isDiagnosticLogFile(file.name)

        private fun collectBackupableSaveFiles(saveDir: File): List<File> {
            if (!saveDir.isDirectory) return emptyList()
            return saveDir.walkTopDown()
                .onEnter { d ->
                    d == saveDir || (!d.name.startsWith(".") && !SaveBackupRestore.isPreservedDirectoryName(d.name))
                }
                .filter(::isBackupableSaveFile)
                .toList()
        }

        private fun hasExistingSavesInDir(dir: File): Boolean =
            collectBackupableSaveFiles(dir).isNotEmpty()

        @JvmStatic
        fun listSaveBackupsFor(context: Context, gameId: String): List<File> =
            AppStorage.backupDir(context, gameId).listFiles()
                ?.filter { it.isFile && it.name.endsWith(".zip") }
                ?.sortedByDescending { it.name }
                .orEmpty()

        /**
         * Zips every save in [saveDir] (excluding dotfiles, `Screenshots/`, and diagnostic logs)
         * into `save_backups/<gameId>` before an import, clear, or restore overwrites them,
         * keeping the newest [SAVE_BACKUP_KEEP] archives. Returns null if there was nothing to back up.
         */
        @JvmStatic
        internal fun backupSavesInDir(context: Context, saveDir: File, gameId: String): File? {
            val files = collectBackupableSaveFiles(saveDir)
            if (files.isEmpty()) return null
            val dir = AppStorage.backupDir(context, gameId)
            dir.mkdirs()
            val stamp = SimpleDateFormat("yyyyMMdd_HHmmss_SSS", Locale.US).format(Date())
            val out = File(dir, "SaveData_$stamp.zip")
            val tmp = File(dir, ".${out.name}.tmp")
            try {
                ZipOutputStream(BufferedOutputStream(FileOutputStream(tmp))).use { zos ->
                    for (f in files) {
                        val zipEntry = ZipEntry("SaveData/" + f.relativeTo(saveDir).invariantSeparatorsPath)
                        val lastModified = f.lastModified()
                        if (lastModified > 0L) {
                            zipEntry.time = lastModified
                        }
                        zos.putNextEntry(zipEntry)
                        BufferedInputStream(FileInputStream(f)).use { it.copyTo(zos) }
                        zos.closeEntry()
                    }
                }
                if (!tmp.isFile || tmp.length() <= 0L) {
                    throw IOException("Backup archive is empty")
                }
                if (!tmp.renameTo(out)) {
                    throw IOException("Cannot write save backup")
                }
            } catch (e: Exception) {
                tmp.delete()
                throw e
            }
            listSaveBackupsFor(context, gameId).drop(SAVE_BACKUP_KEEP).forEach { it.delete() }
            return out
        }
    }

    private data class SaveFileItem(
        val file: File,
        val relativePath: String,
        val sizeBytes: Long,
        val lastModifiedMs: Long,
        val isLog: Boolean,
        val tagLabel: String,
        val tagTone: UiKit.Tone,
        val sortPriority: Int,
        val scenarioName: String? = null
    )

    private lateinit var gameId: String
    private lateinit var entry: ElfCatalogEntry
    private lateinit var saveDir: File
    private lateinit var listView: ListView
    private lateinit var emptyView: TextView
    private lateinit var targetTitle: TextView
    private lateinit var targetSummary: TextView
    private var files: List<SaveFileItem> = emptyList()
    private lateinit var adapter: SaveFileAdapter
    private val dateFmt = SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.getDefault())
    private val refreshGeneration = AtomicInteger(0)
    private var activeProgressDialog: Dialog? = null

    override fun activeGameAccentColor(): Int =
        if (::entry.isInitialized) entry.accentColor else UiKit.primaryColor(this)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_save_manager)
        actionBar?.setDisplayHomeAsUpEnabled(true)

        gameId = intent.getStringExtra(GameHubActivity.EXTRA_GAME_ID)
            ?: GameCatalog.entries.firstOrNull()?.id.orEmpty()
        entry = ElfRuntimeUtils.entryFor(this, gameId)
        saveDir = AppStorage.gameSaveDirPath(this, gameId)
        title = "${entry.localizedTitle(this)} · ${getString(R.string.action_save_manager)}"

        listView = findViewById(R.id.save_file_list)
        val header = LayoutInflater.from(this).inflate(R.layout.save_manager_header, listView, false)
        listView.addHeaderView(header, null, false)

        val accent = entry.accentColor
        header.findViewById<View>(R.id.save_header_card)?.background =
            UiKit.accentCard(this, accent, R.dimen.ui_radius_card, clickable = false)

        targetTitle = header.findViewById(R.id.save_target_title)
        targetSummary = header.findViewById(R.id.save_target_summary)
        emptyView = header.findViewById(R.id.save_empty_view)

        val btnImport = header.findViewById<Button>(R.id.btn_import_saves)
        val btnExport = header.findViewById<Button>(R.id.btn_export_saves)
        val btnPath = header.findViewById<Button>(R.id.btn_switch_game)
        val btnClear = header.findViewById<Button>(R.id.btn_clear_saves)

        UiKit.styleTonalAccentButton(btnImport, accent)
        UiKit.styleTonalAccentButton(btnExport, accent)
        UiKit.styleTonalAccentButton(btnPath, accent)
        UiKit.styleWhiteDangerButton(btnClear)

        btnImport.setOnClickListener {
            if (AppStorage.isMigrationInProgress()) {
                AppStorage.notifyMigrationInProgress(this)
                return@setOnClickListener
            }
            if (AppStorage.isClearingCache()) {
                AppStorage.notifyCacheClearInProgress(this)
                return@setOnClickListener
            }
            if (globalTxInProgress.get() || blockIfGameRunning()) return@setOnClickListener
            showImportChoiceDialog()
        }
        btnExport.setOnClickListener {
            if (AppStorage.isMigrationInProgress()) {
                AppStorage.notifyMigrationInProgress(this)
                return@setOnClickListener
            }
            if (AppStorage.isClearingCache()) {
                AppStorage.notifyCacheClearInProgress(this)
                return@setOnClickListener
            }
            if (globalTxInProgress.get()) return@setOnClickListener
            val exportable = files.filterNot { it.isLog }
            if (exportable.isEmpty()) {
                Toast.makeText(this, R.string.save_manager_empty, Toast.LENGTH_SHORT).show()
                return@setOnClickListener
            }
            val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                type = "application/zip"
                putExtra(Intent.EXTRA_TITLE, "${gameId}_saves.zip")
            }
            try {
                @Suppress("DEPRECATION")
                startActivityForResult(intent, REQ_EXPORT_ZIP)
            } catch (_: ActivityNotFoundException) {
                Toast.makeText(this, R.string.picker_unavailable, Toast.LENGTH_SHORT).show()
            }
        }
        btnPath.setOnClickListener {
            val path = saveDir.absolutePath
            AlertDialog.Builder(this)
                .setTitle(R.string.save_manager_switch_dir)
                .setMessage(path)
                .setPositiveButton(R.string.ok, null)
                .setNeutralButton(GamepadBridge.tr(this, "复制路径", "パスをコピー", "Copy Path")) { _, _ ->
                    val cm = getSystemService(CLIPBOARD_SERVICE) as? ClipboardManager
                    cm?.setPrimaryClip(ClipData.newPlainText("Save Directory", path))
                    Toast.makeText(
                        this,
                        GamepadBridge.tr(this, "已复制路径", "パスをコピーしました", "Path copied"),
                        Toast.LENGTH_SHORT
                    ).show()
                }
                .show()
                .also { UiKit.tintAlertDialog(it, accent) }
        }
        btnClear.setOnClickListener {
            if (AppStorage.isMigrationInProgress()) {
                AppStorage.notifyMigrationInProgress(this)
                return@setOnClickListener
            }
            if (AppStorage.isClearingCache()) {
                AppStorage.notifyCacheClearInProgress(this)
                return@setOnClickListener
            }
            if (globalTxInProgress.get() || blockIfGameRunning()) return@setOnClickListener
            if (files.isEmpty()) {
                Toast.makeText(this, R.string.save_manager_empty, Toast.LENGTH_SHORT).show()
                return@setOnClickListener
            }
            AlertDialog.Builder(this)
                .setTitle(R.string.save_manager_clear)
                .setMessage(getString(R.string.save_clear_confirm_msg, files.size))
                .setPositiveButton(R.string.confirm) { _, _ ->
                    if (!tryAcquireSaveTxLock(checkGameRunning = true)) return@setPositiveButton
                    val dlg = InstallManager.showIndefiniteDialog(
                        this,
                        getString(R.string.save_manager_clear),
                        GamepadBridge.tr(this, "正在清理存档…", "セーブデータを削除中…", "Clearing saves..."),
                        entry.accentColor
                    )
                    activeProgressDialog = dlg
                    val targetDir = saveDir
                    val appCtx = applicationContext
                    val targetGameId = gameId
                    try {
                        saveTxExecutor.execute {
                            try {
                                if (hasExistingSavesInDir(targetDir)) {
                                    val backup = backupSavesInDir(appCtx, targetDir, targetGameId)
                                    if (backup == null || !backup.isFile || backup.length() <= 0L) {
                                        throw IOException(
                                            GamepadBridge.tr(
                                                appCtx,
                                                "清空前自动备份失败，已中止删除",
                                                "消去前の自動バックアップに失敗したため中止しました",
                                                "Automatic backup failed; aborted clearing saves"
                                            )
                                        )
                                    }
                                }
                                SaveBackupRestore.clearSaveFiles(targetDir)
                                runOnUiThread {
                                    safeDismissProgress(dlg)
                                    if (!isFinishing && !isDestroyed) {
                                        refresh()
                                        Toast.makeText(this, R.string.save_cleared_toast, Toast.LENGTH_SHORT).show()
                                    }
                                }
                            } catch (e: Throwable) {
                                runOnUiThread {
                                    safeDismissProgress(dlg)
                                    if (!isFinishing && !isDestroyed) {
                                        refresh()
                                        val msg = e.message?.takeIf { it.isNotBlank() }
                                        if (msg != null) {
                                            Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
                                        }
                                    }
                                }
                            } finally {
                                globalTxInProgress.set(false)
                                runOnUiThread { safeDismissProgress(dlg) }
                            }
                        }
                    } catch (_: Throwable) {
                        globalTxInProgress.set(false)
                        safeDismissProgress(dlg)
                    }
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
                .also { UiKit.tintAlertDialog(it, accent) }
        }

        adapter = SaveFileAdapter()
        listView.adapter = adapter
        listView.setOnItemClickListener { _, _, pos, _ ->
            val idx = pos - listView.headerViewsCount
            val f = files.getOrNull(idx) ?: return@setOnItemClickListener
            showSaveFileMenu(f)
        }
        refresh()
    }

    override fun onDestroy() {
        refreshGeneration.incrementAndGet()
        try { if (activeProgressDialog?.isShowing == true) activeProgressDialog?.dismiss() } catch (_: Throwable) {}
        activeProgressDialog = null
        super.onDestroy()
    }

    private fun safeDismissProgress(dlg: Dialog) {
        if (activeProgressDialog === dlg) activeProgressDialog = null
        try { if (dlg.isShowing) dlg.dismiss() } catch (_: Throwable) {}
    }

    private fun isThisGameRunning(): Boolean =
        ElfRuntimeUtils.isGameProcessRunning(this) && AppSettings.getRunningGameId(this) == gameId

    private fun blockIfGameRunning(): Boolean {
        if (!isThisGameRunning()) return false
        val name = entry.localizedTitle(this)
        AlertDialog.Builder(this)
            .setTitle(R.string.action_save_manager)
            .setMessage(
                GamepadBridge.tr(
                    this,
                    "《$name》正在后台运行，请先退出游戏后再导入或修改存档。",
                    "「$name」が実行中です。セーブデータのインポートや変更前にゲームを終了してください。",
                    "\"$name\" is currently running. Please exit the game before importing or modifying saves."
                )
            )
            .setPositiveButton(R.string.ok, null)
            .show()
            .also { UiKit.tintAlertDialog(it, entry.accentColor) }
        return true
    }

    override fun onOptionsItemSelected(item: MenuItem): Boolean {
        if (item.itemId == android.R.id.home) {
            finish()
            return true
        }
        return super.onOptionsItemSelected(item)
    }

    private fun resolveIsAi6Game(appCtx: android.content.Context, collectedFiles: List<File>): Boolean {
        val override = ElfEngine.fromId(AppSettings.getGameEngineOverride(appCtx, gameId))
        if (override != null) return override == ElfEngine.AI6WIN

        val lctx = AppSettings.wrapThemeContext(appCtx)
        val installed = runCatching { GameList.findInstalledById(lctx, gameId) }.getOrNull()
        if (installed != null && installed.gameRoot != null) {
            return installed.effectiveEngine(lctx) == ElfEngine.AI6WIN
        }
        GameCatalog.findById(gameId)?.let { return it.engine == ElfEngine.AI6WIN }

        // Unrecognized custom game whose game directory is unavailable: infer AI6WIN vs AI5WIN
        // from actual save files rather than blindly defaulting AI5WIN `FLAG08` saves to AI6WIN.
        var sawTwoDigitFlag = false
        for (f in collectedFiles) {
            val name = f.name
            if (QFLAG_REGEX.matches(name) ||
                QSAVEDATA_REGEX.matches(name) ||
                SAVEDATA_SLOT_REGEX.matches(name) ||
                QTHM_REGEX.matches(name) ||
                THUMB_SLOT_REGEX.matches(name) ||
                name.equals("onemes.dat", ignoreCase = true)
            ) {
                return true
            }
            val m = FLAG_SLOT_REGEX.matchEntire(name)
            if (m != null) {
                val digits = m.groupValues[1]
                if (digits.length == 3 && !name.contains('.')) return true
                if (inspectAi6SaveSlot(f) != null) return true
                if (digits.length == 2) sawTwoDigitFlag = true
            }
        }
        return !sawTwoDigitFlag && entry.engine == ElfEngine.AI6WIN
    }

    private fun isSaveSlotFile(fileName: String): Boolean =
        FLAG_SLOT_REGEX.matches(fileName) || QFLAG_REGEX.matches(fileName) || DAT_SLOT_REGEX.matches(fileName)

    private fun readLe32Unsigned(raf: RandomAccessFile, buf: ByteArray): Long? {
        if (raf.read(buf, 0, 4) != 4) return null
        return (buf[0].toLong() and 0xFFL) or
            ((buf[1].toLong() and 0xFFL) shl 8) or
            ((buf[2].toLong() and 0xFFL) shl 16) or
            ((buf[3].toLong() and 0xFFL) shl 24)
    }

    /**
     * Mirrors native `ai6_save_peek_slot()`: inspects the first 260 bytes of an AI6WIN save slot
     * (`FLAG001..100` / `QFLAG`), rejects `.lib`/`flagini.mes` and boot placeholders
     * (`main.mes`/`start.mes` with `g0[48] == 0xFFFFFFFF`), and returns the saved scenario name.
     */
    private fun inspectAi6SaveSlot(file: File): String? {
        val fileLen = file.length()
        if (!file.isFile || fileLen < 264L) return null
        return try {
            RandomAccessFile(file, "r").use { raf ->
                val header = ByteArray(260)
                raf.readFully(header)
                var nul = 0
                while (nul < 260 && header[nul] != 0.toByte()) nul++
                if (nul == 0) return null
                val rawName = String(header, 0, nul, Charsets.ISO_8859_1).trim()
                if (rawName.isEmpty()) return null
                if (rawName.any { it.code < 0x20 || it.code == 0x7F }) return null
                val lower = rawName.lowercase(Locale.ROOT)
                if (lower == "flagini.mes" ||
                    lower == "liblary.lib" ||
                    lower == "library.lib" ||
                    lower.endsWith(".lib")
                ) {
                    return null
                }
                if (lower == "main.mes" || lower == "start.mes") {
                    val tmp4 = ByteArray(4)
                    var ckpt = 0xFFFFFFFFL
                    val g0Cnt = readLe32Unsigned(raf, tmp4) ?: 0L
                    if (g0Cnt in 49L..4096L) {
                        for (i in 0..48) {
                            val type = readLe32Unsigned(raf, tmp4) ?: break
                            val num = readLe32Unsigned(raf, tmp4) ?: break
                            val sl = readLe32Unsigned(raf, tmp4) ?: break
                            if (sl > 65536L) break
                            if (sl > 0L) {
                                val nextPos = raf.filePointer + sl
                                if (nextPos > fileLen) break
                                raf.seek(nextPos)
                            }
                            if (i == 48 && type == 0L) {
                                ckpt = num
                            }
                        }
                    }
                    if (ckpt == 0xFFFFFFFFL) return null
                }
                rawName
            }
        } catch (_: Throwable) {
            null
        }
    }

    private data class SaveClassification(
        val tagLabel: String,
        val tagTone: UiKit.Tone,
        val sortPriority: Int,
        val scenarioName: String? = null
    )

    private fun classifySaveFile(file: File, ai6Context: Boolean): SaveClassification {
        if (ErrorReportKit.isLogFile(file)) {
            return SaveClassification(getString(R.string.save_tag_log), UiKit.Tone.WARNING, sortPriority = 1)
        }
        val name = file.name
        if (QFLAG_REGEX.matches(name)) {
            val scenario = inspectAi6SaveSlot(file)
            return if (scenario != null) {
                SaveClassification("QUICKSAVE", UiKit.Tone.PRIMARY, sortPriority = 2, scenarioName = scenario)
            } else {
                SaveClassification("EMPTY", UiKit.Tone.NEUTRAL, sortPriority = 0)
            }
        }
        if (QTHM_REGEX.matches(name)) {
            return SaveClassification("QTHUMB", UiKit.Tone.NEUTRAL, sortPriority = 1)
        }
        val flagMatch = FLAG_SLOT_REGEX.matchEntire(name)
        if (flagMatch != null) {
            val digits = flagMatch.groupValues[1]
            val slot = digits.toIntOrNull() ?: 0
            if (slot == 0) {
                return SaveClassification("GLOBAL", UiKit.Tone.INFO, sortPriority = 1)
            }
            if (slot == 101 && digits.length == 3 && !name.contains('.')) {
                val scenario = inspectAi6SaveSlot(file)
                return if (scenario != null) {
                    SaveClassification("QUICKSAVE", UiKit.Tone.PRIMARY, sortPriority = 2, scenarioName = scenario)
                } else {
                    SaveClassification("EMPTY", UiKit.Tone.NEUTRAL, sortPriority = 0)
                }
            }
            val label = if (digits.length == 2) {
                String.format(Locale.US, "SLOT #%02d", slot)
            } else {
                String.format(Locale.US, "SLOT #%03d", slot)
            }
            if (ai6Context || (digits.length == 3 && !name.contains('.'))) {
                val scenario = inspectAi6SaveSlot(file)
                return if (scenario != null) {
                    SaveClassification(label, UiKit.Tone.PRIMARY, sortPriority = 2, scenarioName = scenario)
                } else {
                    SaveClassification("EMPTY", UiKit.Tone.NEUTRAL, sortPriority = 0)
                }
            }
            return SaveClassification(label, UiKit.Tone.PRIMARY, sortPriority = 2)
        }
        if (QSAVEDATA_REGEX.matches(name)) {
            return SaveClassification("QDATA", UiKit.Tone.NEUTRAL, sortPriority = 1)
        }
        val sdMatch = SAVEDATA_SLOT_REGEX.matchEntire(name)
        if (sdMatch != null) {
            val slot = sdMatch.groupValues[1].toIntOrNull() ?: 0
            val label = when (slot) {
                0 -> "GLOBAL"
                101 -> "QDATA"
                else -> String.format(Locale.US, "DATA #%03d", slot)
            }
            return SaveClassification(label, UiKit.Tone.NEUTRAL, sortPriority = 1)
        }
        val thumbMatch = THUMB_SLOT_REGEX.matchEntire(name)
        if (thumbMatch != null) {
            val slot = thumbMatch.groupValues[1].toIntOrNull() ?: 0
            val label = if (slot == 101) "QTHUMB" else "THUMB #${thumbMatch.groupValues[1]}"
            return SaveClassification(label, UiKit.Tone.NEUTRAL, sortPriority = 1)
        }
        if (name.equals("onemes.dat", ignoreCase = true)) {
            return SaveClassification("READ", UiKit.Tone.INFO, sortPriority = 1)
        }
        val datSlotMatch = DAT_SLOT_REGEX.matchEntire(name)
        if (datSlotMatch != null) {
            val digits = datSlotMatch.groupValues[1]
            val slot = digits.toIntOrNull() ?: 0
            return if (slot == 0) {
                SaveClassification("GLOBAL", UiKit.Tone.INFO, sortPriority = 1)
            } else {
                SaveClassification(String.format(Locale.US, "SLOT #%02d", slot), UiKit.Tone.PRIMARY, sortPriority = 2)
            }
        }
        val ext = file.extension.uppercase(Locale.ROOT)
        val fallbackLabel = if (ext.isNotEmpty()) ext else "SAVE"
        return SaveClassification(fallbackLabel, UiKit.Tone.PRIMARY, sortPriority = 1)
    }

    private fun refresh() {
        targetTitle.text = entry.localizedTitle(this)
        val gen = refreshGeneration.incrementAndGet()
        val dir = saveDir
        val appCtx = applicationContext
        try {
            saveTxExecutor.execute {
                val items = runCatching {
                    val rawFiles = collectFiles(dir)
                    val ai6Context = resolveIsAi6Game(appCtx, rawFiles)
                    rawFiles.map { f ->
                        val rel = f.relativeTo(dir).path
                        val info = classifySaveFile(f, ai6Context)
                        SaveFileItem(
                            file = f,
                            relativePath = rel,
                            sizeBytes = f.length(),
                            lastModifiedMs = f.lastModified(),
                            isLog = ErrorReportKit.isLogFile(f),
                            tagLabel = info.tagLabel,
                            tagTone = info.tagTone,
                            sortPriority = info.sortPriority,
                            scenarioName = info.scenarioName
                        )
                    }.sortedWith(
                        compareByDescending<SaveFileItem> { it.sortPriority }
                            .thenByDescending { it.lastModifiedMs }
                            .thenBy { it.relativePath }
                    )
                }.getOrDefault(emptyList())
                val totalBytes = items.sumOf { it.sizeBytes }
                runOnUiThread {
                    if (isFinishing || isDestroyed || refreshGeneration.get() != gen) return@runOnUiThread
                    files = items
                    targetSummary.text = getString(
                        R.string.save_manager_dir_summary,
                        items.size,
                        ElfRuntimeUtils.formatSize(totalBytes)
                    )
                    if (items.isEmpty()) {
                        UiKit.bindEmptyState(emptyView, R.drawable.ic_save, getString(R.string.save_manager_empty))
                        emptyView.visibility = View.VISIBLE
                    } else {
                        emptyView.visibility = View.GONE
                    }
                    adapter.notifyDataSetChanged()
                }
            }
        } catch (_: RejectedExecutionException) {
        }
    }

    private fun tryAcquireSaveTxLock(checkGameRunning: Boolean = false): Boolean {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return false
        }
        if (AppStorage.isClearingCache()) {
            AppStorage.notifyCacheClearInProgress(this)
            return false
        }
        if (checkGameRunning && blockIfGameRunning()) return false
        if (!globalTxInProgress.compareAndSet(false, true)) return false
        if (AppStorage.isMigrationInProgress()) {
            globalTxInProgress.set(false)
            AppStorage.notifyMigrationInProgress(this)
            return false
        }
        if (AppStorage.isClearingCache()) {
            globalTxInProgress.set(false)
            AppStorage.notifyCacheClearInProgress(this)
            return false
        }
        return true
    }

    private fun deleteSingleFile(file: File) {
        if (!tryAcquireSaveTxLock()) return
        try {
            saveTxExecutor.execute {
                try {
                    runCatching { file.delete() }
                } finally {
                    globalTxInProgress.set(false)
                }
                runOnUiThread {
                    if (!isFinishing && !isDestroyed) refresh()
                }
            }
        } catch (_: Throwable) {
            globalTxInProgress.set(false)
        }
    }

    private fun exportLogFileAsync(file: File) {
        val appCtx = applicationContext
        try {
            saveTxExecutor.execute {
                val report = runCatching { ErrorReportKit.buildFromLogFile(appCtx, file) }.getOrNull() ?: return@execute
                runOnUiThread {
                    if (!isFinishing && !isDestroyed) {
                        ErrorReportKit.startExport(this, report.exportText, file.name)
                    }
                }
            }
        } catch (_: RejectedExecutionException) {
        }
    }

    private fun showSaveFileMenu(item: SaveFileItem) {
        val f = item.file
        val rel = item.relativePath
        if (item.isLog) {
            val options = arrayOf(
                getString(R.string.error_report_view),
                getString(R.string.error_report_share),
                getString(R.string.error_report_btn_export),
                getString(R.string.save_delete)
            )
            AlertDialog.Builder(this)
                .setTitle("$rel · ${ElfRuntimeUtils.formatSize(item.sizeBytes)}")
                .setItems(options) { _, which ->
                    when (which) {
                        0 -> ErrorReportKit.showFromFile(this, f)
                        1 -> ErrorReportKit.shareFromFile(this, f)
                        2 -> exportLogFileAsync(f)
                        3 -> deleteSingleFile(f)
                    }
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
                .also { UiKit.tintAlertDialog(it, entry.accentColor) }
            return
        }
        val msgBase = "${ElfRuntimeUtils.formatSize(item.sizeBytes)} · ${dateFmt.format(Date(item.lastModifiedMs))}"
        val msg = if (!item.scenarioName.isNullOrBlank()) "${item.scenarioName}\n$msgBase" else msgBase
        AlertDialog.Builder(this)
            .setTitle("$rel (${item.tagLabel})")
            .setMessage(msg)
            .setPositiveButton(R.string.ok, null)
            .setNegativeButton(R.string.save_delete) { _, _ ->
                if (blockIfGameRunning()) return@setNegativeButton
                deleteSingleFile(f)
            }
            .show()
            .also { UiKit.tintAlertDialog(it, entry.accentColor) }
    }

    private fun collectFiles(dir: File): List<File> {
        if (!dir.isDirectory) return emptyList()
        val out = mutableListOf<File>()
        dir.walkTopDown()
            .onEnter { d ->
                d == dir || (!d.name.startsWith(".") && !d.name.equals("screenshots", ignoreCase = true))
            }
            .forEach { if (it.isFile && !it.name.startsWith(".")) out += it }
        return out.sortedByDescending { it.lastModified() }
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
        if (resultCode != RESULT_OK || data == null) return
        when (requestCode) {
            REQ_EXPORT_ZIP -> {
                val uri = data.data ?: return
                exportZip(uri)
            }
            REQ_IMPORT_ZIP -> {
                val uris = ArrayList<Uri>()
                val clip = data.clipData
                if (clip != null && clip.itemCount > 0) {
                    for (i in 0 until clip.itemCount) {
                        clip.getItemAt(i)?.uri?.let { uris.add(it) }
                    }
                } else {
                    data.data?.let { uris.add(it) }
                }
                if (uris.isNotEmpty()) importUris(uris)
            }
            REQ_IMPORT_DIR -> {
                val uri = data.data ?: return
                importDirectoryTreeUri(uri)
            }
        }
    }

    private fun showImportChoiceDialog() {
        val latestBackup = listSaveBackupsFor(this, gameId).firstOrNull()
        val options = mutableListOf(
            getString(R.string.save_import_opt_files),
            getString(R.string.save_import_opt_dir)
        )
        if (latestBackup != null) {
            options.add(getString(R.string.save_import_opt_restore_backup, formatBackupTime(latestBackup)))
        }
        AlertDialog.Builder(this)
            .setTitle(R.string.save_import_title)
            .setItems(options.toTypedArray()) { _, which ->
                when (which) {
                    0 -> confirmImportOverwrite { launchImportFilesPicker() }
                    1 -> confirmImportOverwrite { launchImportFolderPicker() }
                    2 -> latestBackup?.let { confirmRestoreBackup(it) }
                }
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
            .also { UiKit.tintAlertDialog(it, entry.accentColor) }
    }

    private fun confirmImportOverwrite(proceed: () -> Unit) {
        if (!hasExistingSavesInDir(saveDir)) {
            proceed()
            return
        }
        AlertDialog.Builder(this)
            .setTitle(R.string.save_import_title)
            .setMessage(R.string.save_import_overwrite_msg)
            .setPositiveButton(R.string.ok) { _, _ -> proceed() }
            .setNegativeButton(R.string.cancel, null)
            .show()
            .also { UiKit.tintAlertDialog(it, entry.accentColor) }
    }

    private fun launchImportFilesPicker() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
            putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        try {
            @Suppress("DEPRECATION")
            startActivityForResult(intent, REQ_IMPORT_ZIP)
        } catch (_: ActivityNotFoundException) {
            Toast.makeText(this, R.string.picker_unavailable, Toast.LENGTH_SHORT).show()
        }
    }

    private fun launchImportFolderPicker() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).apply {
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        try {
            @Suppress("DEPRECATION")
            startActivityForResult(intent, REQ_IMPORT_DIR)
        } catch (_: ActivityNotFoundException) {
            Toast.makeText(this, R.string.picker_unavailable, Toast.LENGTH_SHORT).show()
        }
    }

    private fun formatBackupTime(backup: File): String =
        SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.getDefault()).format(Date(backup.lastModified()))

    private fun confirmRestoreBackup(backup: File) {
        AlertDialog.Builder(this)
            .setTitle(R.string.save_import_title)
            .setMessage(getString(R.string.save_restore_backup_confirm_msg, formatBackupTime(backup)))
            .setPositiveButton(R.string.ok) { _, _ ->
                if (AppStorage.isMigrationInProgress()) {
                    AppStorage.notifyMigrationInProgress(this)
                    return@setPositiveButton
                }
                if (blockIfGameRunning()) return@setPositiveButton
                restoreFromBackup(backup)
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
            .also { UiKit.tintAlertDialog(it, entry.accentColor) }
    }

    private fun restoreFromBackup(backup: File) {
        if (!tryAcquireSaveTxLock(checkGameRunning = true)) return
        val dlg = InstallManager.showIndefiniteDialog(
            this,
            getString(R.string.save_import_title),
            getString(R.string.save_progress_restore_backup),
            entry.accentColor
        )
        activeProgressDialog = dlg
        val appCtx = applicationContext
        val dir = saveDir
        val targetGameId = gameId
        try {
            saveTxExecutor.execute {
                try {
                    val count = SaveBackupRestore.restore(backup, dir, beforeSwap = {
                        backupSavesInDir(appCtx, dir, targetGameId)
                    })
                    runOnUiThread {
                        safeDismissProgress(dlg)
                        if (!isFinishing && !isDestroyed) {
                            refresh()
                            Toast.makeText(
                                this,
                                getString(R.string.save_restore_backup_done_msg, count),
                                Toast.LENGTH_SHORT
                            ).show()
                        }
                    }
                } catch (e: Throwable) {
                    runOnUiThread {
                        safeDismissProgress(dlg)
                        if (!isFinishing && !isDestroyed) {
                            refresh()
                            val detail = e.message?.takeIf { it.isNotBlank() }
                            val msg = if (detail != null) {
                                getString(R.string.import_failed, detail)
                            } else {
                                getString(R.string.save_import_failed_toast)
                            }
                            Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
                        }
                    }
                } finally {
                    globalTxInProgress.set(false)
                    runOnUiThread { safeDismissProgress(dlg) }
                }
            }
        } catch (_: Throwable) {
            globalTxInProgress.set(false)
            safeDismissProgress(dlg)
        }
    }

    private fun stageDocumentTreeRecursive(
        appCtx: Context,
        treeUri: Uri,
        parentDocId: String,
        targetDir: File,
        workParent: File,
        noSpaceMsg: String,
        depth: Int
    ): Int {
        if (depth > 8) return 0
        val childUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, parentDocId)
        val projection = arrayOf(
            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE
        )
        var staged = 0
        val cursor = appCtx.contentResolver.query(childUri, projection, null, null, null)
            ?: throw IOException("Cannot read selected save folder")
        cursor.use { c ->
            val idIdx = c.getColumnIndex(DocumentsContract.Document.COLUMN_DOCUMENT_ID)
            val nameIdx = c.getColumnIndex(DocumentsContract.Document.COLUMN_DISPLAY_NAME)
            val mimeIdx = c.getColumnIndex(DocumentsContract.Document.COLUMN_MIME_TYPE)
            if (idIdx < 0 || nameIdx < 0) return 0
            while (c.moveToNext()) {
                val docId = c.getString(idIdx) ?: continue
                val name = c.getString(nameIdx) ?: continue
                val mime = if (mimeIdx >= 0) c.getString(mimeIdx) else null
                if (name.startsWith(".") || name.equals("__MACOSX", ignoreCase = true) ||
                    SaveBackupRestore.isPreservedDirectoryName(name)
                ) continue
                val safeRel = ArchiveExtractor.sanitizeRelPath(name)?.substringAfterLast('/') ?: continue
                if (mime == DocumentsContract.Document.MIME_TYPE_DIR) {
                    val subDir = File(targetDir, safeRel).apply { mkdirs() }
                    staged += stageDocumentTreeRecursive(appCtx, treeUri, docId, subDir, workParent, noSpaceMsg, depth + 1)
                } else {
                    val docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId)
                    staged += stageSingleRawUri(appCtx, docUri, safeRel, targetDir, workParent, noSpaceMsg)
                }
            }
        }
        return staged
    }

    private fun importDirectoryTreeUri(treeUri: Uri) {
        if (!tryAcquireSaveTxLock(checkGameRunning = true)) return
        val dlg = InstallManager.showIndefiniteDialog(
            this,
            getString(R.string.save_manager_import),
            GamepadBridge.tr(this, "正在验证并导入存档…", "セーブデータを検証・インポート中…", "Verifying and importing saves..."),
            entry.accentColor
        )
        activeProgressDialog = dlg
        val appCtx = applicationContext
        val dir = saveDir
        val noSpaceMsg = getString(R.string.import_no_space)
        try {
            saveTxExecutor.execute {
                runStagedImportTx(
                    appCtx = appCtx,
                    dir = dir,
                    dlg = dlg,
                    stagePayload = { stageDir, workParent ->
                        val rootDocId = DocumentsContract.getTreeDocumentId(treeUri)
                        stageDocumentTreeRecursive(appCtx, treeUri, rootDocId, stageDir, workParent, noSpaceMsg, 0)
                    }
                )
            }
        } catch (_: Throwable) {
            globalTxInProgress.set(false)
            safeDismissProgress(dlg)
        }
    }

    private fun exportZip(uri: Uri) {
        if (!tryAcquireSaveTxLock()) return
        val dlg = InstallManager.showIndefiniteDialog(
            this,
            getString(R.string.save_manager_export),
            GamepadBridge.tr(this, "正在导出存档…", "セーブデータをエクスポート中…", "Exporting saves..."),
            entry.accentColor
        )
        activeProgressDialog = dlg
        val appCtx = applicationContext
        val dir = saveDir
        try {
            saveTxExecutor.execute {
                try {
                    val base = dir.canonicalFile
                    val snapshot = collectFiles(dir).filterNot { ErrorReportKit.isLogFile(it) }
                    if (snapshot.isEmpty()) {
                        runCatching { DocumentsContract.deleteDocument(appCtx.contentResolver, uri) }
                        runOnUiThread {
                            safeDismissProgress(dlg)
                            if (!isFinishing && !isDestroyed) {
                                Toast.makeText(this, R.string.save_manager_empty, Toast.LENGTH_SHORT).show()
                            }
                        }
                        return@execute
                    }
                    val os = appCtx.contentResolver.openOutputStream(uri)
                        ?: throw IOException("Cannot open export destination")
                    os.use { rawOut ->
                        ZipOutputStream(BufferedOutputStream(rawOut, 256 * 1024)).use { zos ->
                            snapshot.forEach { f ->
                                val rel = f.canonicalFile.relativeTo(base).path.replace('\\', '/')
                                zos.putNextEntry(ZipEntry(rel))
                                FileInputStream(f).use { it.copyTo(zos, bufferSize = 256 * 1024) }
                                zos.closeEntry()
                            }
                        }
                    }
                    runOnUiThread {
                        safeDismissProgress(dlg)
                        if (!isFinishing && !isDestroyed) {
                            Toast.makeText(this, getString(R.string.save_export_done_toast, snapshot.size), Toast.LENGTH_SHORT).show()
                        }
                    }
                } catch (e: Throwable) {
                    runCatching { DocumentsContract.deleteDocument(appCtx.contentResolver, uri) }
                    runOnUiThread {
                        safeDismissProgress(dlg)
                        if (!isFinishing && !isDestroyed) {
                            val detail = e.message?.takeIf { it.isNotBlank() }
                            val msg = if (detail != null) {
                                "${getString(R.string.save_export_failed_toast)}: $detail"
                            } else {
                                getString(R.string.save_export_failed_toast)
                            }
                            Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
                        }
                    }
                } finally {
                    globalTxInProgress.set(false)
                    runOnUiThread { safeDismissProgress(dlg) }
                }
            }
        } catch (_: Throwable) {
            globalTxInProgress.set(false)
            safeDismissProgress(dlg)
        }
    }

    private fun stageSingleRawUri(
        appCtx: android.content.Context,
        uri: Uri,
        displayName: String?,
        stageDir: File,
        workParent: File,
        noSpaceMsg: String
    ): Int {
        val rawName = displayName?.substringAfterLast('/')?.substringAfterLast('\\')?.trim().orEmpty()
        val safeRel = ArchiveExtractor.sanitizeRelPath(rawName)
            ?.substringAfterLast('/')
            ?.takeIf { it.isNotBlank() }
            ?: throw IOException("Unsupported save file name")
        val outFile = File(stageDir, safeRel)
        val buf = ByteArray(256 * 1024)
        var copied = 0L
        var lastSpaceCheck = 0L
        val ins = appCtx.contentResolver.openInputStream(uri)
            ?: throw IOException("Cannot open selected save file")
        ins.use { rawIn ->
            BufferedOutputStream(FileOutputStream(outFile), 256 * 1024).use { fos ->
                while (true) {
                    val n = rawIn.read(buf)
                    if (n < 0) break
                    fos.write(buf, 0, n)
                    copied += n
                    if (copied - lastSpaceCheck >= 4L * 1024L * 1024L) {
                        lastSpaceCheck = copied
                        if (StatFs(workParent.absolutePath).availableBytes < SAVE_SPACE_MARGIN_BYTES) {
                            throw IOException(noSpaceMsg)
                        }
                    }
                }
            }
        }
        return if (copied > 0L) 1 else 0
    }

    private fun extractSingleArchiveUri(
        appCtx: android.content.Context,
        uri: Uri,
        stageDir: File,
        workParent: File,
        encryptedHint: String,
        noSpaceMsg: String
    ): Int {
        var stagedCount = 0
        val extractedByLibarchive = try {
            val res = ArchiveExtractor.extractUriToDirectory(
                context = appCtx,
                uri = uri,
                destDir = stageDir
            )
            if (res.passwordProtected) {
                throw IOException(encryptedHint)
            }
            stagedCount = res.filesExtracted
            true
        } catch (_: UnsatisfiedLinkError) {
            false
        }

        if (!extractedByLibarchive) {
            val buf = ByteArray(256 * 1024)
            val charsets = listOf(
                Charsets.UTF_8,
                runCatching { java.nio.charset.Charset.forName("Shift_JIS") }.getOrNull(),
                runCatching { java.nio.charset.Charset.forName("GBK") }.getOrNull()
            ).filterNotNull()
            var lastZipErr: Exception? = null
            var decodedOk = false
            for (cs in charsets) {
                runCatching { stageDir.listFiles()?.forEach { it.deleteRecursively() } }
                val stageResolver = ArchiveExtractor.CaseInsensitivePathResolver(stageDir)
                stagedCount = 0
                var stagedBytes = 0L
                var lastSpaceCheck = 0L
                try {
                    val ins = appCtx.contentResolver.openInputStream(uri)
                        ?: throw IOException("Cannot open selected archive")
                    ins.use { rawIn ->
                        ZipInputStream(BufferedInputStream(rawIn, 256 * 1024), cs).use { zis ->
                            while (true) {
                                val ze = zis.nextEntry ?: break
                                if (ze.isDirectory) {
                                    zis.closeEntry()
                                    continue
                                }
                                val rel = ArchiveExtractor.sanitizeRelPath(ze.name)
                                if (rel == null ||
                                    rel.startsWith("__MACOSX/", ignoreCase = true) ||
                                    rel.substringAfterLast('/').equals(".DS_Store", ignoreCase = true)
                                ) {
                                    zis.closeEntry()
                                    continue
                                }
                                val stagedOut = stageResolver.resolveFile(rel, createParentDirs = true)
                                    ?: throw IOException("Unsafe zip entry: ${ze.name}")
                                stagedOut.parentFile?.mkdirs()
                                BufferedOutputStream(FileOutputStream(stagedOut), 256 * 1024).use { fos ->
                                    while (true) {
                                        val n = zis.read(buf)
                                        if (n < 0) break
                                        fos.write(buf, 0, n)
                                        stagedBytes += n
                                        if (stagedBytes - lastSpaceCheck >= 4L * 1024L * 1024L) {
                                            lastSpaceCheck = stagedBytes
                                            if (StatFs(workParent.absolutePath).availableBytes < SAVE_SPACE_MARGIN_BYTES) {
                                                throw IOException(noSpaceMsg)
                                            }
                                        }
                                    }
                                }
                                zis.closeEntry()
                                stagedCount++
                            }
                        }
                    }
                    decodedOk = true
                    break
                } catch (e: IllegalArgumentException) {
                    lastZipErr = e
                }
            }
            if (!decodedOk) {
                throw lastZipErr ?: IOException("Unable to decode archive entries")
            }
        }
        return stagedCount
    }

    private fun importUris(uris: List<Uri>) {
        if (!tryAcquireSaveTxLock(checkGameRunning = true)) return
        val dlg = InstallManager.showIndefiniteDialog(
            this,
            getString(R.string.save_manager_import),
            GamepadBridge.tr(this, "正在验证并导入存档…", "セーブデータを検証・インポート中…", "Verifying and importing saves..."),
            entry.accentColor
        )
        activeProgressDialog = dlg
        val appCtx = applicationContext
        val dir = saveDir
        val encryptedHint = getString(R.string.import_encrypted_hint)
        val noSpaceMsg = getString(R.string.import_no_space)
        try {
            saveTxExecutor.execute {
                runStagedImportTx(
                    appCtx = appCtx,
                    dir = dir,
                    dlg = dlg,
                    stagePayload = { stageDir, workParent ->
                        var stagedCount = 0
                        for (uri in uris) {
                            val displayName = ArchiveExtractor.querySafDisplayName(appCtx, uri)
                                ?: uri.lastPathSegment?.substringAfterLast('/')
                            val header = ByteArray(16)
                            val headerLen = runCatching {
                                appCtx.contentResolver.openInputStream(uri)?.use { it.read(header) } ?: 0
                            }.getOrDefault(0).coerceAtLeast(0)
                            if (isLikelyArchiveFile(displayName, header, headerLen)) {
                                stagedCount += extractSingleArchiveUri(
                                    appCtx, uri, stageDir, workParent, encryptedHint, noSpaceMsg
                                )
                            } else {
                                stagedCount += stageSingleRawUri(
                                    appCtx, uri, displayName, stageDir, workParent, noSpaceMsg
                                )
                            }
                        }
                        stagedCount
                    }
                )
            }
        } catch (_: Throwable) {
            globalTxInProgress.set(false)
            safeDismissProgress(dlg)
        }
    }

    private fun runStagedImportTx(
        appCtx: Context,
        dir: File,
        dlg: Dialog,
        stagePayload: (stageDir: File, workParent: File) -> Int
    ) {
        var stageDir: File? = null
        var rollbackDir: File? = null
        var rollbackAttempted = false
        var rollbackComplete = true
        try {
            dir.parentFile?.let { savesRoot ->
                savesRoot.mkdirs()
                AppStorage.ensureNoMedia(savesRoot)
            }
            dir.mkdirs()
            val workParent = dir.parentFile?.takeIf { it.isDirectory || it.mkdirs() } ?: AppStorage.cacheDir(appCtx)
            val stamp = System.currentTimeMillis()
            val resolvedStageDir = File(workParent, ".import_stage_${dir.name}_$stamp")
            val resolvedRollbackDir = File(workParent, ".import_rollback_${dir.name}_$stamp")
            stageDir = resolvedStageDir
            rollbackDir = resolvedRollbackDir
            resolvedStageDir.mkdirs()
            val stagedCount = stagePayload(resolvedStageDir, workParent)
            if (stagedCount <= 0) throw IOException("Archive contains no valid save files")

            val payloadRoot = unwrapSaveStageDir(resolvedStageDir, gameId)
            val canonSave = dir.canonicalFile
            val canonSavePrefix = canonSave.path + File.separator
            val liveResolver = ArchiveExtractor.CaseInsensitivePathResolver(canonSave)
            val stagedFiles = payloadRoot.walkTopDown()
                .onEnter { d ->
                    d == payloadRoot || (!d.name.startsWith(".") && !SaveBackupRestore.isPreservedDirectoryName(d.name))
                }
                .filter { f ->
                    if (!f.isFile) return@filter false
                    val relPath = f.relativeTo(payloadRoot).path.replace('\\', '/')
                    !relPath.split('/').any { it.equals("__macosx", ignoreCase = true) } &&
                        !f.name.equals(".DS_Store", ignoreCase = true) &&
                        !f.name.equals("Thumbs.db", ignoreCase = true) &&
                        !f.name.equals("desktop.ini", ignoreCase = true) &&
                        !f.name.startsWith("._") &&
                        !SaveBackupRestore.isDiagnosticLogFile(f.name)
                }
                .toList()
            val ai6Context = resolveIsAi6Game(appCtx, stagedFiles)
            if (ai6Context && gameId != "biniku" && gameId != "biniku_gaiden") {
                val flag0 = stagedFiles.firstOrNull { it.name.equals("FLAG000", ignoreCase = true) }
                if (flag0 != null && isBinikuFlag000File(flag0)) {
                    throw IOException("检测到所选文件为《媚肉之香》的存档，与当前游戏《${entry.localizedTitle(appCtx)}》不匹配，已取消导入")
                }
            }
            val planned = ArrayList<Triple<File, File, List<File>>>(stagedFiles.size)
            val plannedTargetsLower = HashSet<String>(stagedFiles.size)
            for (src in stagedFiles) {
                val rel = normalizeImportRelPath(src.relativeTo(payloadRoot).path, ai6Context) ?: continue
                val relLower = rel.lowercase(Locale.ROOT)
                if (!plannedTargetsLower.add(relLower)) continue
                val variants = liveResolver.findCaseVariants(rel)
                val dst = if (ai6Context || isAi6SaveFileName(rel.substringAfterLast('/'))) {
                    File(canonSave, rel).canonicalFile
                } else if (variants.isNotEmpty()) {
                    variants[0]
                } else {
                    liveResolver.resolveFile(rel, createParentDirs = false)?.canonicalFile ?: continue
                }
                if (!dst.path.startsWith(canonSavePrefix)) continue
                planned.add(Triple(src, dst, variants))
            }
            if (planned.isEmpty()) throw IOException("Archive contains no valid save files")

            if (hasExistingSavesInDir(dir)) {
                backupSavesInDir(appCtx, dir, gameId)
            }

            val movedToRollback = ArrayList<Pair<File, File>>()
            val backedUpPaths = HashSet<String>()
            val writtenTargets = LinkedHashSet<File>()
            var appliedCount = 0

            fun moveFile(from: File, to: File) {
                val toParent = to.parentFile ?: throw IOException("Missing parent")
                toParent.mkdirs()
                if (from.renameTo(to)) return
                val tmp = File(toParent, ".${to.name}.$stamp.tmp")
                try {
                    from.copyTo(tmp, overwrite = true, bufferSize = 256 * 1024)
                    if (!tmp.renameTo(to)) {
                        tmp.copyTo(to, overwrite = true, bufferSize = 256 * 1024)
                        tmp.delete()
                    }
                    from.delete()
                } catch (t: Throwable) {
                    runCatching { tmp.delete() }
                    throw t
                }
            }

            try {
                for ((src, dst, variants) in planned) {
                    for (variant in variants) {
                        if (variant.isFile && backedUpPaths.add(variant.path)) {
                            val origRel = variant.relativeTo(canonSave).path.replace('\\', '/')
                            val bak = File(resolvedRollbackDir, origRel)
                            moveFile(variant, bak)
                            movedToRollback.add(bak to variant)
                        }
                    }
                    writtenTargets.add(dst)
                    moveFile(src, dst)
                    appliedCount++
                }
            } catch (applyErr: Throwable) {
                rollbackAttempted = true
                rollbackComplete = true
                for (written in writtenTargets) runCatching { if (written.exists()) written.delete() }
                for ((bak, origLive) in movedToRollback.asReversed()) {
                    val restored = runCatching {
                        origLive.parentFile?.mkdirs()
                        if (origLive.exists()) origLive.delete()
                        bak.renameTo(origLive) || run { bak.copyTo(origLive, overwrite = true, bufferSize = 256 * 1024); bak.delete(); true }
                    }.getOrDefault(false)
                    if (!restored) rollbackComplete = false
                }
                throw applyErr
            }

            runOnUiThread {
                safeDismissProgress(dlg)
                if (!isFinishing && !isDestroyed) {
                    refresh()
                    Toast.makeText(this, getString(R.string.save_import_done_toast, appliedCount), Toast.LENGTH_SHORT).show()
                }
            }
        } catch (e: Throwable) {
            runOnUiThread {
                safeDismissProgress(dlg)
                if (!isFinishing && !isDestroyed) {
                    refresh()
                    val detail = e.message?.takeIf { it.isNotBlank() }
                    val msg = if (detail != null) {
                        getString(R.string.import_failed, detail)
                    } else {
                        getString(R.string.save_import_failed_toast)
                    }
                    Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
                }
            }
        } finally {
            stageDir?.let { runCatching { it.deleteRecursively() } }
            if (!rollbackAttempted || rollbackComplete) {
                rollbackDir?.let { runCatching { it.deleteRecursively() } }
            }
            globalTxInProgress.set(false)
            runOnUiThread { safeDismissProgress(dlg) }
        }
    }

    private class SaveItemViewHolder(
        val title: TextView,
        val meta: TextView,
        val chip1: TextView?,
        val chip2: TextView?,
        val chip3: TextView?
    ) {
        var boundTone: UiKit.Tone? = null
    }

    private inner class SaveFileAdapter : BaseAdapter() {
        override fun getCount(): Int = files.size
        override fun getItem(position: Int): SaveFileItem = files[position]
        override fun getItemId(position: Int): Long = position.toLong()

        override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
            val view: View
            val holder: SaveItemViewHolder
            if (convertView != null && convertView.tag is SaveItemViewHolder) {
                view = convertView
                holder = view.tag as SaveItemViewHolder
            } else {
                view = LayoutInflater.from(this@SaveManagerActivity)
                    .inflate(R.layout.list_item_entry, parent, false)
                holder = SaveItemViewHolder(
                    title = view.findViewById(R.id.title),
                    meta = view.findViewById(R.id.meta),
                    chip1 = view.findViewById(R.id.chip1),
                    chip2 = view.findViewById(R.id.chip2),
                    chip3 = view.findViewById(R.id.chip3)
                )
                holder.chip2?.visibility = View.GONE
                holder.chip3?.visibility = View.GONE
                view.tag = holder
            }
            val item = getItem(position)
            holder.title.text = item.relativePath
            val metaBase = "${ElfRuntimeUtils.formatSize(item.sizeBytes)} · ${dateFmt.format(Date(item.lastModifiedMs))}"
            holder.meta.text =
                if (!item.scenarioName.isNullOrBlank()) "${item.scenarioName} · $metaBase" else metaBase
            holder.chip1?.let { chip ->
                chip.visibility = View.VISIBLE
                chip.text = item.tagLabel
                if (holder.boundTone != item.tagTone) {
                    if (item.tagTone == UiKit.Tone.PRIMARY) {
                        UiKit.styleAccentChip(chip, entry.accentColor)
                    } else {
                        UiKit.styleChip(chip, item.tagTone)
                    }
                    holder.boundTone = item.tagTone
                }
            }
            return view
        }
    }
}
