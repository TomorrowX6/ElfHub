package io.github.elfhub

import android.app.AlertDialog
import android.app.Dialog
import android.content.ActivityNotFoundException
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Intent
import android.content.res.ColorStateList
import android.net.Uri
import android.os.Bundle
import android.os.StatFs
import android.os.SystemClock
import android.view.LayoutInflater
import android.view.MenuItem
import android.view.View
import android.view.ViewGroup
import android.widget.BaseAdapter
import android.widget.Button
import android.widget.ListView
import android.widget.ProgressBar
import android.widget.TextView
import android.widget.Toast
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.util.Collections
import java.util.Locale
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

/**
 * Lossless local translation patch / MOD manager styled after AliceHub's ModManagerActivity.
 * Supports Chinese patch overlays (`xermaoarchive.bin`, `AI6Win_CN.ini`, loose `.arc`/`.mes`/`.bin` overrides)
 * with automatic original-file backup into `.elfhub_backup/` and one-tap lossless restoration.
 */
class ModManagerActivity : ThemedActivity(), GameAccentHost {
    companion object {
        private const val REQ_PICK_PATCH = 4001
        private const val BACKUP_DIR_NAME = ".elfhub_backup"
        private const val ADDED_MANIFEST = ".added_files.txt"
        private const val STATE_RUNNING = 0
        private const val STATE_CANCELLED = 1
        private const val STATE_APPLYING = 2
        private const val PATCH_SPACE_MARGIN_BYTES = 48L * 1024L * 1024L
        private const val APPLY_SPACE_MARGIN_BYTES = 24L * 1024L * 1024L
        private val PAYLOAD_DIR_NAMES = setOf("data", "mes", "layer", "music", "voice", "effect", "cg", "bgm", "se", "script", "patch")
        private val DOC_ONLY_EXTENSIONS = setOf("txt", "md", "html", "htm", "url", "rtf", "nfo", "pdf", "lnk")

        // Application-scoped single-thread executor and global lock matching SaveManagerActivity so
        // Activity recreation never interrupts an in-progress apply/restore or starts a concurrent one.
        private val ioExecutor = Executors.newSingleThreadExecutor { r ->
            Thread(r, "ModManagerIO").apply { isDaemon = true }
        }
        private val globalModTxInProgress = AtomicBoolean(false)

        @JvmStatic
        fun isTransactionInProgress(): Boolean = globalModTxInProgress.get()
    }

    private enum class ApplyResult { APPLIED, WIN_ONLY }

    private data class BackupFileItem(
        val file: File,
        val relativePath: String,
        val sizeBytes: Long
    )

    private data class ModSnapshot(
        val gameRoot: File?,
        val backedUpFiles: List<BackupFileItem>,
        val addedCount: Int,
        val hasCnPatch: Boolean
    )

    private lateinit var gameId: String
    private lateinit var entry: ElfCatalogEntry
    private var gameRoot: File? = null
    private lateinit var listView: ListView
    private lateinit var titleView: TextView
    private lateinit var summaryView: TextView
    private lateinit var emptyView: TextView
    private lateinit var btnOnlineCn: Button
    private lateinit var btnInstall: Button
    private var backedUpFiles: List<BackupFileItem> = emptyList()
    private var latestSnapshot: ModSnapshot? = null
    private lateinit var adapter: BackupAdapter
    private val refreshGeneration = AtomicInteger(0)
    @Volatile
    private var activeCancelFlag: AtomicBoolean? = null
    @Volatile
    private var activeOpState: AtomicInteger? = null
    @Volatile
    private var activeNetConnections: MutableSet<HttpURLConnection>? = null
    private var activeProgressDialog: Dialog? = null

    override fun activeGameAccentColor(): Int =
        if (::entry.isInitialized) entry.accentColor else UiKit.primaryColor(this)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_mod_manager)
        actionBar?.setDisplayHomeAsUpEnabled(true)

        gameId = intent.getStringExtra(GameHubActivity.EXTRA_GAME_ID)
            ?: GameCatalog.entries.firstOrNull()?.id.orEmpty()
        entry = ElfRuntimeUtils.entryFor(this, gameId)
        title = "${entry.localizedTitle(this)} · ${getString(R.string.mod_mgr_activity_title)}"

        listView = findViewById(R.id.mod_mgr_version_list)
        val header = LayoutInflater.from(this).inflate(R.layout.mod_manager_header, listView, false)
        listView.addHeaderView(header, null, false)

        val accent = entry.accentColor
        header.findViewById<View>(R.id.mod_mgr_header_card)?.background =
            UiKit.accentCard(this, accent, R.dimen.ui_radius_card, clickable = false)

        titleView = header.findViewById(R.id.mod_mgr_title)
        summaryView = header.findViewById(R.id.mod_mgr_summary)
        emptyView = header.findViewById(R.id.mod_mgr_empty_view)

        btnOnlineCn = header.findViewById(R.id.btn_mod_mgr_online_cn)
        btnInstall = header.findViewById(R.id.btn_mod_mgr_install)
        val btnDir = header.findViewById<Button>(R.id.btn_mod_mgr_switch_game)
        val btnRestore = header.findViewById<Button>(R.id.btn_mod_mgr_restore)

        bindOnlineCnButton()
        btnInstall.setOnClickListener { pickPatchArchive() }
        OnlineInstaller.refreshCatalogAsync(this) {
            runOnUiThread {
                if (!isFinishing && !isDestroyed) {
                    bindOnlineCnButton()
                }
            }
        }

        UiKit.styleTonalAccentButton(btnDir, accent)
        UiKit.styleWhiteDangerButton(btnRestore)
        btnDir.setOnClickListener {
            val path = gameRoot?.absolutePath ?: "-"
            AlertDialog.Builder(this)
                .setTitle(R.string.mod_mgr_game_dir)
                .setMessage(path)
                .setPositiveButton(R.string.ok, null)
                .setNeutralButton(GamepadBridge.tr(this, "复制路径", "パスをコピー", "Copy Path")) { _, _ ->
                    val cm = getSystemService(CLIPBOARD_SERVICE) as? ClipboardManager
                    cm?.setPrimaryClip(ClipData.newPlainText("Game Directory", path))
                    Toast.makeText(
                        this,
                        GamepadBridge.tr(this, "已复制路径", "パスをコピーしました", "Path copied"),
                        Toast.LENGTH_SHORT
                    ).show()
                }
                .show()
                .also { UiKit.tintAlertDialog(it, accent) }
        }
        btnRestore.setOnClickListener { confirmRestore() }

        adapter = BackupAdapter()
        listView.adapter = adapter
        refresh()
    }

    override fun onDestroy() {
        refreshGeneration.incrementAndGet()
        val opState = activeOpState
        val cancelFlag = activeCancelFlag
        val netConns = activeNetConnections
        if (opState != null && cancelFlag != null && opState.compareAndSet(STATE_RUNNING, STATE_CANCELLED)) {
            cancelFlag.set(true)
            if (netConns != null) {
                OnlineInstaller.disconnectConnectionsAsync(netConns)
            }
        }
        activeOpState = null
        activeCancelFlag = null
        activeNetConnections = null
        try { if (activeProgressDialog?.isShowing == true) activeProgressDialog?.dismiss() } catch (_: Throwable) {}
        activeProgressDialog = null
        super.onDestroy()
    }

    override fun onOptionsItemSelected(item: MenuItem): Boolean {
        if (item.itemId == android.R.id.home) {
            finish()
            return true
        }
        return super.onOptionsItemSelected(item)
    }

    private fun bindOnlineCnButton() {
        val accent = entry.accentColor
        val cdnBase = if (OnlineInstaller.hasOnlineCnPatch(this, gameId)) OnlineInstaller.cdnUrlForGame(gameId) else null
        if (cdnBase != null) {
            btnOnlineCn.visibility = View.VISIBLE
            btnOnlineCn.background = UiKit.accentButtonBackground(this, accent, 14f)
            btnOnlineCn.setTextColor(UiKit.contrastOn(accent))
            btnOnlineCn.setOnClickListener { onOnlineCnPatchClicked(cdnBase) }
            UiKit.styleTonalAccentButton(btnInstall, accent)
            (btnInstall.layoutParams as? ViewGroup.MarginLayoutParams)?.marginStart = UiKit.dpInt(this, 4)
        } else {
            btnOnlineCn.visibility = View.GONE
            btnInstall.background = UiKit.accentButtonBackground(this, accent, 14f)
            btnInstall.setTextColor(UiKit.contrastOn(accent))
            (btnInstall.layoutParams as? ViewGroup.MarginLayoutParams)?.marginStart = 0
        }
    }

    private fun isBackupMetadataFile(bdir: File, file: File): Boolean {
        if (file.parentFile != bdir) return false
        return file.name == ADDED_MANIFEST || file.name == "$ADDED_MANIFEST.tmp"
    }

    private fun listBackedUpFiles(bdir: File?): List<File> {
        if (bdir == null || !bdir.isDirectory) return emptyList()
        return bdir.walkTopDown()
            .filter { it.isFile && !isBackupMetadataFile(bdir, it) }
            .sortedBy { it.name }
            .toList()
    }

    private fun refresh() {
        titleView.text = entry.localizedTitle(this)
        val gen = refreshGeneration.incrementAndGet()
        val appCtx = applicationContext
        val currentRoot = gameRoot
        try {
            ioExecutor.execute {
                val snapshot = runCatching {
                    val root = currentRoot ?: GameList.findInstalledById(AppSettings.wrapThemeContext(appCtx), gameId)?.gameRoot
                    val bdir = root?.let { File(it, BACKUP_DIR_NAME) }
                    val rawBackups = listBackedUpFiles(bdir)
                    val items = rawBackups.map { f ->
                        val rel = if (bdir != null) f.relativeTo(bdir).path else f.name
                        BackupFileItem(f, rel, f.length())
                    }
                    val added = readAddedManifest(bdir)
                    val hasCn = root?.let { GameCatalog.hasChinesePatch(it) } == true
                    ModSnapshot(root, items, added.size, hasCn)
                }.getOrNull() ?: return@execute

                runOnUiThread {
                    if (isFinishing || isDestroyed || refreshGeneration.get() != gen) return@runOnUiThread
                    gameRoot = snapshot.gameRoot
                    latestSnapshot = snapshot
                    backedUpFiles = snapshot.backedUpFiles
                    val totalTouched = snapshot.backedUpFiles.size + snapshot.addedCount
                    summaryView.text = when {
                        snapshot.hasCnPatch && totalTouched > 0 ->
                            "${getString(R.string.mod_mgr_status_cn_installed)} · $totalTouched"
                        snapshot.hasCnPatch -> getString(R.string.mod_mgr_status_cn_installed)
                        totalTouched > 0 -> getString(R.string.mod_mgr_status_files, totalTouched)
                        else -> getString(R.string.mod_mgr_status_none)
                    }
                    if (snapshot.backedUpFiles.isEmpty()) {
                        val emptyText = if (snapshot.hasCnPatch) {
                            getString(R.string.mod_mgr_status_cn_installed)
                        } else {
                            getString(R.string.mod_mgr_empty)
                        }
                        UiKit.bindEmptyState(emptyView, R.drawable.ic_extension, emptyText)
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

    private fun isThisGameRunning(): Boolean =
        ElfRuntimeUtils.isGameProcessRunning(this) && AppSettings.getRunningGameId(this) == gameId

    private fun blockIfGameRunning(): Boolean {
        if (!isThisGameRunning()) return false
        val name = entry.localizedTitle(this)
        AlertDialog.Builder(this)
            .setTitle(R.string.mod_mgr_activity_title)
            .setMessage(
                GamepadBridge.tr(
                    this,
                    "《$name》正在后台运行，请先退出游戏后再安装或卸载补丁。",
                    "「$name」が実行中です。パッチのインストール・アンインストール前にゲームを終了してください。",
                    "\"$name\" is currently running. Please exit the game before installing or uninstalling patches."
                )
            )
            .setPositiveButton(R.string.ok, null)
            .show()
            .also { UiKit.tintAlertDialog(it, entry.accentColor) }
        return true
    }

    private fun ensureSpaceAvailable(
        dir: File,
        neededBytes: Long,
        noSpaceMsg: String = getString(R.string.import_no_space)
    ) {
        val target = if (dir.exists()) dir else (dir.parentFile ?: dir)
        val avail = StatFs(target.absolutePath).availableBytes
        if (avail < neededBytes) {
            throw IOException(noSpaceMsg)
        }
    }

    private fun tryAcquireModTxLock(): Boolean {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return false
        }
        if (AppStorage.isClearingCache()) {
            AppStorage.notifyCacheClearInProgress(this)
            return false
        }
        if (blockIfGameRunning() || !globalModTxInProgress.compareAndSet(false, true)) return false
        if (AppStorage.isMigrationInProgress()) {
            globalModTxInProgress.set(false)
            AppStorage.notifyMigrationInProgress(this)
            return false
        }
        if (AppStorage.isClearingCache()) {
            globalModTxInProgress.set(false)
            AppStorage.notifyCacheClearInProgress(this)
            return false
        }
        return true
    }

    private fun pickPatchArchive() {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        if (AppStorage.isClearingCache()) {
            AppStorage.notifyCacheClearInProgress(this)
            return
        }
        if (globalModTxInProgress.get() || blockIfGameRunning()) return
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        try {
            @Suppress("DEPRECATION")
            startActivityForResult(intent, REQ_PICK_PATCH)
        } catch (_: ActivityNotFoundException) {
            Toast.makeText(this, R.string.picker_unavailable, Toast.LENGTH_SHORT).show()
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_PICK_PATCH && resultCode == RESULT_OK) {
            val uri = data?.data ?: return
            installPatchArchive(uri)
        }
    }

    private fun safeDismissActiveProgress(dlg: Dialog) {
        if (activeProgressDialog === dlg) activeProgressDialog = null
        try { if (dlg.isShowing) dlg.dismiss() } catch (_: Throwable) {}
    }

    private fun requireGameRootOrToast(): File? {
        val root = gameRoot
        if (root != null) return root
        Toast.makeText(
            this,
            GamepadBridge.tr(
                this,
                "正在加载游戏目录，请稍候重试",
                "ゲームフォルダを読み込み中です。しばらくしてから再試行してください",
                "Loading game directory, please try again shortly"
            ),
            Toast.LENGTH_SHORT
        ).show()
        return null
    }

    private fun onOnlineCnPatchClicked(cdnBase: String) {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        if (AppStorage.isClearingCache()) {
            AppStorage.notifyCacheClearInProgress(this)
            return
        }
        if (globalModTxInProgress.get() || blockIfGameRunning()) return
        if (requireGameRootOrToast() == null) return
        if (!AppSettings.isOnlineInstallEnabled(this)) {
            AlertDialog.Builder(this)
                .setTitle(R.string.online_disclaimer_title)
                .setMessage(buildOnlineDisclaimerText())
                .setPositiveButton(R.string.online_disclaimer_agree) { _, _ ->
                    AppSettings.setOnlineInstallEnabled(this, true)
                    installOnlineCnPatch(cdnBase)
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
                .applyOnlineDisclaimerTypography()
                .also { UiKit.tintAlertDialog(it, entry.accentColor) }
            return
        }
        installOnlineCnPatch(cdnBase)
    }

    private fun installOnlineCnPatch(cdnBase: String) {
        val root = requireGameRootOrToast() ?: return
        if (!tryAcquireModTxLock()) return
        val cancelled = AtomicBoolean(false)
        val opState = AtomicInteger(STATE_RUNNING)
        val activeConns = Collections.synchronizedSet(HashSet<HttpURLConnection>())
        activeCancelFlag = cancelled
        activeOpState = opState
        activeNetConnections = activeConns

        val onColor = UiKit.accentOnSurface(this, entry.accentColor)
        val dlg = Dialog(this).apply {
            setContentView(R.layout.progress_dialog)
            setTitle(R.string.mod_mgr_activity_title)
            setCancelable(false)
            setCanceledOnTouchOutside(false)
            findViewById<TextView>(R.id.text)?.text = getString(R.string.mod_mgr_online_fetching)
            findViewById<ProgressBar>(R.id.progress_bar)?.apply {
                visibility = View.VISIBLE
                isIndeterminate = true
                indeterminateTintList = ColorStateList.valueOf(onColor)
                progressTintList = ColorStateList.valueOf(onColor)
            }
            findViewById<View>(R.id.btn_bg_install)?.visibility = View.GONE
            findViewById<View>(R.id.btn_pause_install)?.visibility = View.GONE
            findViewById<Button>(R.id.btn_cancel_install)?.apply {
                visibility = View.VISIBLE
                setOnClickListener {
                    if (opState.compareAndSet(STATE_RUNNING, STATE_CANCELLED)) {
                        cancelled.set(true)
                        isEnabled = false
                        OnlineInstaller.disconnectConnectionsAsync(activeConns)
                    }
                }
            }
        }
        activeProgressDialog = dlg
        if (!isFinishing && !isDestroyed) dlg.show()

        val textView = dlg.findViewById<TextView>(R.id.text)
        val bar = dlg.findViewById<ProgressBar>(R.id.progress_bar)
        val cancelBtn = dlg.findViewById<Button>(R.id.btn_cancel_install)
        val appCtx = applicationContext
        val noSpaceMsg = getString(R.string.import_no_space)
        val readOnlyMsg = getString(R.string.linked_path_read_only_error)
        var lastUiUpdateMs = 0L

        try {
            ioExecutor.execute {
            val cacheDir = AppStorage.cacheDir(appCtx)
            val stage = File(cacheDir, "online_patch_${System.currentTimeMillis()}")
            try {
                if (LinkedGameStorage.isLinkedPath(appCtx, root) && !LinkedGameStorage.isDirectoryWritable(root)) {
                    throw IOException(readOnlyMsg)
                }
                val manifest = OnlineInstaller.fetchManifest(
                    cdnBaseUrl = cdnBase,
                    checkAbort = { if (cancelled.get()) throw InstallCancelledException() },
                    activeConnections = activeConns
                )
                if (cancelled.get()) throw InstallCancelledException()
                val cnEntries = OnlineInstaller.findOnlineCnPatchEntries(manifest)
                if (cnEntries.isEmpty()) {
                    runOnUiThread {
                        safeDismissActiveProgress(dlg)
                        if (!isFinishing && !isDestroyed) {
                            Toast.makeText(this, R.string.mod_mgr_online_not_found, Toast.LENGTH_LONG).show()
                        }
                    }
                    return@execute
                }
                var archiveTotalBytes = 0L
                for (e in cnEntries) {
                    archiveTotalBytes = ArchiveExtractor.saturatingAddBytes(archiveTotalBytes, e.size.coerceAtLeast(0L))
                }
                val preflightNeeded = ArchiveExtractor.saturatingAddBytes(
                    ArchiveExtractor.saturatingMul2Bytes(archiveTotalBytes),
                    PATCH_SPACE_MARGIN_BYTES
                )
                ensureSpaceAvailable(cacheDir, preflightNeeded, noSpaceMsg)
                ensureSpaceAvailable(root, preflightNeeded, noSpaceMsg)

                val zipDir = File(stage, ".zips").apply { mkdirs() }
                val extractDir = File(stage, "payload").apply { mkdirs() }
                for (patchEntry in cnEntries) {
                    if (cancelled.get()) throw InstallCancelledException()
                    val destZip = File(zipDir, patchEntry.path.substringAfterLast('/'))
                    OnlineInstaller.downloadAndVerifyPatchZip(
                        cdnBase = cdnBase,
                        entry = patchEntry,
                        destZip = destZip,
                        cancelled = cancelled,
                        activeConnections = activeConns
                    ) { done, total, phase ->
                        val now = SystemClock.elapsedRealtime()
                        if (phase == "download" && now - lastUiUpdateMs < 150L && done < total) return@downloadAndVerifyPatchZip
                        lastUiUpdateMs = now
                        runOnUiThread {
                            if (isFinishing || isDestroyed || !dlg.isShowing) return@runOnUiThread
                            if (phase == "verify") {
                                bar?.isIndeterminate = true
                                textView?.text = getString(R.string.mod_mgr_online_verifying)
                            } else {
                                bar?.isIndeterminate = false
                                bar?.progress = if (total > 0L) ((done * 1000L) / total).toInt().coerceIn(0, 1000) else 0
                                textView?.text = getString(
                                    R.string.mod_mgr_online_downloading,
                                    OnlineInstaller.formatSize(done),
                                    OnlineInstaller.formatSize(total)
                                )
                            }
                        }
                    }
                    runOnUiThread {
                        if (isFinishing || isDestroyed || !dlg.isShowing) return@runOnUiThread
                        bar?.isIndeterminate = true
                        textView?.text = getString(R.string.mod_mgr_online_applying)
                    }
                    OnlineInstaller.extractVerifiedZip(destZip, extractDir, cancelled)
                    destZip.delete()
                }
                if (cancelled.get() || !opState.compareAndSet(STATE_RUNNING, STATE_APPLYING)) {
                    throw InstallCancelledException()
                }
                runOnUiThread {
                    if (!isFinishing && !isDestroyed && dlg.isShowing) {
                        cancelBtn?.isEnabled = false
                    }
                }
                val applyResult = applyStagedPatchDir(extractDir, root, noSpaceMsg)
                stage.deleteRecursively()
                runOnUiThread {
                    safeDismissActiveProgress(dlg)
                    if (!isFinishing && !isDestroyed) {
                        when (applyResult) {
                            ApplyResult.WIN_ONLY -> {
                                AlertDialog.Builder(this)
                                    .setTitle(R.string.mod_mgr_activity_title)
                                    .setMessage(R.string.mod_mgr_win_only_error)
                                    .setPositiveButton(R.string.ok, null)
                                    .show()
                                    .also { UiKit.tintAlertDialog(it, entry.accentColor) }
                            }
                            ApplyResult.APPLIED -> {
                                refresh()
                                Toast.makeText(this, R.string.mod_mgr_applied_toast, Toast.LENGTH_SHORT).show()
                            }
                        }
                    }
                }
            } catch (_: InstallCancelledException) {
                stage.deleteRecursively()
                runOnUiThread {
                    safeDismissActiveProgress(dlg)
                    if (!isFinishing && !isDestroyed) {
                        Toast.makeText(this, R.string.install_cancelled_toast, Toast.LENGTH_SHORT).show()
                    }
                }
            } catch (e: Exception) {
                stage.deleteRecursively()
                runOnUiThread {
                    safeDismissActiveProgress(dlg)
                    if (!isFinishing && !isDestroyed) {
                        refresh()
                        Toast.makeText(this, getString(R.string.import_failed, e.message ?: "unknown"), Toast.LENGTH_LONG).show()
                    }
                }
            } finally {
                if (activeCancelFlag === cancelled) activeCancelFlag = null
                if (activeOpState === opState) activeOpState = null
                if (activeNetConnections === activeConns) activeNetConnections = null
                globalModTxInProgress.set(false)
            }
            }
        } catch (_: RejectedExecutionException) {
            if (activeCancelFlag === cancelled) activeCancelFlag = null
            if (activeOpState === opState) activeOpState = null
            if (activeNetConnections === activeConns) activeNetConnections = null
            globalModTxInProgress.set(false)
            safeDismissActiveProgress(dlg)
        }
    }

    private fun installPatchArchive(uri: Uri) {
        val root = requireGameRootOrToast() ?: return
        if (!tryAcquireModTxLock()) return
        val cancelled = AtomicBoolean(false)
        val opState = AtomicInteger(STATE_RUNNING)
        activeCancelFlag = cancelled
        activeOpState = opState
        activeNetConnections = null

        val onColor = UiKit.accentOnSurface(this, entry.accentColor)
        val progress = Dialog(this).apply {
            setContentView(R.layout.progress_dialog)
            setTitle(R.string.mod_mgr_activity_title)
            setCancelable(false)
            setCanceledOnTouchOutside(false)
            findViewById<TextView>(R.id.text)?.text = getString(R.string.import_extracting)
            findViewById<ProgressBar>(R.id.progress_bar)?.apply {
                visibility = View.VISIBLE
                isIndeterminate = true
                indeterminateTintList = ColorStateList.valueOf(onColor)
                progressTintList = ColorStateList.valueOf(onColor)
            }
            findViewById<View>(R.id.btn_bg_install)?.visibility = View.GONE
            findViewById<View>(R.id.btn_pause_install)?.visibility = View.GONE
            findViewById<Button>(R.id.btn_cancel_install)?.apply {
                visibility = View.VISIBLE
                setOnClickListener {
                    if (opState.compareAndSet(STATE_RUNNING, STATE_CANCELLED)) {
                        cancelled.set(true)
                        isEnabled = false
                    }
                }
            }
        }
        val textView = progress.findViewById<TextView>(R.id.text)
        val cancelBtn = progress.findViewById<Button>(R.id.btn_cancel_install)
        val appCtx = applicationContext
        val noSpaceMsg = getString(R.string.import_no_space)
        val readOnlyMsg = getString(R.string.linked_path_read_only_error)
        activeProgressDialog = progress
        if (!isFinishing && !isDestroyed) progress.show()

        try {
            ioExecutor.execute {
            val cacheDir = AppStorage.cacheDir(appCtx)
            val stage = File(cacheDir, "patch_${System.currentTimeMillis()}")
            try {
                if (LinkedGameStorage.isLinkedPath(appCtx, root) && !LinkedGameStorage.isDirectoryWritable(root)) {
                    throw IOException(readOnlyMsg)
                }
                val archiveSize = ArchiveExtractor.querySafSizeBytes(appCtx, uri).coerceAtLeast(0L)
                val preflightNeeded = if (archiveSize > 0L) {
                    ArchiveExtractor.saturatingAddBytes(
                        ArchiveExtractor.saturatingMul2Bytes(archiveSize),
                        PATCH_SPACE_MARGIN_BYTES
                    )
                } else {
                    PATCH_SPACE_MARGIN_BYTES
                }
                ensureSpaceAvailable(cacheDir, preflightNeeded, noSpaceMsg)
                ensureSpaceAvailable(root, preflightNeeded, noSpaceMsg)

                val res = ArchiveExtractor.extractUriToDirectory(
                    context = appCtx,
                    uri = uri,
                    destDir = stage,
                    isCancelled = { cancelled.get() }
                )
                if (res.passwordProtected) {
                    stage.deleteRecursively()
                    runOnUiThread {
                        safeDismissActiveProgress(progress)
                        if (!isFinishing && !isDestroyed) {
                            Toast.makeText(this, R.string.import_encrypted_hint, Toast.LENGTH_LONG).show()
                        }
                    }
                    return@execute
                }
                if (cancelled.get() || !opState.compareAndSet(STATE_RUNNING, STATE_APPLYING)) {
                    throw InstallCancelledException()
                }
                runOnUiThread {
                    if (!isFinishing && !isDestroyed && progress.isShowing) {
                        cancelBtn?.isEnabled = false
                        textView?.text = getString(R.string.mod_mgr_applying)
                    }
                }
                val applyResult = applyStagedPatchDir(stage, root, noSpaceMsg)
                stage.deleteRecursively()
                runOnUiThread {
                    safeDismissActiveProgress(progress)
                    if (!isFinishing && !isDestroyed) {
                        when (applyResult) {
                            ApplyResult.WIN_ONLY -> {
                                AlertDialog.Builder(this)
                                    .setTitle(R.string.mod_mgr_activity_title)
                                    .setMessage(R.string.mod_mgr_win_only_error)
                                    .setPositiveButton(R.string.ok, null)
                                    .show()
                                    .also { UiKit.tintAlertDialog(it, entry.accentColor) }
                            }
                            ApplyResult.APPLIED -> {
                                refresh()
                                Toast.makeText(this, R.string.mod_mgr_applied_toast, Toast.LENGTH_SHORT).show()
                            }
                        }
                    }
                }
            } catch (_: InstallCancelledException) {
                stage.deleteRecursively()
                runOnUiThread {
                    safeDismissActiveProgress(progress)
                    if (!isFinishing && !isDestroyed) {
                        Toast.makeText(this, R.string.install_cancelled_toast, Toast.LENGTH_SHORT).show()
                    }
                }
            } catch (e: Exception) {
                stage.deleteRecursively()
                runOnUiThread {
                    safeDismissActiveProgress(progress)
                    if (!isFinishing && !isDestroyed) {
                        refresh()
                        Toast.makeText(this, getString(R.string.import_failed, e.message ?: "unknown"), Toast.LENGTH_LONG).show()
                    }
                }
            } finally {
                if (activeCancelFlag === cancelled) activeCancelFlag = null
                if (activeOpState === opState) activeOpState = null
                globalModTxInProgress.set(false)
            }
            }
        } catch (_: RejectedExecutionException) {
            if (activeCancelFlag === cancelled) activeCancelFlag = null
            if (activeOpState === opState) activeOpState = null
            globalModTxInProgress.set(false)
            safeDismissActiveProgress(progress)
        }
    }

    private fun isIgnoredPatchEntry(payloadRoot: File, file: File): Boolean {
        val low = file.name.lowercase(Locale.ROOT)
        if (low == ".ds_store" || low == "thumbs.db" || low == "desktop.ini" || low.startsWith("._")) {
            return true
        }
        val rel = runCatching { file.relativeTo(payloadRoot).path.replace('\\', '/') }.getOrDefault(file.name)
        return rel.split('/').any { it.equals("__macosx", ignoreCase = true) }
    }

    private fun isNativeDataExe(f: File, isAi5Game: Boolean): Boolean {
        if (!isAi5Game) return false
        val low = f.name.lowercase(Locale.ROOT)
        if (!low.endsWith(".exe")) return false
        if (low == "ai5win_chs.exe" || low == "ai5win_cn.exe" || low == "ai5eng.exe" || low == "ai5win.exe") {
            return true
        }
        // Check PE section headers for Refrain Blue `.chs` font/text section
        return runCatching {
            val buf = ByteArray(minOf(f.length(), 4096L).toInt())
            if (buf.size < 64 || buf[0] != 'M'.code.toByte() || buf[1] != 'Z'.code.toByte()) return@runCatching false
            f.inputStream().use { ins ->
                var off = 0
                while (off < buf.size) {
                    val n = ins.read(buf, off, buf.size - off)
                    if (n <= 0) break
                    off += n
                }
            }
            val marker = byteArrayOf('.'.code.toByte(), 'c'.code.toByte(), 'h'.code.toByte(), 's'.code.toByte(), 0)
            for (i in 0..(buf.size - marker.size)) {
                var ok = true
                for (j in marker.indices) {
                    if (buf[i + j] != marker[j]) { ok = false; break }
                }
                if (ok) return@runCatching true
            }
            false
        }.getOrDefault(false)
    }

    private fun applyStagedPatchDir(
        stage: File,
        root: File,
        noSpaceMsg: String = getString(R.string.import_no_space)
    ): ApplyResult {
        val isAi5Game = (::entry.isInitialized && entry.engine == ElfEngine.AI5WIN) ||
            GameCatalog.detectEngine(root) == ElfEngine.AI5WIN
        val payloadRoot = unwrapPatchDir(stage)
        val patchFiles = payloadRoot.walkTopDown()
            .filter { it.isFile && !isIgnoredPatchEntry(payloadRoot, it) }
            .toList()
        var hasUsableAsset = false
        var hasWinBin = false
        for (f in patchFiles) {
            val low = f.name.lowercase(Locale.ROOT)
            val ext = low.substringAfterLast('.', "")
            if (isNativeDataExe(f, isAi5Game)) {
                hasUsableAsset = true
            } else if (low.endsWith(".exe") || low.endsWith(".dll")) {
                hasWinBin = true
            } else if (!low.startsWith(".") && ext !in DOC_ONLY_EXTENSIONS) {
                hasUsableAsset = true
            }
        }
        if (hasWinBin && !hasUsableAsset) {
            return ApplyResult.WIN_ONLY
        }

        val bdir = File(root, BACKUP_DIR_NAME)
        val bdirExistedBefore = bdir.isDirectory
        if (!bdir.isDirectory && !bdir.mkdirs()) {
            throw IOException("Cannot create backup directory")
        }
        val canonRoot = root.canonicalFile
        val canonPrefix = canonRoot.path + File.separator
        val rootResolver = ArchiveExtractor.CaseInsensitivePathResolver(canonRoot)
        val backupResolver = ArchiveExtractor.CaseInsensitivePathResolver(bdir)
        val priorAddedExactSet = readAddedManifest(bdir).toSet()
        val priorAddedLowerSet = priorAddedExactSet.map { it.lowercase(Locale.ROOT) }.toSet()
        val newlyAddedRels = LinkedHashSet<String>()

        data class PlannedOp(
            val src: File,
            val dst: File,
            val variants: List<File>,
            val backupsToCreate: List<File>,
            val isNewlyAdded: Boolean
        )
        val ops = mutableListOf<PlannedOp>()
        var totalCopyBytes = 0L
        var backupBytes = 0L
        val countedBackupPaths = HashSet<String>()

        for (src in patchFiles) {
            val low = src.name.lowercase(Locale.ROOT)
            if ((low.endsWith(".exe") || low.endsWith(".dll")) && !isNativeDataExe(src, isAi5Game)) continue
            val rawRel = ArchiveExtractor.sanitizeRelPath(src.relativeTo(payloadRoot).path) ?: continue
            val variants = rootResolver.findCaseVariants(rawRel)
            val resolvedDst = rootResolver.resolveFile(rawRel, createParentDirs = false) ?: continue
            val dst = resolvedDst.canonicalFile
            if (!dst.path.startsWith(canonPrefix)) continue
            val actualRel = dst.relativeTo(canonRoot).path.replace('\\', '/')
            val actualRelLow = actualRel.lowercase(Locale.ROOT)
            val exactBak = File(bdir, actualRel)
            val isNew = !dst.exists() && !exactBak.exists() && actualRel !in priorAddedExactSet &&
                variants.isEmpty() && backupResolver.findExistingFile(actualRel) == null && actualRelLow !in priorAddedLowerSet
            // On case-sensitive ext4/F2FS, replacing e.g. `data/voice.arc` with `DATA/VOICE.ARC`
            // creates a new exact-case path that won't be overwritten when restoring `data/voice.arc`.
            // Track any newly created exact-case destination in `.added_files.txt` so restore deletes it.
            val isCreatedVariantDst = !isNew && !dst.exists() && !exactBak.exists() && actualRel !in priorAddedExactSet
            if (isNew || isCreatedVariantDst) {
                newlyAddedRels.add(actualRel)
            }
            val opBackups = ArrayList<File>()
            for (variant in variants) {
                if (!variant.isFile) continue
                val variantRel = variant.relativeTo(canonRoot).path.replace('\\', '/')
                val bak = File(bdir, variantRel)
                if (!bak.exists() &&
                    variantRel !in priorAddedExactSet &&
                    variantRel.lowercase(Locale.ROOT) !in priorAddedLowerSet &&
                    backupResolver.findExistingFile(variantRel) == null &&
                    countedBackupPaths.add(variant.canonicalPath)
                ) {
                    backupBytes = ArchiveExtractor.saturatingAddBytes(backupBytes, variant.length().coerceAtLeast(0L))
                    opBackups.add(variant)
                }
            }
            totalCopyBytes = ArchiveExtractor.saturatingAddBytes(totalCopyBytes, src.length().coerceAtLeast(0L))
            ops.add(PlannedOp(src, dst, variants, opBackups, isNew))
        }

        ensureSpaceAvailable(
            root,
            ArchiveExtractor.saturatingAddBytes(
                ArchiveExtractor.saturatingAddBytes(totalCopyBytes, backupBytes),
                APPLY_SPACE_MARGIN_BYTES
            ),
            noSpaceMsg
        )

        // Phase 1: Back up ALL overwritten originals atomically before touching any live file.
        val createdBackups = ArrayList<Pair<File, File>>()
        try {
            for (op in ops) {
                for (variant in op.backupsToCreate) {
                    if (!variant.isFile) continue
                    val variantRel = variant.relativeTo(canonRoot).path.replace('\\', '/')
                    val bak = File(bdir, variantRel)
                    if (!bak.exists()) {
                        val bakParent = bak.parentFile
                        bakParent?.mkdirs()
                        val bakTmp = File(bakParent, ".${bak.name}.bak.tmp")
                        try {
                            variant.copyTo(bakTmp, overwrite = true, bufferSize = 256 * 1024)
                            if (!bakTmp.renameTo(bak)) {
                                bakTmp.copyTo(bak, overwrite = true, bufferSize = 256 * 1024)
                                bakTmp.delete()
                            }
                            createdBackups.add(bak to variant)
                        } catch (t: Throwable) {
                            runCatching { bakTmp.delete() }
                            runCatching { if (bak.exists()) bak.delete() }
                            throw t
                        }
                    }
                }
            }
        } catch (t: Throwable) {
            for ((bak, _) in createdBackups) {
                runCatching { bak.delete() }
            }
            if (!bdirExistedBefore && listBackedUpFiles(bdir).isEmpty() && priorAddedExactSet.isEmpty()) {
                runCatching { bdir.deleteRecursively() }
            }
            throw t
        }

        // Phase 2: Write patched payloads and remove colliding case variants; write .added_files.txt
        // atomically ONLY after Phase 2 succeeds, rolling back cleanly on any failure.
        val writtenNewFiles = ArrayList<File>()
        val touchedOps = ArrayList<PlannedOp>()
        try {
            for (op in ops) {
                op.dst.parentFile?.mkdirs()
                val tmp = File(op.dst.parentFile, ".${op.dst.name}.patch.tmp")
                try {
                    op.src.copyTo(tmp, overwrite = true, bufferSize = 256 * 1024)
                    // Record BEFORE overwriting op.dst so a partial write/rename still rolls back this op.
                    touchedOps.add(op)
                    if (op.isNewlyAdded) {
                        writtenNewFiles.add(op.dst)
                    }
                    if (!tmp.renameTo(op.dst)) {
                        tmp.copyTo(op.dst, overwrite = true, bufferSize = 256 * 1024)
                        tmp.delete()
                    }
                } catch (t: Throwable) {
                    runCatching { tmp.delete() }
                    throw t
                }
                for (variant in op.variants) {
                    if (variant.isFile && variant.canonicalFile != op.dst.canonicalFile) {
                        runCatching { variant.delete() }
                    }
                }
            }

            val finalAddedSet = LinkedHashSet<String>().apply {
                addAll(priorAddedExactSet)
                addAll(newlyAddedRels)
            }
            if (finalAddedSet.isNotEmpty()) {
                writeFileAtomically(File(bdir, ADDED_MANIFEST), finalAddedSet.sorted().joinToString("\n") + "\n")
            }
        } catch (t: Throwable) {
            var rollbackComplete = true
            for (addedFile in writtenNewFiles) {
                val removed = runCatching { !addedFile.exists() || addedFile.delete() }.getOrDefault(false)
                if (!removed) rollbackComplete = false
            }
            val createdBakPaths = createdBackups.map { it.first.canonicalPath }.toSet()
            for (op in touchedOps) {
                val variantCanonPaths = HashSet<String>()
                var opVariantsRestored = true
                for (variant in op.variants) {
                    runCatching { variant.canonicalPath }.getOrNull()?.let { variantCanonPaths.add(it) }
                    val variantRel = runCatching { variant.relativeTo(canonRoot).path.replace('\\', '/') }.getOrNull()
                    if (variantRel == null) {
                        opVariantsRestored = false
                        rollbackComplete = false
                        continue
                    }
                    val bak = File(bdir, variantRel)
                    if (bak.isFile) {
                        val restored = runCatching {
                            variant.parentFile?.mkdirs()
                            val rtmp = File(variant.parentFile, ".${variant.name}.rollback.tmp")
                            try {
                                bak.copyTo(rtmp, overwrite = true, bufferSize = 256 * 1024)
                                if (!rtmp.renameTo(variant)) {
                                    rtmp.copyTo(variant, overwrite = true, bufferSize = 256 * 1024)
                                    rtmp.delete()
                                }
                                true
                            } catch (rt: Throwable) {
                                runCatching { rtmp.delete() }
                                throw rt
                            }
                        }.getOrDefault(false)
                        if (!restored) {
                            opVariantsRestored = false
                            rollbackComplete = false
                        }
                    }
                }
                if (opVariantsRestored && !op.isNewlyAdded) {
                    val dstCanon = runCatching { op.dst.canonicalPath }.getOrNull()
                    if (dstCanon != null && dstCanon !in variantCanonPaths && op.dst.isFile) {
                        val removed = runCatching { op.dst.delete() }.getOrDefault(false)
                        if (!removed) rollbackComplete = false
                    }
                }
            }
            if (rollbackComplete) {
                for ((bak, _) in createdBackups) {
                    if (bak.canonicalPath in createdBakPaths) {
                        runCatching { bak.delete() }
                    }
                }
                if (!bdirExistedBefore && listBackedUpFiles(bdir).isEmpty() && priorAddedExactSet.isEmpty()) {
                    runCatching { bdir.deleteRecursively() }
                }
            }
            throw t
        }
        return ApplyResult.APPLIED
    }

    private fun unwrapPatchDir(dir: File): File {
        var cur = dir
        for (depth in 0 until 4) {
            val entries = cur.listFiles()?.filterNot { f ->
                val low = f.name.lowercase(Locale.ROOT)
                low.startsWith(".") || low == "__macosx" || low == "thumbs.db" || low == "desktop.ini"
            } ?: break
            val dirs = entries.filter { it.isDirectory }
            val nonDocFiles = entries.filter { f ->
                f.isFile && f.name.lowercase(Locale.ROOT).substringAfterLast('.', "") !in DOC_ONLY_EXTENSIONS
            }
            if (dirs.size == 1 && nonDocFiles.isEmpty() &&
                dirs[0].name.lowercase(Locale.ROOT) !in PAYLOAD_DIR_NAMES
            ) {
                cur = dirs[0]
            } else {
                break
            }
        }
        return cur
    }

    private fun confirmRestore() {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        if (AppStorage.isClearingCache()) {
            AppStorage.notifyCacheClearInProgress(this)
            return
        }
        val root = requireGameRootOrToast() ?: return
        if (globalModTxInProgress.get() || blockIfGameRunning()) return
        val snap = latestSnapshot
        val hasManaged = (snap?.backedUpFiles?.isNotEmpty() == true) || ((snap?.addedCount ?: 0) > 0)
        if (!hasManaged) {
            Toast.makeText(this, R.string.mod_mgr_no_backup_toast, Toast.LENGTH_SHORT).show()
            return
        }
        AlertDialog.Builder(this)
            .setTitle(R.string.action_uninstall_mod)
            .setMessage(R.string.mod_mgr_restore_confirm)
            .setPositiveButton(R.string.confirm) { _, _ -> performRestore(root) }
            .setNegativeButton(R.string.cancel, null)
            .show()
            .also { UiKit.tintAlertDialog(it, entry.accentColor) }
    }

    private fun pruneEmptyParentDirs(startParent: File?, canonRoot: File, canonPrefix: String) {
        var parent = startParent
        while (parent != null && parent != canonRoot && parent.path.startsWith(canonPrefix)) {
            val remaining = parent.listFiles()
            if (remaining != null && remaining.isEmpty()) {
                if (!parent.delete()) break
                parent = parent.parentFile?.canonicalFile
            } else {
                break
            }
        }
    }

    private fun performRestore(root: File) {
        if (!tryAcquireModTxLock()) return
        val noSpaceMsg = getString(R.string.import_no_space)
        val readOnlyMsg = getString(R.string.linked_path_read_only_error)
        val appCtx = applicationContext
        val dlg = InstallManager.showIndefiniteDialog(
            this,
            getString(R.string.action_uninstall_mod),
            GamepadBridge.tr(this, "正在还原原版文件…", "元のファイルを復元中…", "Restoring original files..."),
            entry.accentColor
        )
        activeProgressDialog = dlg
        try {
            ioExecutor.execute {
            try {
                if (LinkedGameStorage.isLinkedPath(appCtx, root) && !LinkedGameStorage.isDirectoryWritable(root)) {
                    throw IOException(readOnlyMsg)
                }
                val bdir = File(root, BACKUP_DIR_NAME)
                val canonRoot = root.canonicalFile
                val canonPrefix = canonRoot.path + File.separator

                // 1. Restore all backed-up originals first (keeping backup dir intact until all restores succeed).
                val restoredPaths = HashSet<String>()
                val backups = listBackedUpFiles(bdir)
                val maxBackupBytes = backups.maxOfOrNull { it.length().coerceAtLeast(0L) } ?: 0L
                ensureSpaceAvailable(
                    root,
                    ArchiveExtractor.saturatingAddBytes(maxBackupBytes, APPLY_SPACE_MARGIN_BYTES),
                    noSpaceMsg
                )
                val allBackupTargetPaths = HashSet<String>(backups.size)
                for (bak in backups) {
                    val rel = bak.relativeTo(bdir).path
                    val dst = File(canonRoot, rel).canonicalFile
                    if (dst.path.startsWith(canonPrefix)) {
                        allBackupTargetPaths.add(dst.path)
                    }
                }
                for (bak in backups) {
                    val rel = bak.relativeTo(bdir).path
                    val dst = File(canonRoot, rel).canonicalFile
                    if (!dst.path.startsWith(canonPrefix)) continue
                    dst.parentFile?.mkdirs()
                    val tmp = File(dst.parentFile, ".${dst.name}.restore.tmp")
                    try {
                        bak.copyTo(tmp, overwrite = true, bufferSize = 256 * 1024)
                        if (!tmp.renameTo(dst)) {
                            tmp.copyTo(dst, overwrite = true, bufferSize = 256 * 1024)
                            tmp.delete()
                        }
                    } catch (t: Throwable) {
                        runCatching { tmp.delete() }
                        throw t
                    }
                    restoredPaths.add(dst.path)
                }
                // 2. Remove any stray case-variant files shadowing restored originals (including mods
                // installed under older ElfHub versions before case-variant destinations were logged).
                val restoreResolver = ArchiveExtractor.CaseInsensitivePathResolver(canonRoot)
                for (bak in backups) {
                    val rel = bak.relativeTo(bdir).path.replace('\\', '/')
                    for (variant in restoreResolver.findCaseVariants(rel)) {
                        if (variant.path.startsWith(canonPrefix) &&
                            variant.path !in restoredPaths &&
                            variant.path !in allBackupTargetPaths &&
                            variant.isFile
                        ) {
                            if (variant.delete()) {
                                pruneEmptyParentDirs(variant.parentFile?.canonicalFile, canonRoot, canonPrefix)
                            }
                        }
                    }
                }
                // 3. Delete files added by patch (never deleting freshly restored originals) and prune empty dirs.
                val added = readAddedManifest(bdir)
                for (rel in added) {
                    val f = File(canonRoot, rel).canonicalFile
                    if (f.path.startsWith(canonPrefix) && f.path !in restoredPaths && f.isFile) {
                        if (f.delete()) {
                            pruneEmptyParentDirs(f.parentFile?.canonicalFile, canonRoot, canonPrefix)
                        }
                    }
                }
                // 4. Remove backup directory only after all restores and added-file cleanups succeed.
                bdir.deleteRecursively()

                runOnUiThread {
                    safeDismissActiveProgress(dlg)
                    if (!isFinishing && !isDestroyed) {
                        refresh()
                        Toast.makeText(this, R.string.mod_mgr_restored_toast, Toast.LENGTH_SHORT).show()
                    }
                }
            } catch (e: Exception) {
                runOnUiThread {
                    safeDismissActiveProgress(dlg)
                    if (!isFinishing && !isDestroyed) {
                        refresh()
                        Toast.makeText(this, getString(R.string.import_failed, e.message ?: "unknown"), Toast.LENGTH_LONG).show()
                    }
                }
            } finally {
                globalModTxInProgress.set(false)
            }
            }
        } catch (_: RejectedExecutionException) {
            globalModTxInProgress.set(false)
            safeDismissActiveProgress(dlg)
        }
    }

    private fun readAddedManifest(bdir: File?): List<String> {
        if (bdir == null) return emptyList()
        val f = File(bdir, ADDED_MANIFEST)
        if (!f.isFile) return emptyList()
        return runCatching {
            f.readLines(Charsets.UTF_8).map { it.trim() }.filter { it.isNotEmpty() }
        }.getOrDefault(emptyList())
    }

    private fun writeFileAtomically(target: File, content: String) {
        target.parentFile?.mkdirs()
        val tmp = File(target.parentFile, "${target.name}.tmp")
        tmp.writeText(content, Charsets.UTF_8)
        if (!tmp.renameTo(target)) {
            target.writeText(content, Charsets.UTF_8)
            tmp.delete()
        }
    }

    private class BackupViewHolder(
        val title: TextView,
        val meta: TextView
    )

    private inner class BackupAdapter : BaseAdapter() {
        override fun getCount(): Int = backedUpFiles.size
        override fun getItem(position: Int): BackupFileItem = backedUpFiles[position]
        override fun getItemId(position: Int): Long = position.toLong()

        override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
            val view: View
            val holder: BackupViewHolder
            if (convertView != null && convertView.tag is BackupViewHolder) {
                view = convertView
                holder = view.tag as BackupViewHolder
            } else {
                view = LayoutInflater.from(this@ModManagerActivity)
                    .inflate(R.layout.list_item_entry, parent, false)
                holder = BackupViewHolder(
                    title = view.findViewById(R.id.title),
                    meta = view.findViewById(R.id.meta)
                )
                view.findViewById<TextView>(R.id.chip1)?.let { chip1 ->
                    chip1.visibility = View.VISIBLE
                    chip1.text = getString(R.string.mod_mgr_tag_backup)
                    UiKit.styleChip(chip1, UiKit.Tone.NEUTRAL)
                }
                view.findViewById<TextView>(R.id.chip2)?.visibility = View.GONE
                view.findViewById<TextView>(R.id.chip3)?.visibility = View.GONE
                view.tag = holder
            }
            val item = getItem(position)
            holder.title.text = item.relativePath
            holder.meta.text = ElfRuntimeUtils.formatSize(item.sizeBytes)
            return view
        }
    }
}
