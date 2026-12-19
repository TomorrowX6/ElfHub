package io.github.elfhub

import android.app.AlertDialog
import android.app.Dialog
import android.content.BroadcastReceiver
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Menu
import android.view.MenuItem
import android.view.View
import android.widget.Button
import android.widget.TextView
import android.widget.Toast
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicInteger

class GameHubActivity : ThemedActivity(), GameAccentHost {
    companion object {
        const val EXTRA_GAME_ID = "GAME_ID"
        private const val STATE_HUB_GAME_ID = "STATE_HUB_GAME_ID"
        private const val STATE_PENDING_LINK_PERMISSION = "STATE_PENDING_LINK_PERMISSION"
        private const val REQ_IMPORT_ARCHIVE = 2001
        private const val REQ_IMPORT_FOLDER = 2002
        private const val REQ_LINK_FOLDER = 2003
    }

    private var gameId: String = ""
    private lateinit var entry: ElfCatalogEntry
    private var currentGame: InstalledGame? = null
    private var progressDialog: Dialog? = null
    private var migrationDialog: Dialog? = null
    private val trackedDialogs = mutableListOf<Dialog>()
    private val ioExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "GameHubScan").apply { isDaemon = true }
    }
    private val refreshGeneration = AtomicInteger(0)
    private val mainHandler = Handler(Looper.getMainLooper())
    private var pendingLaunchRunnable: Runnable? = null
    private var pendingPostResumeAction: (() -> Unit)? = null
    private var pendingLinkAfterStoragePermission = false
    private var skipNextResumeRefresh = false
    private var lastInstallingHere = false
    private var lastStyledChromeKey: String? = null
    private var gameProcessExitReceiverRegistered = false

    private val gameProcessExitReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            if (intent?.action == ElfRuntimeUtils.ACTION_GAME_PROCESS_EXITED &&
                !isFinishing && !isDestroyed
            ) {
                refreshState()
            }
        }
    }

    private fun registerGameProcessExitReceiver() {
        if (gameProcessExitReceiverRegistered) return
        try {
            val filter = IntentFilter(ElfRuntimeUtils.ACTION_GAME_PROCESS_EXITED)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                registerReceiver(gameProcessExitReceiver, filter, Context.RECEIVER_NOT_EXPORTED)
            } else {
                registerReceiver(gameProcessExitReceiver, filter)
            }
            gameProcessExitReceiverRegistered = true
        } catch (_: Throwable) {
        }
    }

    private fun unregisterGameProcessExitReceiver() {
        if (!gameProcessExitReceiverRegistered) return
        gameProcessExitReceiverRegistered = false
        try {
            unregisterReceiver(gameProcessExitReceiver)
        } catch (_: Throwable) {
        }
    }

    private val installListener: (InstallState) -> Unit = { st ->
        renderInstallState(st)
    }

    private val migrationListener: (StorageMigrationState) -> Unit = { st ->
        renderMigrationState(st)
    }

    override fun activeGameAccentColor(): Int? =
        if (::entry.isInitialized) entry.accentColor else null

    private fun <T : Dialog> trackDialog(dlg: T): T {
        if (dlg is AlertDialog && ::entry.isInitialized) {
            UiKit.tintAlertDialog(dlg, entry.accentColor)
        }
        trackedDialogs.removeAll { !it.isShowing }
        trackedDialogs.add(dlg)
        return dlg
    }

    private fun dismissTrackedDialogs() {
        for (dlg in trackedDialogs.toList()) {
            if (dlg.isShowing) {
                try { dlg.dismiss() } catch (_: Throwable) {}
            }
        }
        trackedDialogs.clear()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_game_hub)
        actionBar?.setDisplayHomeAsUpEnabled(true)

        findViewById<View>(R.id.hub_install_card).clipToOutline = true
        findViewById<View>(R.id.hub_tools_card).clipToOutline = true

        gameId = savedInstanceState?.getString(STATE_HUB_GAME_ID)?.takeIf { it.isNotBlank() }
            ?: intent.getStringExtra(EXTRA_GAME_ID)?.takeIf { it.isNotBlank() }
            ?: GameCatalog.entries.firstOrNull()?.id.orEmpty()
        pendingLinkAfterStoragePermission = savedInstanceState?.getBoolean(STATE_PENDING_LINK_PERMISSION) == true

        findViewById<View>(R.id.hub_linked_path_row).setOnClickListener {
            val g = currentGame?.takeIf { it.isInstalled && it.isLinked } ?: return@setOnClickListener
            val displayPath = g.linkedEntryPath ?: g.gameRoot?.absolutePath ?: return@setOnClickListener
            LinkedPathUi.showLinkedPathDetailDialog(this, displayPath, entry.accentColor) { trackDialog(it) }
        }
        findViewById<View>(R.id.btn_hub_switch_encoding).setOnClickListener { showEncodingPicker() }
        findViewById<View>(R.id.btn_hub_switch_engine).setOnClickListener { showEnginePicker() }
        findViewById<View>(R.id.btn_hub_play).setOnClickListener { onPrimaryPlayClicked() }
        findViewById<View>(R.id.btn_hub_online_install).setOnClickListener { onOnlineInstallClicked() }
        findViewById<View>(R.id.btn_hub_local_install).setOnClickListener { launchLocalImportPicker() }
        findViewById<View>(R.id.btn_hub_mod_manager).setOnClickListener { openModManager() }
        findViewById<View>(R.id.btn_hub_folder_info).setOnClickListener { showFolderInfoDialog() }
        findViewById<View>(R.id.btn_hub_save_manager).setOnClickListener { openSaveManager() }
        findViewById<View>(R.id.btn_hub_font_settings).setOnClickListener { openFontSettings() }
        findViewById<View>(R.id.btn_hub_ai_translate).setOnClickListener { openAiTranslateSettings() }
        findViewById<View>(R.id.btn_hub_gamepad_settings).setOnClickListener { openGamepadSettings() }
        findViewById<View>(R.id.btn_hub_touch_guide).setOnClickListener { openTouchGuide() }

        handleRestoreDialogIntent(intent)
        refreshState()
        skipNextResumeRefresh = true
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putString(STATE_HUB_GAME_ID, gameId)
        outState.putBoolean(STATE_PENDING_LINK_PERMISSION, pendingLinkAfterStoragePermission)
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        val incomingId = intent?.getStringExtra(EXTRA_GAME_ID)?.takeIf { it.isNotBlank() }
        if (incomingId != null && incomingId != gameId) {
            gameId = incomingId
            currentGame = null
            lastStyledChromeKey = null
        }
        handleRestoreDialogIntent(intent)
        refreshState()
        skipNextResumeRefresh = true
        renderInstallState(InstallManager.state)
    }

    private fun handleRestoreDialogIntent(srcIntent: Intent?) {
        if (srcIntent?.getBooleanExtra(InstallForegroundService.EXTRA_RESTORE_INSTALL_DIALOG, false) == true) {
            srcIntent.removeExtra(InstallForegroundService.EXTRA_RESTORE_INSTALL_DIALOG)
            if (InstallManager.isInstallingForGame(gameId)) {
                InstallManager.restoreDialog()
            }
        }
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode == InstallForegroundService.REQ_POST_NOTIFICATIONS) {
            InstallForegroundService.flushLatestNotification(this)
        } else if (requestCode == STORAGE_PERMISSION_REQUEST && pendingLinkAfterStoragePermission) {
            pendingLinkAfterStoragePermission = false
            if (AppStorage.hasPermission(this)) {
                pendingPostResumeAction = { startDirectPathLinkFlow() }
            }
        }
    }

    override fun onResume() {
        super.onResume()
        if (recreatingForTheme) return
        registerGameProcessExitReceiver()
        InstallManager.addListener(installListener)
        AppStorage.addMigrationListener(migrationListener)
        renderMigrationState(AppStorage.migrationState)
        OnlineInstaller.refreshCatalogAsync(this) {
            mainHandler.post {
                if (!isFinishing && !isDestroyed) {
                    refreshState()
                }
            }
        }
        if (skipNextResumeRefresh) {
            skipNextResumeRefresh = false
        } else {
            refreshState()
        }
        renderInstallState(InstallManager.state)
        ErrorReportKit.checkAndShowPendingCrash(this)
        WebDavSaveSync.flushPendingExitUploadAsync(this)
        pendingPostResumeAction?.let { action ->
            pendingPostResumeAction = null
            action()
        }
    }

    override fun onPause() {
        InstallManager.removeListener(installListener)
        AppStorage.removeMigrationListener(migrationListener)
        dismissProgressDialog()
        dismissMigrationDialog()
        unregisterGameProcessExitReceiver()
        super.onPause()
    }

    override fun onDestroy() {
        refreshGeneration.incrementAndGet()
        pendingLaunchRunnable?.let { mainHandler.removeCallbacks(it) }
        pendingLaunchRunnable = null
        AppStorage.removeMigrationListener(migrationListener)
        dismissProgressDialog()
        dismissMigrationDialog()
        dismissTrackedDialogs()
        unregisterGameProcessExitReceiver()
        ioExecutor.shutdownNow()
        super.onDestroy()
    }

    private fun dismissMigrationDialog() {
        migrationDialog?.let { if (it.isShowing) try { it.dismiss() } catch (_: Throwable) {} }
        migrationDialog = null
    }

    private fun renderMigrationState(st: StorageMigrationState) {
        if (isFinishing || isDestroyed) return
        when (st) {
            is StorageMigrationState.Idle -> dismissMigrationDialog()
            is StorageMigrationState.Migrating -> {
                migrationDialog = AppStorage.bindMigrationDialog(this, migrationDialog, st)
            }
            is StorageMigrationState.Completed -> {
                dismissMigrationDialog()
                AppStorage.consumeCompletedMigrationState()
                refreshState()
                if (st.movedCount > 0) {
                    Toast.makeText(
                        this,
                        GamepadBridge.tr(
                            this,
                            "已迁移至公共目录：${st.targetPath}",
                            "共有フォルダへ移行しました：${st.targetPath}",
                            "Migrated to shared folder: ${st.targetPath}"
                        ),
                        Toast.LENGTH_LONG
                    ).show()
                }
            }
        }
    }

    override fun onCreateOptionsMenu(menu: Menu): Boolean {
        menuInflater.inflate(R.menu.game_hub_menu, menu)
        return true
    }

    override fun onPrepareOptionsMenu(menu: Menu): Boolean {
        val favItem = menu.findItem(R.id.menu_favorite)
        if (favItem != null && ::entry.isInitialized) {
            favItem.isVisible = true
            val isFavorite = AppSettings.isGameFavorite(this, entry.id)
            favItem.setIcon(if (isFavorite) R.drawable.ic_star_filled else R.drawable.ic_star_outline)
            val label = getString(if (isFavorite) R.string.action_unfavorite else R.string.action_favorite)
            favItem.title = label
            if (Build.VERSION.SDK_INT >= 26) {
                favItem.contentDescription = label
            }
        }
        val installed = currentGame?.isInstalled == true
        val isLinked = currentGame?.isLinked == true
        val deleteMenu = menu.findItem(R.id.menu_delete)
        deleteMenu?.isVisible = installed
        deleteMenu?.subMenu?.clearHeader()
        menu.findItem(R.id.uninstall_game)?.apply {
            isVisible = installed
            setTitle(if (isLinked) R.string.action_unlink_game else R.string.action_delete_base_game)
        }
        menu.findItem(R.id.uninstall_mod)?.isVisible = installed
        return super.onPrepareOptionsMenu(menu)
    }

    override fun onOptionsItemSelected(item: MenuItem): Boolean {
        return when (item.itemId) {
            android.R.id.home -> {
                if (isTaskRoot) startActivity(Intent(this, LauncherActivity::class.java))
                finish()
                true
            }
            R.id.menu_favorite -> {
                if (::entry.isInitialized) {
                    val nowFavorite = AppSettings.toggleFavoriteGame(this, entry.id)
                    invalidateOptionsMenu()
                    Toast.makeText(
                        this,
                        if (nowFavorite) R.string.favorite_added_toast else R.string.favorite_removed_toast,
                        Toast.LENGTH_SHORT
                    ).show()
                }
                true
            }
            R.id.uninstall_game -> {
                confirmDeleteGame()
                true
            }
            R.id.uninstall_mod -> {
                openModManager()
                true
            }
            else -> super.onOptionsItemSelected(item)
        }
    }

    private fun refreshState() {
        val targetId = gameId
        val cached = currentGame?.takeIf { it.entry.id == targetId }
        val knownEntry = ElfRuntimeUtils.entryFor(this, targetId)
        entry = cached?.entry ?: knownEntry

        if (cached != null) {
            bindGameState(cached)
        } else {
            bindPreviewState(knownEntry)
        }

        val gen = refreshGeneration.incrementAndGet()
        val appCtx = applicationContext
        try {
            ioExecutor.execute {
                val resolved = runCatching {
                    val lctx = AppSettings.wrapThemeContext(appCtx)
                    GameList.findInstalledById(lctx, targetId)
                        ?: InstalledGame(ElfRuntimeUtils.entryFor(lctx, targetId), null, null, false)
                }.getOrNull() ?: return@execute
                mainHandler.post {
                    if (isFinishing || isDestroyed || refreshGeneration.get() != gen || gameId != targetId) {
                        return@post
                    }
                    currentGame = resolved
                    entry = resolved.entry
                    bindGameState(resolved)
                }
            }
        } catch (_: RejectedExecutionException) {
        }
    }

    private fun bindStaticChrome(item: ElfCatalogEntry, gameRoot: File?, installed: Boolean) {
        val localized = item.localizedTitle(this)
        title = localized
        findViewById<TextView>(R.id.hub_title).text = localized

        val subParts = mutableListOf<String>()
        if (item.titleJa.isNotBlank() && item.titleJa != localized) subParts.add(item.titleJa)
        if (item.year > 0) subParts.add(item.year.toString())
        val subTv = findViewById<TextView>(R.id.hub_subtitle)
        if (subParts.isNotEmpty()) {
            subTv.text = subParts.joinToString(" · ")
            subTv.visibility = View.VISIBLE
        } else {
            subTv.visibility = View.GONE
        }

        UiKit.bindGameIcon(
            frame = findViewById(R.id.hub_icon_frame),
            iconView = findViewById(R.id.hub_icon),
            entry = item,
            gameRoot = gameRoot,
            installed = installed,
            radiusDp = 20f
        )

        val onlineBtn = findViewById<Button>(R.id.btn_hub_online_install)
        val showOnlineRow = OnlineInstaller.hasOnlineBase(this, item.id)
        onlineBtn.visibility = if (showOnlineRow) View.VISIBLE else View.GONE
        onlineBtn.text = onlineInstallLabel(item.id)

        val folderBtn = findViewById<Button>(R.id.btn_hub_folder_info)
        folderBtn.visibility = if (installed) View.VISIBLE else View.GONE

        val chromeKey = "${item.id}:${UiKit.isNight(this)}:$installed:$showOnlineRow"
        if (lastStyledChromeKey != chromeKey) {
            lastStyledChromeKey = chromeKey
            findViewById<View>(R.id.hub_hero_card).background = UiKit.accentCard(
                this, item.accentColor, R.dimen.ui_radius_card, clickable = false
            )
            val rowAccent = UiKit.accentOnSurface(this, item.accentColor)
            UiKit.styleActionRow(onlineBtn, R.drawable.ic_cloud_download, rowAccent)
            UiKit.styleActionRow(findViewById(R.id.btn_hub_local_install), R.drawable.ic_folder_open, rowAccent)
            UiKit.styleActionRow(findViewById(R.id.btn_hub_mod_manager), R.drawable.ic_extension, rowAccent)
            UiKit.styleActionRow(folderBtn, R.drawable.ic_folder_open, rowAccent)
            UiKit.styleActionRow(findViewById(R.id.btn_hub_save_manager), R.drawable.ic_save, rowAccent)
            UiKit.styleActionRow(findViewById(R.id.btn_hub_font_settings), R.drawable.ic_font, rowAccent)
            UiKit.styleActionRow(findViewById(R.id.btn_hub_ai_translate), R.drawable.ic_language, rowAccent)
            UiKit.styleActionRow(findViewById(R.id.btn_hub_gamepad_settings), R.drawable.ic_gamepad, rowAccent)
            UiKit.styleActionRow(findViewById(R.id.btn_hub_touch_guide), R.drawable.ic_touch_guide, rowAccent)
            if (installed) {
                UiKit.styleTonalAccentButton(findViewById(R.id.btn_hub_switch_encoding), item.accentColor)
                UiKit.styleTonalAccentButton(findViewById(R.id.btn_hub_switch_engine), item.accentColor)
            }
        }
    }

    private fun bindPreviewState(item: ElfCatalogEntry) {
        bindStaticChrome(item, gameRoot = null, installed = false)
        val statusView = findViewById<TextView>(R.id.hub_status)
        if (InstallManager.isInstallingForGame(item.id)) {
            statusView.text = getString(R.string.game_status_installing)
            UiKit.styleChip(statusView, UiKit.Tone.INFO, dot = true)
            statusView.visibility = View.VISIBLE
        } else {
            statusView.visibility = View.INVISIBLE
        }
        val engineView = findViewById<TextView>(R.id.hub_engine_badge)
        engineView.text = item.engine.displayName
        UiKit.styleChip(engineView, if (item.engine == ElfEngine.AI6WIN) UiKit.Tone.PRIMARY else UiKit.Tone.INFO)

        findViewById<View>(R.id.hub_translation_badge).visibility = View.GONE
        findViewById<View>(R.id.hub_linked_path_row).visibility = View.GONE
        findViewById<View>(R.id.hub_encoding_row).visibility = View.GONE
        findViewById<View>(R.id.hub_engine_row).visibility = View.GONE

        val playBtn = findViewById<Button>(R.id.btn_hub_play)
        playBtn.setTextColor(Color.WHITE)
        playBtn.text = ""
        playBtn.background = UiKit.accentButtonBackground(this, item.accentColor, 18f)
    }

    private fun bindGameState(g: InstalledGame) {
        val item = g.entry
        invalidateOptionsMenu()
        bindStaticChrome(item, g.gameRoot, g.isInstalled)

        val isInstallingHere = InstallManager.isInstallingForGame(item.id)
        lastInstallingHere = isInstallingHere
        val isRunning = g.isInstalled && AppSettings.getRunningGameId(this) == item.id

        val statusView = findViewById<TextView>(R.id.hub_status)
        val (statusText, statusTone) = when {
            isInstallingHere -> getString(R.string.game_status_installing) to UiKit.Tone.INFO
            isRunning -> getString(R.string.game_status_running) to UiKit.Tone.SUCCESS
            g.isInstalled -> getString(R.string.game_status_installed) to UiKit.Tone.SUCCESS
            else -> getString(R.string.game_status_not_installed) to UiKit.Tone.NEUTRAL
        }
        statusView.text = statusText
        UiKit.styleChip(statusView, statusTone, dot = true)
        statusView.visibility = View.VISIBLE

        val effEngine = g.effectiveEngine(this)
        val engineView = findViewById<TextView>(R.id.hub_engine_badge)
        engineView.text = effEngine.displayName
        UiKit.styleChip(engineView, if (effEngine == ElfEngine.AI6WIN) UiKit.Tone.PRIMARY else UiKit.Tone.INFO)

        val transView = findViewById<TextView>(R.id.hub_translation_badge)
        if (g.hasChinesePatch) {
            transView.text = getString(R.string.game_translation_cn)
            UiKit.styleChip(transView, UiKit.Tone.WARNING, dot = false)
            transView.visibility = View.VISIBLE
        } else {
            transView.visibility = View.GONE
        }

        val linkedPathRow = findViewById<View>(R.id.hub_linked_path_row)
        val linkedPathValue = findViewById<TextView>(R.id.hub_linked_path_value)
        val linkedPathChip = findViewById<TextView>(R.id.hub_linked_path_chip)
        if (g.isInstalled && g.isLinked) {
            linkedPathRow.visibility = View.VISIBLE
            linkedPathValue.text = g.linkedEntryPath ?: g.gameRoot?.absolutePath.orEmpty()
            UiKit.styleChip(linkedPathChip, UiKit.Tone.INFO, dot = false)
        } else {
            linkedPathRow.visibility = View.GONE
            linkedPathValue.text = ""
        }

        val encodingRow = findViewById<View>(R.id.hub_encoding_row)
        val encodingValue = findViewById<TextView>(R.id.hub_encoding_value)
        val engineRow = findViewById<View>(R.id.hub_engine_row)
        val engineValue = findViewById<TextView>(R.id.hub_engine_value)

        if (g.isInstalled) {
            encodingRow.visibility = View.VISIBLE
            val prefEnc = AppSettings.getGameEncodingOverride(this, item.id)
            encodingValue.text = when {
                prefEnc == AppSettings.ENCODING_CP936 -> getString(R.string.encoding_gbk)
                prefEnc == AppSettings.ENCODING_CP932 -> getString(R.string.encoding_sjis)
                prefEnc == AppSettings.ENCODING_UTF8 -> getString(R.string.encoding_utf8)
                g.hasChinesePatch -> getString(R.string.encoding_cn_patch)
                else -> getString(R.string.encoding_auto)
            }

            engineRow.visibility = View.VISIBLE
            val engOverride = AppSettings.getGameEngineOverride(this, item.id)
            engineValue.text = when (engOverride) {
                AppSettings.ENGINE_AI6WIN -> getString(R.string.engine_ai6win)
                AppSettings.ENGINE_AI5WIN -> getString(R.string.engine_ai5win)
                else -> getString(R.string.engine_auto, (g.detectedEngine ?: item.engine).displayName)
            }
        } else {
            encodingRow.visibility = View.GONE
            engineRow.visibility = View.GONE
        }

        val playBtn = findViewById<Button>(R.id.btn_hub_play)
        playBtn.setTextColor(Color.WHITE)
        if (g.isInstalled) {
            playBtn.text = UiKit.iconLabel(
                this, R.drawable.ic_play_arrow, Color.WHITE,
                getString(if (isRunning) R.string.hub_btn_resume_game else R.string.hub_btn_start_game)
            )
            playBtn.background = UiKit.accentButtonBackground(this, item.accentColor, 18f)
        } else {
            val hasOnline = OnlineInstaller.hasOnlineBase(this, item.id)
            playBtn.text = UiKit.iconLabel(
                this,
                if (hasOnline) R.drawable.ic_download else R.drawable.ic_folder_open,
                Color.WHITE,
                getString(if (hasOnline) R.string.hub_btn_install_game else R.string.hub_btn_install_first)
            )
            playBtn.background = UiKit.accentButtonBackground(this, UiKit.withAlpha(item.accentColor, 220), 18f)
        }
    }

    private fun onlineInstallLabel(targetId: String = gameId): String {
        val bytes = OnlineInstaller.onlineBaseSizeBytes(this, targetId)
        return if (bytes > 0L) {
            getString(R.string.action_online_install_with_size, OnlineInstaller.formatSize(bytes))
        } else {
            getString(R.string.action_online_install)
        }
    }

    private fun onPrimaryPlayClicked() {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        if (GameList.isDeletingGame(gameId)) return
        val g = currentGame ?: return
        if (g.isInstalled) {
            launchGame(g)
            return
        }
        if (InstallManager.isInstallingForGame(gameId)) {
            InstallManager.restoreDialog()
            return
        }
        if (OnlineInstaller.hasOnlineBase(this, gameId)) {
            val options = listOf(
                onlineInstallLabel(gameId) to { onOnlineInstallClicked() },
                getString(R.string.action_local_install) to { launchLocalImportPicker() }
            )
            trackDialog(
                AlertDialog.Builder(this)
                    .setTitle(R.string.hub_btn_install_game)
                    .setItems(options.map { it.first }.toTypedArray()) { _, which ->
                        options[which].second.invoke()
                    }
                    .setNegativeButton(R.string.cancel, null)
                    .show()
            )
        } else {
            launchLocalImportPicker()
        }
    }

    private fun onOnlineInstallClicked() {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        if (GameList.isDeletingGame(gameId)) return
        if (currentGame?.isInstalled == true &&
            blockIfThisGameRunning("重新安装游戏", "ゲームを再インストールする", "reinstalling this game")
        ) {
            return
        }
        if (InstallManager.isInstalling()) {
            if (InstallManager.isInstallingForGame(gameId)) {
                InstallManager.restoreDialog()
            } else {
                Toast.makeText(this, R.string.settings_clear_cache_busy_toast, Toast.LENGTH_SHORT).show()
            }
            return
        }
        if (!AppSettings.isOnlineInstallEnabled(this)) {
            trackDialog(
                AlertDialog.Builder(this)
                    .setTitle(R.string.online_disclaimer_title)
                    .setMessage(buildOnlineDisclaimerText())
                    .setPositiveButton(R.string.online_disclaimer_agree) { _, _ ->
                        AppSettings.setOnlineInstallEnabled(this, true)
                        OnlineInstaller.refreshCatalogAsync(this, force = true) {
                            mainHandler.post {
                                if (!isFinishing && !isDestroyed) refreshState()
                            }
                        }
                        refreshState()
                        confirmAndStartOnlineInstall()
                    }
                    .setNegativeButton(R.string.cancel, null)
                    .show()
                    .applyOnlineDisclaimerTypography()
            )
            return
        }
        confirmAndStartOnlineInstall()
    }

    private fun confirmAndStartOnlineInstall() {
        val bytes = OnlineInstaller.onlineBaseSizeBytes(this, gameId)
        val msg = if (bytes > 0L) {
            getString(R.string.online_base_confirm_msg_size, entry.localizedTitle(this), OnlineInstaller.formatSize(bytes))
        } else {
            getString(R.string.online_base_confirm_msg, entry.localizedTitle(this))
        }
        trackDialog(
            AlertDialog.Builder(this)
                .setTitle(R.string.online_base_confirm_title)
                .setMessage(msg)
                .setPositiveButton(R.string.ok) { _, _ ->
                    InstallForegroundService.requestNotificationPermissionIfNeeded(this)
                    InstallManager.startOnlineInstall(this, gameId)
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
        )
    }

    private fun isThisGameRunning(): Boolean =
        ElfRuntimeUtils.isGameProcessRunning(this) && AppSettings.getRunningGameId(this) == gameId

    private fun blockIfThisGameRunning(actionZh: String, actionJa: String, actionEn: String): Boolean {
        if (!isThisGameRunning()) return false
        val name = entry.localizedTitle(this)
        trackDialog(
            AlertDialog.Builder(this)
                .setTitle(GamepadBridge.tr(this, "游戏正在运行", "ゲーム実行中", "Game Is Running"))
                .setMessage(
                    GamepadBridge.tr(
                        this,
                        "《$name》正在后台运行，请先退出游戏后再$actionZh。",
                        "「$name」が実行中です。${actionJa}前にゲームを終了してください。",
                        "\"$name\" is currently running. Please exit the game before $actionEn."
                    )
                )
                .setPositiveButton(R.string.ok, null)
                .show()
        )
        return true
    }

    private fun launchGame(g: InstalledGame) {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        if (GameList.isDeletingGame(g.entry.id)) return
        val root = g.gameRoot ?: return
        if (!root.isDirectory || root.list() == null) {
            Toast.makeText(this, R.string.link_error_not_readable, Toast.LENGTH_LONG).show()
            refreshState()
            return
        }
        val runningId = AppSettings.getRunningGameId(this)
        val gameRunning = ElfRuntimeUtils.isGameProcessRunning(this)
        if (gameRunning && runningId != null && runningId != g.entry.id) {
            showOtherGameRunningDialog(runningId, g, root)
            return
        }
        if (gameRunning && runningId == g.entry.id) {
            startGameActivityNow(g, root, clearTask = false)
            return
        }
        val saveDir = AppStorage.gameSaveDirPath(this, g.entry.id)
        WebDavSettingsDialog.syncBeforeLaunch(this, saveDir) {
            WebDavSaveSync.markGameSessionStarted(this, saveDir)
            startGameActivityNow(g, root, clearTask = true)
        }
    }

    @JvmOverloads
    internal fun buildGameLaunchIntent(g: InstalledGame, root: File, clearTask: Boolean = false): Intent {
        val saveDir = AppStorage.gameSaveDirPath(this, g.entry.id)
        val effEngine = g.effectiveEngine(this)
        val effEncoding = g.effectiveEncoding(this)
        val title = g.entry.localizedTitle(this)
        val customFont = GameFontSettings.resolveFont(this, g.entry.id)?.absolutePath.orEmpty()
        val ai5Id = if (effEngine == ElfEngine.AI5WIN) {
            g.ai5GameId
                ?: g.entry.ai5GameId
                ?: GameCatalog.findById(g.entry.id)?.id
                ?: ""
        } else {
            ""
        }
        val taskFlags = if (clearTask) {
            Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK
        } else {
            Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP
        }
        return Intent(this, ElfGameActivity::class.java).apply {
            addFlags(taskFlags)
            putExtra(ElfGameActivity.EXTRA_GAME_ID, g.entry.id)
            putExtra(ElfGameActivity.EXTRA_GAME_DIR, root.absolutePath)
            putExtra(ElfGameActivity.EXTRA_SAVE_DIR, saveDir.absolutePath)
            putExtra(ElfGameActivity.EXTRA_ENGINE, effEngine.id)
            putExtra(ElfGameActivity.EXTRA_ENCODING, effEncoding)
            putExtra(ElfGameActivity.EXTRA_AI5_GAME_ID, ai5Id)
            putExtra(ElfGameActivity.EXTRA_GAME_TITLE, title)
            putExtra(ElfGameActivity.EXTRA_GAME_FONT, customFont)
        }
    }

    private fun startGameActivityNow(g: InstalledGame, root: File, clearTask: Boolean = true) {
        AppSettings.setRunningGameIdSync(this, g.entry.id)
        startActivity(buildGameLaunchIntent(g, root, clearTask = clearTask))
    }

    private fun showOtherGameRunningDialog(runningGameId: String, targetGame: InstalledGame, targetRoot: File) {
        val runningEntry = ElfRuntimeUtils.entryFor(this, runningGameId)
        val runningTitle = runningEntry.localizedTitle(this)
        val targetTitle = targetGame.entry.localizedTitle(this)
        trackDialog(
            AlertDialog.Builder(this)
                .setTitle(GamepadBridge.tr(this, "已有游戏正在运行", "他のゲームが実行中です", "Another Game Is Running"))
                .setMessage(
                    GamepadBridge.tr(
                        this,
                        "《$runningTitle》仍在后台运行，请先切换回去保存退出，或强制关闭后再启动《$targetTitle》。",
                        "「$runningTitle」がバックグラウンドで実行中です。戻ってセーブ・終了するか、強制終了してから「$targetTitle」を起動してください。",
                        "\"$runningTitle\" is still running in the background. Switch back to save and exit, or force close it before launching \"$targetTitle\"."
                    )
                )
                .setPositiveButton(
                    GamepadBridge.tr(this, "切换回当前游戏", "実行中のゲームに戻る", "Switch to Running Game")
                ) { _, _ ->
                    if (ElfRuntimeUtils.isGameProcessRunning(this)) {
                        val resumeIntent = Intent(this, ElfGameActivity::class.java).apply {
                            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_SINGLE_TOP)
                            putExtra(ElfGameActivity.EXTRA_GAME_ID, runningGameId)
                        }
                        startActivity(resumeIntent)
                    } else {
                        val appCtx = applicationContext
                        try {
                            ioExecutor.execute {
                                val lctx = AppSettings.wrapThemeContext(appCtx)
                                val runningInstalled = runCatching { GameList.findInstalledById(lctx, runningGameId) }.getOrNull()
                                mainHandler.post {
                                    if (isFinishing || isDestroyed) return@post
                                    val root = runningInstalled?.gameRoot
                                    if (runningInstalled != null && root != null) {
                                        startGameActivityNow(runningInstalled, root)
                                    } else {
                                        refreshState()
                                    }
                                }
                            }
                        } catch (_: RejectedExecutionException) {
                        }
                    }
                }
                .setNeutralButton(
                    GamepadBridge.tr(this, "强制关闭并启动", "強制終了して起動", "Force Close & Launch")
                ) { _, _ ->
                    forceCloseAndLaunchGame(targetGame, targetRoot)
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
        )
    }

    private fun forceCloseAndLaunchGame(targetGame: InstalledGame, targetRoot: File) {
        pendingLaunchRunnable?.let { mainHandler.removeCallbacks(it) }
        pendingLaunchRunnable = null
        ElfRuntimeUtils.killGameProcess(this)
        AppSettings.clearRunningGameIdSync(this)

        var attempts = 0
        val poll = object : Runnable {
            override fun run() {
                if (isFinishing || isDestroyed) {
                    pendingLaunchRunnable = null
                    return
                }
                if (!ElfRuntimeUtils.isGameProcessRunning(this@GameHubActivity) || attempts >= 18) {
                    pendingLaunchRunnable = null
                    val saveDir = AppStorage.gameSaveDirPath(this@GameHubActivity, targetGame.entry.id)
                    WebDavSettingsDialog.syncBeforeLaunch(this@GameHubActivity, saveDir) {
                        WebDavSaveSync.markGameSessionStarted(this@GameHubActivity, saveDir)
                        startGameActivityNow(targetGame, targetRoot)
                    }
                } else {
                    attempts++
                    mainHandler.postDelayed(this, 80L)
                }
            }
        }
        pendingLaunchRunnable = poll
        mainHandler.postDelayed(poll, 120L)
    }

    private fun renderInstallState(st: InstallState) {
        if (isFinishing || isDestroyed) return
        when (st) {
            is InstallState.Idle -> dismissProgressDialog()
            is InstallState.Installing -> {
                if (!st.backgrounded && (st.targetGameId == null || st.targetGameId == gameId)) {
                    progressDialog = InstallManager.bindProgressDialog(this, progressDialog, st, entry.accentColor)
                } else {
                    dismissProgressDialog()
                }
                val installingHere = InstallManager.isInstallingForGame(gameId)
                if (installingHere != lastInstallingHere) refreshState()
            }
            is InstallState.Succeeded -> {
                dismissProgressDialog()
                InstallManager.consumeTerminalState()
                refreshState()
                Toast.makeText(this, st.message, Toast.LENGTH_LONG).show()
            }
            is InstallState.Cancelled -> {
                dismissProgressDialog()
                InstallManager.consumeTerminalState()
                refreshState()
                Toast.makeText(
                    this,
                    if (st.paused) R.string.online_download_paused_toast else R.string.install_cancelled_toast,
                    Toast.LENGTH_SHORT
                ).show()
            }
            is InstallState.Failed -> {
                dismissProgressDialog()
                InstallManager.consumeTerminalState()
                refreshState()
                if (st.passwordProtected) {
                    trackDialog(
                        AlertDialog.Builder(this)
                            .setTitle(R.string.action_local_install)
                            .setMessage(st.errorMessage)
                            .setPositiveButton(R.string.ok, null)
                            .show()
                    )
                } else {
                    Toast.makeText(this, getString(R.string.import_failed, st.errorMessage), Toast.LENGTH_LONG).show()
                }
            }
        }
    }

    private fun dismissProgressDialog() {
        progressDialog?.let { if (it.isShowing) try { it.dismiss() } catch (_: Throwable) {} }
        progressDialog = null
    }

    private fun showFolderInfoDialog() {
        val g = currentGame ?: return
        val root = g.gameRoot ?: return
        val engineName = g.effectiveEngine(this).displayName
        try {
            ioExecutor.execute {
                val fileCount = runCatching { root.list()?.size ?: 0 }.getOrDefault(0)
                mainHandler.post {
                    if (isFinishing || isDestroyed) return@post
                    val msg = "${root.absolutePath}\n\n" +
                        GamepadBridge.tr(
                            this,
                            "引擎：$engineName · 目录项数：$fileCount",
                            "エンジン：$engineName · 項目数：$fileCount",
                            "Engine: $engineName · Entries: $fileCount"
                        )
                    trackDialog(
                        AlertDialog.Builder(this)
                            .setTitle(R.string.mod_mgr_game_dir)
                            .setMessage(msg)
                            .setPositiveButton(R.string.ok, null)
                            .setNeutralButton(GamepadBridge.tr(this, "复制路径", "パスをコピー", "Copy Path")) { _, _ ->
                                val cm = getSystemService(CLIPBOARD_SERVICE) as? ClipboardManager
                                cm?.setPrimaryClip(ClipData.newPlainText("Game Directory", root.absolutePath))
                                Toast.makeText(
                                    this,
                                    GamepadBridge.tr(this, "已复制路径", "パスをコピーしました", "Path copied"),
                                    Toast.LENGTH_SHORT
                                ).show()
                            }
                            .show()
                    )
                }
            }
        } catch (_: RejectedExecutionException) {
        }
    }

    private fun openModManager() {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        if (GameList.isDeletingGame(gameId)) return
        val g = currentGame ?: return
        if (!g.isInstalled) {
            Toast.makeText(this, R.string.install_first, Toast.LENGTH_SHORT).show()
            return
        }
        startActivity(Intent(this, ModManagerActivity::class.java).apply {
            putExtra(EXTRA_GAME_ID, g.entry.id)
        })
    }

    private fun openSaveManager() {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        startActivity(Intent(this, SaveManagerActivity::class.java).apply {
            putExtra(EXTRA_GAME_ID, gameId)
        })
    }

    private fun openFontSettings() {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        startActivity(Intent(this, FontSettingsActivity::class.java).apply {
            putExtra(FontSettingsActivity.EXTRA_GAME_ID, gameId)
            putExtra(FontSettingsActivity.EXTRA_GAME_KEY, gameId)
            putExtra(FontSettingsActivity.EXTRA_GAME_TITLE, entry.localizedTitle(this@GameHubActivity))
        })
    }

    private fun openAiTranslateSettings() {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        startActivity(Intent(this, AiTranslateSettingsActivity::class.java).apply {
            putExtra(AiTranslateSettingsActivity.EXTRA_GAME_KEY, gameId)
            putExtra(AiTranslateSettingsActivity.EXTRA_GAME_ID, gameId)
            putExtra(AiTranslateSettingsActivity.EXTRA_GAME_TITLE, entry.localizedTitle(this@GameHubActivity))
        })
    }

    private fun openGamepadSettings() {
        startActivity(Intent(this, GamepadSettingsActivity::class.java).apply {
            putExtra(GamepadSettingsActivity.EXTRA_GAME_ID, gameId)
            putExtra(GamepadSettingsActivity.EXTRA_PROFILE_KEY, gameId)
            putExtra(GamepadSettingsActivity.EXTRA_GAME_TITLE, entry.localizedTitle(this@GameHubActivity))
        })
    }

    private fun openTouchGuide() {
        val effEngine = currentGame?.effectiveEngine(this) ?: entry.engine
        TouchControlsGuide.showDialog(
            activity = this,
            initialEngine = TouchControlsGuide.fromGameEngine(effEngine),
            accentColor = entry.accentColor,
            onDialogCreated = { trackDialog(it) }
        )
    }

    private fun showEncodingPicker() {
        val g = currentGame ?: return
        val options = arrayOf(
            getString(R.string.encoding_auto),
            getString(R.string.encoding_sjis),
            getString(R.string.encoding_gbk),
            getString(R.string.encoding_utf8)
        )
        val values = arrayOf(
            AppSettings.ENCODING_AUTO,
            AppSettings.ENCODING_CP932,
            AppSettings.ENCODING_CP936,
            AppSettings.ENCODING_UTF8
        )
        val currentValue = AppSettings.getGameEncodingOverride(this, g.entry.id)
        val current = values.indexOf(currentValue).coerceAtLeast(0)
        trackDialog(
            AlertDialog.Builder(this)
                .setTitle(R.string.encoding_dialog_title)
                .setSingleChoiceItems(options, current) { dialog, which ->
                    val chosen = values[which]
                    val changed = chosen != currentValue
                    AppSettings.setGameEncodingOverride(this, g.entry.id, chosen)
                    dialog.dismiss()
                    refreshState()
                    if (changed) {
                        GameRestartHint.showIfSameGameRunning(this, g.entry.id)
                    }
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
        )
    }

    private fun showEnginePicker() {
        val g = currentGame ?: return
        val detectedName = (g.detectedEngine ?: g.entry.engine).displayName
        val options = arrayOf(
            getString(R.string.engine_auto, detectedName),
            getString(R.string.engine_ai6win),
            getString(R.string.engine_ai5win)
        )
        val values = arrayOf(
            AppSettings.ENGINE_AUTO,
            AppSettings.ENGINE_AI6WIN,
            AppSettings.ENGINE_AI5WIN
        )
        val currentValue = AppSettings.getGameEngineOverride(this, g.entry.id)
        val current = values.indexOf(currentValue).coerceAtLeast(0)
        trackDialog(
            AlertDialog.Builder(this)
                .setTitle(R.string.engine_dialog_title)
                .setSingleChoiceItems(options, current) { dialog, which ->
                    val chosen = values[which]
                    val changed = chosen != currentValue
                    AppSettings.setGameEngineOverride(this, g.entry.id, chosen)
                    dialog.dismiss()
                    refreshState()
                    if (changed) {
                        GameRestartHint.showIfSameGameRunning(this, g.entry.id)
                    }
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
        )
    }

    private fun confirmDeleteGame() {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        val g = currentGame ?: return
        if (!g.isInstalled || GameList.isDeletingGame(g.entry.id)) return
        if (g.isLinked) {
            if (blockIfThisGameRunning("移除路径链接", "パス連携を解除する", "removing this linked path")) return
            val displayPath = g.linkedEntryPath ?: g.gameRoot?.absolutePath.orEmpty()
            trackDialog(
                AlertDialog.Builder(this)
                    .setTitle(R.string.action_unlink_game)
                    .setMessage(getString(R.string.unlink_game_message, g.entry.localizedTitle(this), displayPath))
                    .setPositiveButton(R.string.confirm) { _, _ ->
                        if (GameList.isDeletingGame(g.entry.id)) return@setPositiveButton
                        if (blockIfThisGameRunning("移除路径链接", "パス連携を解除する", "removing this linked path")) return@setPositiveButton
                        GameList.startDeleteGame(this, g) { unlinked ->
                            if (isFinishing || isDestroyed) return@startDeleteGame
                            if (unlinked) {
                                Toast.makeText(this, R.string.unlink_game_done_toast, Toast.LENGTH_SHORT).show()
                            }
                            if (!ElfRuntimeUtils.isBuiltInGameId(g.entry.id)) {
                                finish()
                            } else {
                                if (gameId == g.entry.id) {
                                    currentGame = InstalledGame(g.entry, null, null, false)
                                }
                                refreshState()
                            }
                        }
                    }
                    .setNegativeButton(R.string.cancel, null)
                    .show()
            )
            return
        }
        if (blockIfThisGameRunning("删除游戏", "ゲームを削除する", "deleting this game")) return
        trackDialog(
            AlertDialog.Builder(this)
                .setTitle(R.string.action_delete_base_game)
                .setMessage(getString(R.string.delete_base_game_message, g.entry.localizedTitle(this)))
                .setPositiveButton(R.string.confirm) { _, _ ->
                    if (GameList.isDeletingGame(g.entry.id)) return@setPositiveButton
                    if (blockIfThisGameRunning("删除游戏", "ゲームを削除する", "deleting this game")) return@setPositiveButton
                    val busyDialog = trackDialog(
                        InstallManager.showIndefiniteDialog(
                            this,
                            getString(R.string.action_delete_base_game),
                            GamepadBridge.tr(this, "正在删除游戏文件…", "ゲームファイルを削除中…", "Deleting game files..."),
                            entry.accentColor
                        )
                    )
                    val started = GameList.startDeleteGame(this, g) { _ ->
                        try { if (busyDialog.isShowing) busyDialog.dismiss() } catch (_: Throwable) {}
                        if (!isFinishing && !isDestroyed) {
                            if (gameId == g.entry.id) {
                                currentGame = InstalledGame(g.entry, null, null, false)
                            }
                            refreshState()
                        }
                    }
                    if (!started) {
                        try { if (busyDialog.isShowing) busyDialog.dismiss() } catch (_: Throwable) {}
                    }
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
        )
    }

    private fun launchLocalImportPicker() {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        if (AppStorage.isClearingCache()) {
            AppStorage.notifyCacheClearInProgress(this)
            return
        }
        if (GameList.isDeletingGame(gameId)) return
        if (currentGame?.isInstalled == true &&
            blockIfThisGameRunning("重新导入游戏", "ゲームを再インポートする", "re-importing this game")
        ) return
        if (InstallManager.isInstalling()) {
            Toast.makeText(this, R.string.settings_clear_cache_busy_toast, Toast.LENGTH_SHORT).show()
            return
        }
        trackDialog(
            ElfRuntimeUtils.showLocalGameImportDialog(
                activity = this,
                titleRes = R.string.action_local_install,
                archiveReqCode = REQ_IMPORT_ARCHIVE,
                dirReqCode = REQ_IMPORT_FOLDER,
                accentColor = entry.accentColor,
                onLinkDirectPath = { startDirectPathLinkFlow() }
            )
        )
    }

    private fun startDirectPathLinkFlow() {
        LinkedPathUi.showLinkPathChooser(
            activity = this,
            treePickerReqCode = REQ_LINK_FOLDER,
            accentColor = entry.accentColor,
            onPermissionRequested = { pendingLinkAfterStoragePermission = true },
            onManualPathSelected = { dir -> linkExternalDirectory(dir) },
            onTrackDialog = { trackDialog(it) }
        )
    }

    private fun linkExternalDirectory(dir: File) {
        val targetId = if (ElfRuntimeUtils.isBuiltInGameId(gameId)) gameId else null
        GameList.linkDirectoryAsync(this, dir, targetGameId = targetId) { result ->
            if (isFinishing || isDestroyed) return@linkDirectoryAsync
            if (result.error == null) {
                if (targetId == null && result.addedGames.size == 1) {
                    val linkedNorm = LinkedGameStorage.normalizePath(result.addedGames[0])
                    val appCtx = applicationContext
                    try {
                        ioExecutor.execute {
                            val lctx = AppSettings.wrapThemeContext(appCtx)
                            val scanned = runCatching { GameList.scanAll(lctx, GameSortMode.CATALOG) }.getOrDefault(emptyList())
                            val matched = scanned.firstOrNull { g ->
                                val ep = g.linkedEntryPath?.let { LinkedGameStorage.normalizePathString(it) }
                                val rp = g.gameRoot?.let { LinkedGameStorage.normalizePath(it) }
                                ep == linkedNorm || rp == linkedNorm
                            }
                            mainHandler.post {
                                if (isFinishing || isDestroyed) return@post
                                if (matched != null && matched.entry.id != gameId) {
                                    gameId = matched.entry.id
                                    currentGame = null
                                    lastStyledChromeKey = null
                                }
                                refreshState()
                            }
                        }
                    } catch (_: RejectedExecutionException) {
                        refreshState()
                    }
                } else {
                    refreshState()
                }
            }
            LinkedPathUi.showLinkResultFeedback(
                activity = this,
                result = result,
                accentColor = entry.accentColor,
                onPermissionRequested = { pendingLinkAfterStoragePermission = true },
                onTrackDialog = { trackDialog(it) }
            )
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == STORAGE_PERMISSION_REQUEST) {
            if (pendingLinkAfterStoragePermission) {
                pendingLinkAfterStoragePermission = false
                if (AppStorage.hasPermission(this)) {
                    pendingPostResumeAction = { startDirectPathLinkFlow() }
                }
            }
            return
        }
        if (resultCode == RESULT_OK) {
            val uri = data?.data ?: return
            if (AppStorage.isMigrationInProgress()) {
                AppStorage.notifyMigrationInProgress(this)
                return
            }
            if (AppStorage.isClearingCache()) {
                AppStorage.notifyCacheClearInProgress(this)
                return
            }
            if ((requestCode == REQ_IMPORT_ARCHIVE || requestCode == REQ_IMPORT_FOLDER || requestCode == REQ_LINK_FOLDER) &&
                currentGame?.isInstalled == true &&
                blockIfThisGameRunning("重新导入游戏", "ゲームを再インポートする", "re-importing this game")
            ) return
            when (requestCode) {
                REQ_IMPORT_ARCHIVE -> {
                    if (!ElfRuntimeUtils.isBuiltInGameId(gameId) && currentGame?.isLinked == true) {
                        Toast.makeText(this, InstallManager.linkedCustomOverwriteMessage(this), Toast.LENGTH_LONG).show()
                        return
                    }
                    InstallForegroundService.requestNotificationPermissionIfNeeded(this)
                    InstallManager.startLocalArchiveImport(this, uri, targetGameId = gameId)
                }
                REQ_IMPORT_FOLDER -> {
                    if (!ElfRuntimeUtils.isBuiltInGameId(gameId) && currentGame?.isLinked == true) {
                        Toast.makeText(this, InstallManager.linkedCustomOverwriteMessage(this), Toast.LENGTH_LONG).show()
                        return
                    }
                    InstallForegroundService.requestNotificationPermissionIfNeeded(this)
                    InstallManager.startLocalFolderImport(this, uri, targetGameId = gameId)
                }
                REQ_LINK_FOLDER -> {
                    pendingPostResumeAction = {
                        LinkedPathUi.handlePickedTreeUri(
                            activity = this,
                            uri = uri,
                            accentColor = entry.accentColor,
                            onResolvedDir = { dir -> linkExternalDirectory(dir) },
                            onTrackDialog = { trackDialog(it) }
                        )
                    }
                }
            }
        }
    }
}
