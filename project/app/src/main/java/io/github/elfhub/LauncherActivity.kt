package io.github.elfhub

import android.app.AlertDialog
import android.app.Dialog
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.text.Editable
import android.text.TextWatcher
import android.view.LayoutInflater
import android.view.Menu
import android.view.MenuItem
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.AdapterView
import android.widget.BaseAdapter
import android.widget.EditText
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.ListView
import android.widget.TextView
import android.widget.Toast
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import java.io.File
import java.util.Locale
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.atomic.AtomicInteger

class LauncherActivity : ThemedActivity() {
    companion object {
        private const val REQ_IMPORT_ARCHIVE = 1001
        private const val REQ_ONBOARDING = 1002
        private const val REQ_IMPORT_FOLDER = 1003
        private const val REQ_LINK_FOLDER = 1004
        private const val STATE_SEARCH_VISIBLE = "STATE_SEARCH_VISIBLE"
        private const val STATE_SEARCH_QUERY = "STATE_SEARCH_QUERY"
        private const val STATE_ENGINE_FILTER = "STATE_ENGINE_FILTER"
        private const val STATE_ONBOARDING_LAUNCHED = "STATE_ONBOARDING_LAUNCHED"
        private const val STATE_AVAILABLE_RELEASE = "STATE_AVAILABLE_RELEASE"
        private const val STATE_PENDING_LINK_PERMISSION = "STATE_PENDING_LINK_PERMISSION"

        private const val FILTER_ALL = 0
        private const val FILTER_INSTALLED = 1
        private const val FILTER_AI6WIN = 2
        private const val FILTER_AI5WIN = 3
        private const val FILTER_FAVORITES = 4

        private const val HEADER_ID_FAVORITES = -1L
        private const val HEADER_ID_INSTALLED = -2L
        private const val HEADER_ID_ALL_GAMES = -3L
    }

    private lateinit var listView: ListView
    private lateinit var searchBar: View
    private lateinit var searchInput: EditText
    private lateinit var searchEmpty: TextView
    private lateinit var activeInstallBanner: TextView
    private lateinit var updateBanner: TextView
    private lateinit var fabImport: ImageButton
    private lateinit var chipAll: TextView
    private lateinit var chipFavorites: TextView
    private lateinit var chipInstalled: TextView
    private lateinit var chipAi6: TextView
    private lateinit var chipAi5: TextView

    private var activeFilter: Int = FILTER_ALL
    private var lastStyledFilterKey: String? = null
    private var lastRenderedSortMode: GameSortMode = GameSortMode.CATALOG
    private var allGames: List<InstalledGame> = emptyList()
    private var displayItems: List<AdapterItem> = emptyList()
    private var lastRenderedFavoriteIds: Set<String> = emptySet()
    private lateinit var adapter: GameCardAdapter
    private var progressDialog: Dialog? = null
    private var migrationDialog: Dialog? = null
    private val trackedDialogs = mutableListOf<Dialog>()
    private var onboardingLaunched = false
    private var availableRelease: String? = null
    private var backgroundUpdateCheckStarted = false
    private var storagePermissionPrompted = false
    private var pendingLinkAfterStoragePermission = false
    private var pendingPostResumeAction: (() -> Unit)? = null
    private var searchBackCallback: Any? = null
    private var cachedRunningGameId: String? = null
    private var lastInstallingStateKey: String? = null
    private val scanExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "LauncherGameScan").apply { isDaemon = true }
    }
    private val scanGeneration = AtomicInteger(0)
    private var hasLoadedGames = false

    private val installListener: (InstallState) -> Unit = { st ->
        renderInstallState(st)
    }

    private val migrationListener: (StorageMigrationState) -> Unit = { st ->
        renderMigrationState(st)
    }

    private fun <T : Dialog> trackDialog(dlg: T): T {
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
        AppSettings.applyPlatformNightMode(this)
        setContentView(R.layout.launcher)
        title = getString(R.string.select_game_title)

        onboardingLaunched = savedInstanceState?.getBoolean(STATE_ONBOARDING_LAUNCHED) == true
        pendingLinkAfterStoragePermission = savedInstanceState?.getBoolean(STATE_PENDING_LINK_PERMISSION) == true
        availableRelease = savedInstanceState?.getString(STATE_AVAILABLE_RELEASE)
            ?: AppUpdater.getAvailableRelease()?.tag
        activeFilter = savedInstanceState?.getInt(STATE_ENGINE_FILTER, FILTER_ALL) ?: FILTER_ALL

        listView = findViewById(R.id.list)
        searchBar = findViewById(R.id.search_bar_container)
        searchInput = findViewById(R.id.search_input)
        searchEmpty = findViewById(R.id.search_empty_view)
        activeInstallBanner = findViewById(R.id.active_install_banner)
        updateBanner = findViewById(R.id.update_banner)
        fabImport = findViewById(R.id.fab_import_game)
        chipAll = findViewById(R.id.chip_filter_all)
        chipFavorites = findViewById(R.id.chip_filter_favorites)
        chipInstalled = findViewById(R.id.chip_filter_installed)
        chipAi6 = findViewById(R.id.chip_filter_ai6)
        chipAi5 = findViewById(R.id.chip_filter_ai5)

        UiKit.bindEmptyState(searchEmpty, R.drawable.ic_search, getString(R.string.search_empty))

        val filterClick: (Int) -> Unit = { mode ->
            if (activeFilter != mode) {
                activeFilter = mode
                styleFilterChips()
                applyFilter(searchInput.text?.toString().orEmpty())
                scrollListToTopIfNotEmpty()
            }
        }
        chipAll.setOnClickListener { filterClick(FILTER_ALL) }
        chipFavorites.setOnClickListener { filterClick(FILTER_FAVORITES) }
        chipInstalled.setOnClickListener { filterClick(FILTER_INSTALLED) }
        chipAi6.setOnClickListener { filterClick(FILTER_AI6WIN) }
        chipAi5.setOnClickListener { filterClick(FILTER_AI5WIN) }
        styleFilterChips()

        adapter = GameCardAdapter()
        listView.adapter = adapter
        listView.setOnItemClickListener { _, _, position, _ ->
            if (AppStorage.isMigrationInProgress()) {
                AppStorage.notifyMigrationInProgress(this)
                return@setOnItemClickListener
            }
            val item = adapter.getGame(position) ?: return@setOnItemClickListener
            startActivity(Intent(this, GameHubActivity::class.java).apply {
                putExtra(GameHubActivity.EXTRA_GAME_ID, item.entry.id)
            })
        }

        activeInstallBanner.setOnClickListener { onActiveInstallBannerClick() }
        updateBanner.setOnClickListener { onUpdateBannerClick() }

        findViewById<ImageButton>(R.id.btn_search_clear).setOnClickListener {
            if (searchInput.text.isNotEmpty()) {
                searchInput.setText("")
            } else {
                closeSearchBar()
            }
        }
        searchInput.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {
                applyFilter(s?.toString().orEmpty())
            }
            override fun afterTextChanged(s: Editable?) {}
        })
        searchInput.setOnEditorActionListener { _, actionId, _ ->
            if (actionId == EditorInfo.IME_ACTION_SEARCH) {
                hideSoftKeyboard()
                true
            } else false
        }

        fabImport.setOnClickListener { showImportDialog() }

        val (initialGames, fromCache) = GameList.loadCachedSnapshot(this)
        lastRenderedSortMode = AppSettings.getGameSortMode(this)
        allGames = initialGames
        hasLoadedGames = fromCache
        cachedRunningGameId = AppSettings.getRunningGameId(this)

        if (savedInstanceState?.getBoolean(STATE_SEARCH_VISIBLE) == true) {
            searchBar.visibility = View.VISIBLE
            searchInput.setText(savedInstanceState.getString(STATE_SEARCH_QUERY).orEmpty())
            registerSearchBackCallback()
        } else {
            applyFilter("")
        }

        if (!AppSettings.isOnboardingComplete(this) && !onboardingLaunched) {
            onboardingLaunched = true
            @Suppress("DEPRECATION")
            startActivityForResult(Intent(this, OnboardingActivity::class.java), REQ_ONBOARDING)
        } else if (savedInstanceState == null) {
            maybeStartBackgroundUpdateCheck()
        }
        renderUpdateBanner()
    }

    private fun maybeStartBackgroundUpdateCheck() {
        if (backgroundUpdateCheckStarted) return
        if (!AppSettings.isOnboardingComplete(this)) return
        if (!AppSettings.isUpdateCheckEnabled(this)) return
        backgroundUpdateCheckStarted = true
        AppUpdater.checkInBackground(this) { release ->
            availableRelease = release.tag
            renderUpdateBanner()
        }
    }

    private fun onUpdateBannerClick() {
        val tag = availableRelease ?: return
        val cached = AppUpdater.getAvailableRelease()?.takeIf { it.tag.equals(tag, ignoreCase = true) }
        if (cached != null) {
            AppUpdater.showUpdateDialog(this, cached)
        } else {
            AppUpdater.checkManually(this, onUpdateFound = { release ->
                availableRelease = release.tag
                renderUpdateBanner()
            })
        }
    }

    private fun renderUpdateBanner() {
        if (!AppSettings.isUpdateCheckEnabled(this)) {
            availableRelease = null
        } else if (availableRelease == null) {
            availableRelease = AppUpdater.getAvailableRelease()?.tag
        }
        val tag = availableRelease
        updateBanner.visibility = if (tag == null) View.GONE else View.VISIBLE
        if (tag != null) {
            updateBanner.text = getString(R.string.update_available_message, tag)
        }
    }

    private fun styleFilterChips() {
        val palette = AppSettings.getColorPalette(this)
        val customColor = if (palette == AppSettings.PALETTE_CUSTOM) AppSettings.getCustomPaletteColor(this) else 0
        val key = "$activeFilter:${UiKit.isNight(this)}:$palette:$customColor"
        if (lastStyledFilterKey == key) return
        lastStyledFilterKey = key
        UiKit.styleFilterChip(chipAll, activeFilter == FILTER_ALL)
        UiKit.styleFilterChip(chipFavorites, activeFilter == FILTER_FAVORITES)
        UiKit.styleFilterChip(chipInstalled, activeFilter == FILTER_INSTALLED)
        UiKit.styleFilterChip(chipAi6, activeFilter == FILTER_AI6WIN)
        UiKit.styleFilterChip(chipAi5, activeFilter == FILTER_AI5WIN)
    }

    /** ListView.setSelection(0) is not safe when the current filtered adapter has no rows. */
    private fun scrollListToTopIfNotEmpty() {
        if (::listView.isInitialized && ::adapter.isInitialized && adapter.count > 0) {
            listView.setSelection(0)
        }
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putBoolean(STATE_ONBOARDING_LAUNCHED, onboardingLaunched)
        outState.putBoolean(STATE_PENDING_LINK_PERMISSION, pendingLinkAfterStoragePermission)
        outState.putString(STATE_AVAILABLE_RELEASE, availableRelease)
        outState.putInt(STATE_ENGINE_FILTER, activeFilter)
        outState.putBoolean(STATE_SEARCH_VISIBLE, ::searchBar.isInitialized && searchBar.visibility == View.VISIBLE)
        outState.putString(STATE_SEARCH_QUERY, if (::searchInput.isInitialized) searchInput.text?.toString().orEmpty() else "")
    }

    override fun onResume() {
        super.onResume()
        if (recreatingForTheme) return
        InstallManager.addListener(installListener)
        AppStorage.addMigrationListener(migrationListener)
        renderMigrationState(AppStorage.migrationState)
        OnlineInstaller.refreshCatalogAsync(this)
        styleFilterChips()
        val currentFavs = AppSettings.getFavoriteGameIds(this)
        val currentSort = AppSettings.getGameSortMode(this)
        val sortChanged = currentSort != lastRenderedSortMode
        if (sortChanged) {
            lastRenderedSortMode = currentSort
            allGames = GameList.sortGames(this, allGames, currentSort)
            applyFilter(searchInput.text?.toString().orEmpty())
            scrollListToTopIfNotEmpty()
            invalidateOptionsMenu()
        } else if (hasLoadedGames && currentFavs != lastRenderedFavoriteIds) {
            applyFilter(searchInput.text?.toString().orEmpty())
        }
        reloadGames()
        renderInstallState(InstallManager.state)
        maybeStartBackgroundUpdateCheck()
        renderUpdateBanner()
        checkPublicStorageState()
        ErrorReportKit.checkAndShowPendingCrash(this)
        WebDavSaveSync.flushPendingExitUploadAsync(this)
        AppUpdater.resumePendingInstall(this)
        pendingPostResumeAction?.let { action ->
            pendingPostResumeAction = null
            action()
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

    private fun checkPublicStorageState() {
        if (!AppSettings.isOnboardingComplete(this)) return
        if (!AppSettings.prefersPublicStorage(this)) return
        if (!AppStorage.hasPermission(this)) {
            if (!storagePermissionPrompted) {
                storagePermissionPrompted = true
                trackDialog(
                    AlertDialog.Builder(this)
                        .setTitle(R.string.storage_location)
                        .setMessage(
                            GamepadBridge.tr(
                                this,
                                "当前尚未授予“所有文件访问权限”，游戏与存档会暂时存放在应用专属目录。\n\n授予权限后将自动启用公共目录：${AppStorage.sharedStorageDirectory(this).absolutePath}",
                                "ストレージ権限がまだ許可されていないため、現在はアプリ専用フォルダに保存されます。\n\n許可すると共有フォルダ（${AppStorage.sharedStorageDirectory(this).absolutePath}）が有効になります。",
                                "All-files storage access is not granted yet, so games and saves are temporarily stored in app-private storage.\n\nGrant access to use the shared folder: ${AppStorage.sharedStorageDirectory(this).absolutePath}"
                            )
                        )
                        .setPositiveButton(GamepadBridge.tr(this, "去授权", "許可する", "Grant Access")) { _, _ ->
                            requestSharedStorageAccess()
                        }
                        .setNegativeButton(GamepadBridge.tr(this, "改用应用专属目录", "アプリ専用に変更", "Use App-Private")) { _, _ ->
                            AppSettings.setPublicStorage(this, false)
                            ErrorReportKit.markExistingCrashesSeen(this)
                        }
                        .setNeutralButton(R.string.cancel, null)
                        .show()
                        .also { UiKit.tintAlertDialog(it, UiKit.primaryColor(this)) }
                )
            }
            return
        }
        AppStorage.startMigrationIfNeeded(this)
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
                reloadGames()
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

    private fun dismissMigrationDialog() {
        migrationDialog?.let { if (it.isShowing) try { it.dismiss() } catch (_: Throwable) {} }
        migrationDialog = null
    }

    override fun onPause() {
        InstallManager.removeListener(installListener)
        AppStorage.removeMigrationListener(migrationListener)
        dismissProgressDialog()
        dismissMigrationDialog()
        super.onPause()
    }

    override fun onDestroy() {
        scanGeneration.incrementAndGet()
        scanExecutor.shutdownNow()
        unregisterSearchBackCallback()
        AppStorage.removeMigrationListener(migrationListener)
        dismissProgressDialog()
        dismissMigrationDialog()
        dismissTrackedDialogs()
        super.onDestroy()
    }

    override fun onCreateOptionsMenu(menu: Menu): Boolean {
        menuInflater.inflate(R.menu.launcher_menu, menu)
        return true
    }

    private fun sortMenuItemId(mode: GameSortMode): Int = when (mode) {
        GameSortMode.CATALOG -> R.id.action_sort_catalog
        GameSortMode.NAME -> R.id.action_sort_name
        GameSortMode.RELEASE_DATE -> R.id.action_sort_release_date
    }

    private fun sortModeShortLabelRes(mode: GameSortMode): Int = when (mode) {
        GameSortMode.CATALOG -> R.string.game_sort_catalog_short
        GameSortMode.NAME -> R.string.game_sort_name_short
        GameSortMode.RELEASE_DATE -> R.string.game_sort_release_date_short
    }

    override fun onPrepareOptionsMenu(menu: Menu): Boolean {
        val mode = AppSettings.getGameSortMode(this)
        val sortItem = menu.findItem(R.id.action_sort)
        if (sortItem != null) {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                sortItem.contentDescription =
                    "${getString(R.string.settings_game_sort)}, ${getString(sortModeShortLabelRes(mode))}"
            }
            val sortMenu = sortItem.subMenu
            if (sortMenu != null) {
                sortMenu.clearHeader()
                for (candidate in GameSortMode.values()) {
                    sortMenu.findItem(sortMenuItemId(candidate))?.isCheckable = true
                }
                sortMenu.findItem(sortMenuItemId(mode))?.isChecked = true
            }
        }
        return super.onPrepareOptionsMenu(menu)
    }

    private fun applyGameSortMode(mode: GameSortMode) {
        if (AppSettings.getGameSortMode(this) == mode) return
        AppSettings.setGameSortMode(this, mode)
        lastRenderedSortMode = mode
        allGames = GameList.sortGames(this, allGames, mode)
        applyFilter(searchInput.text?.toString().orEmpty())
        scrollListToTopIfNotEmpty()
        invalidateOptionsMenu()
    }

    override fun onOptionsItemSelected(item: MenuItem): Boolean {
        return when (item.itemId) {
            R.id.action_search -> {
                if (searchBar.visibility == View.VISIBLE) {
                    closeSearchBar()
                } else {
                    openSearchBar()
                }
                true
            }
            R.id.action_sort_catalog -> {
                applyGameSortMode(GameSortMode.CATALOG)
                true
            }
            R.id.action_sort_name -> {
                applyGameSortMode(GameSortMode.NAME)
                true
            }
            R.id.action_sort_release_date -> {
                applyGameSortMode(GameSortMode.RELEASE_DATE)
                true
            }
            R.id.action_settings -> {
                startActivity(Intent(this, SettingsActivity::class.java))
                true
            }
            else -> super.onOptionsItemSelected(item)
        }
    }

    private fun openSearchBar() {
        searchBar.visibility = View.VISIBLE
        searchInput.requestFocus()
        registerSearchBackCallback()
        val imm = getSystemService(INPUT_METHOD_SERVICE) as? InputMethodManager
        imm?.showSoftInput(searchInput, InputMethodManager.SHOW_IMPLICIT)
    }

    private fun closeSearchBar() {
        searchInput.setText("")
        searchBar.visibility = View.GONE
        hideSoftKeyboard()
        unregisterSearchBackCallback()
        applyFilter("")
    }

    private fun hideSoftKeyboard() {
        val imm = getSystemService(INPUT_METHOD_SERVICE) as? InputMethodManager
        imm?.hideSoftInputFromWindow(searchInput.windowToken, 0)
    }

    private fun registerSearchBackCallback() {
        if (Build.VERSION.SDK_INT >= 33 && searchBackCallback == null) {
            val cb = OnBackInvokedCallback { closeSearchBar() }
            onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, cb)
            searchBackCallback = cb
        }
    }

    private fun unregisterSearchBackCallback() {
        if (Build.VERSION.SDK_INT >= 33) {
            val cb = searchBackCallback as? OnBackInvokedCallback ?: return
            try { onBackInvokedDispatcher.unregisterOnBackInvokedCallback(cb) } catch (_: Throwable) {}
            searchBackCallback = null
        }
    }

    @Deprecated("Deprecated in Java")
    @Suppress("DEPRECATION")
    override fun onBackPressed() {
        if (searchBar.visibility == View.VISIBLE) {
            closeSearchBar()
        } else {
            super.onBackPressed()
        }
    }

    private fun reloadGames() {
        cachedRunningGameId = AppSettings.getRunningGameId(this)
        val gen = scanGeneration.incrementAndGet()
        val appCtx = applicationContext
        try {
            scanExecutor.execute {
                val scanned = runCatching {
                    val lctx = AppSettings.wrapThemeContext(appCtx)
                    GameList.scanAll(lctx)
                }.getOrElse { emptyList() }
                runOnUiThread {
                    if (isFinishing || isDestroyed || scanGeneration.get() != gen) return@runOnUiThread
                    val currentFavs = AppSettings.getFavoriteGameIds(this)
                    val engineFiltered = activeFilter == FILTER_AI6WIN || activeFilter == FILTER_AI5WIN
                    val changed = !hasLoadedGames || scanned != allGames ||
                        currentFavs != lastRenderedFavoriteIds || engineFiltered
                    hasLoadedGames = true
                    allGames = scanned
                    if (changed) {
                        applyFilter(searchInput.text?.toString().orEmpty())
                    } else {
                        adapter.notifyDataSetChanged()
                    }
                }
            }
        } catch (_: RejectedExecutionException) {
        }
    }

    private fun applyFilter(query: String) {
        val q = query.trim().lowercase(Locale.ROOT)
        val favoriteIds = AppSettings.getFavoriteGameIds(this)
        val byCategory = when (activeFilter) {
            FILTER_FAVORITES -> allGames.filter { it.entry.id in favoriteIds }
            FILTER_INSTALLED -> allGames.filter { it.isInstalled }
            FILTER_AI6WIN -> allGames.filter { it.effectiveEngine(this) == ElfEngine.AI6WIN }
            FILTER_AI5WIN -> allGames.filter { it.effectiveEngine(this) == ElfEngine.AI5WIN }
            else -> allGames
        }
        val filtered = if (q.isEmpty()) {
            byCategory
        } else {
            byCategory.filter { g ->
                val e = g.entry
                val eng = g.effectiveEngine(this).displayName.lowercase(Locale.ROOT)
                e.titleZh.lowercase(Locale.ROOT).contains(q) ||
                    e.titleJa.lowercase(Locale.ROOT).contains(q) ||
                    e.titleEn.lowercase(Locale.ROOT).contains(q) ||
                    e.id.lowercase(Locale.ROOT).contains(q) ||
                    eng.contains(q) ||
                    (e.year > 0 && e.year.toString().contains(q))
            }
        }
        displayItems = buildDisplayItems(filtered, favoriteIds)
        val showEmpty = displayItems.isEmpty() &&
            (hasLoadedGames || q.isNotEmpty() || activeFilter == FILTER_FAVORITES || activeFilter == FILTER_INSTALLED)
        if (showEmpty) {
            when {
                q.isNotEmpty() -> UiKit.bindEmptyState(searchEmpty, R.drawable.ic_search, getString(R.string.search_empty))
                activeFilter == FILTER_FAVORITES ->
                    UiKit.bindEmptyState(searchEmpty, R.drawable.ic_star_outline, getString(R.string.launcher_empty_favorites))
                activeFilter == FILTER_INSTALLED ->
                    UiKit.bindEmptyState(searchEmpty, R.drawable.ic_folder_open, getString(R.string.launcher_empty_installed))
                else -> UiKit.bindEmptyState(searchEmpty, R.drawable.ic_search, getString(R.string.search_empty))
            }
        }
        searchEmpty.visibility = if (showEmpty) View.VISIBLE else View.GONE
        listView.visibility = if (showEmpty) View.GONE else View.VISIBLE
        adapter.notifyDataSetChanged()
    }

    private fun buildDisplayItems(
        filtered: List<InstalledGame>,
        favoriteIds: Set<String> = AppSettings.getFavoriteGameIds(this)
    ): List<AdapterItem> {
        lastRenderedFavoriteIds = favoriteIds
        if (filtered.isEmpty()) return emptyList()

        if (activeFilter == FILTER_FAVORITES) {
            return filtered.map { AdapterItem.GameRow(it, isFavorite = true) }
        }

        val (favGames, nonFavGames) = filtered.partition { it.entry.id in favoriteIds }
        val (installedNonFav, catalogRest) = nonFavGames.partition { it.isInstalled }

        val built = ArrayList<AdapterItem>(filtered.size + 4)
        if (favGames.isNotEmpty()) {
            built.add(
                AdapterItem.SectionHeader(
                    titleRes = R.string.launcher_section_favorites,
                    count = favGames.size,
                    isFavorites = true,
                    stableId = HEADER_ID_FAVORITES
                )
            )
            favGames.forEach { built.add(AdapterItem.GameRow(it, isFavorite = true)) }
        }
        if (installedNonFav.isNotEmpty() && activeFilter != FILTER_INSTALLED) {
            built.add(
                AdapterItem.SectionHeader(
                    titleRes = R.string.launcher_section_installed,
                    count = installedNonFav.size,
                    isFavorites = false,
                    stableId = HEADER_ID_INSTALLED
                )
            )
            installedNonFav.forEach { built.add(AdapterItem.GameRow(it, isFavorite = false)) }
        } else if (installedNonFav.isNotEmpty()) {
            if (favGames.isNotEmpty()) {
                built.add(
                    AdapterItem.SectionHeader(
                        titleRes = R.string.launcher_section_installed,
                        count = installedNonFav.size,
                        isFavorites = false,
                        stableId = HEADER_ID_INSTALLED
                    )
                )
            }
            installedNonFav.forEach { built.add(AdapterItem.GameRow(it, isFavorite = false)) }
        }
        if (catalogRest.isNotEmpty()) {
            if (favGames.isNotEmpty() || installedNonFav.isNotEmpty()) {
                built.add(
                    AdapterItem.SectionHeader(
                        titleRes = R.string.launcher_section_all_games,
                        count = catalogRest.size,
                        isFavorites = false,
                        stableId = HEADER_ID_ALL_GAMES
                    )
                )
            }
            catalogRest.forEach { built.add(AdapterItem.GameRow(it, isFavorite = false)) }
        }
        return built
    }

    private fun renderInstallState(st: InstallState) {
        if (isFinishing || isDestroyed) return
        when (st) {
            is InstallState.Idle -> {
                lastInstallingStateKey = null
                activeInstallBanner.visibility = View.GONE
                dismissProgressDialog()
            }
            is InstallState.Installing -> {
                if (st.backgrounded) {
                    dismissProgressDialog()
                    val pctText = st.permille?.let { " · ${it / 10}%" } ?: ""
                    activeInstallBanner.text = "${getString(R.string.active_install_banner_text)}$pctText"
                    activeInstallBanner.visibility = View.VISIBLE
                } else {
                    activeInstallBanner.visibility = View.GONE
                    val accent = st.targetGameId?.let { GameCatalog.findById(it)?.accentColor } ?: UiKit.primaryColor(this)
                    progressDialog = InstallManager.bindProgressDialog(this, progressDialog, st, accent)
                }
                val stateKey = "installing:${st.targetGameId.orEmpty()}"
                if (lastInstallingStateKey != stateKey) {
                    lastInstallingStateKey = stateKey
                    adapter.notifyDataSetChanged()
                }
            }
            is InstallState.Succeeded -> {
                lastInstallingStateKey = null
                activeInstallBanner.visibility = View.GONE
                dismissProgressDialog()
                InstallManager.consumeTerminalState()
                reloadGames()
                Toast.makeText(this, st.message, Toast.LENGTH_LONG).show()
            }
            is InstallState.Cancelled -> {
                lastInstallingStateKey = null
                activeInstallBanner.visibility = View.GONE
                dismissProgressDialog()
                InstallManager.consumeTerminalState()
                adapter.notifyDataSetChanged()
                Toast.makeText(
                    this,
                    if (st.paused) R.string.online_download_paused_toast else R.string.install_cancelled_toast,
                    Toast.LENGTH_SHORT
                ).show()
            }
            is InstallState.Failed -> {
                lastInstallingStateKey = null
                activeInstallBanner.visibility = View.GONE
                dismissProgressDialog()
                InstallManager.consumeTerminalState()
                adapter.notifyDataSetChanged()
                if (st.passwordProtected) {
                    trackDialog(
                        AlertDialog.Builder(this)
                            .setTitle(R.string.import_dialog_title)
                            .setMessage(st.errorMessage)
                            .setPositiveButton(R.string.ok, null)
                            .show()
                            .also { UiKit.tintAlertDialog(it, UiKit.primaryColor(this)) }
                    )
                } else {
                    Toast.makeText(this, getString(R.string.import_failed, st.errorMessage), Toast.LENGTH_LONG).show()
                }
            }
        }
    }

    private fun onActiveInstallBannerClick() {
        val targetId = InstallManager.activeGameId()
        if (!targetId.isNullOrBlank()) {
            startActivity(Intent(this, GameHubActivity::class.java).apply {
                putExtra(GameHubActivity.EXTRA_GAME_ID, targetId)
                putExtra(InstallForegroundService.EXTRA_RESTORE_INSTALL_DIALOG, true)
            })
        } else {
            InstallManager.restoreDialog()
        }
    }

    private fun dismissProgressDialog() {
        progressDialog?.let { if (it.isShowing) try { it.dismiss() } catch (_: Throwable) {} }
        progressDialog = null
    }

    private fun showImportDialog() {
        if (AppStorage.isMigrationInProgress()) {
            AppStorage.notifyMigrationInProgress(this)
            return
        }
        if (InstallManager.isInstalling()) {
            Toast.makeText(this, R.string.settings_clear_cache_busy_toast, Toast.LENGTH_SHORT).show()
            return
        }
        trackDialog(
            ElfRuntimeUtils.showLocalGameImportDialog(
                activity = this,
                titleRes = R.string.import_dialog_title,
                archiveReqCode = REQ_IMPORT_ARCHIVE,
                dirReqCode = REQ_IMPORT_FOLDER,
                accentColor = UiKit.primaryColor(this),
                onLinkDirectPath = { startDirectPathLinkFlow() }
            )
        )
    }

    private fun startDirectPathLinkFlow() {
        LinkedPathUi.showLinkPathChooser(
            activity = this,
            treePickerReqCode = REQ_LINK_FOLDER,
            accentColor = UiKit.primaryColor(this),
            onPermissionRequested = { pendingLinkAfterStoragePermission = true },
            onManualPathSelected = { dir -> linkExternalDirectory(dir) },
            onTrackDialog = { trackDialog(it) }
        )
    }

    private fun linkExternalDirectory(dir: File) {
        GameList.linkDirectoryAsync(this, dir, targetGameId = null) { result ->
            if (isFinishing || isDestroyed) return@linkDirectoryAsync
            if (result.error == null) {
                reloadGames()
            }
            LinkedPathUi.showLinkResultFeedback(
                activity = this,
                result = result,
                accentColor = UiKit.primaryColor(this),
                onPermissionRequested = { pendingLinkAfterStoragePermission = true },
                onTrackDialog = { trackDialog(it) }
            )
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_ONBOARDING) {
            reloadGames()
            return
        }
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
            when (requestCode) {
                REQ_IMPORT_ARCHIVE -> {
                    InstallForegroundService.requestNotificationPermissionIfNeeded(this)
                    InstallManager.startLocalArchiveImport(this, uri, targetGameId = null)
                }
                REQ_IMPORT_FOLDER -> {
                    InstallForegroundService.requestNotificationPermissionIfNeeded(this)
                    InstallManager.startLocalFolderImport(this, uri, targetGameId = null)
                }
                REQ_LINK_FOLDER -> {
                    pendingPostResumeAction = {
                        LinkedPathUi.handlePickedTreeUri(
                            activity = this,
                            uri = uri,
                            accentColor = UiKit.primaryColor(this),
                            onResolvedDir = { dir -> linkExternalDirectory(dir) },
                            onTrackDialog = { trackDialog(it) }
                        )
                    }
                }
            }
        }
    }

    private sealed class AdapterItem {
        data class SectionHeader(
            val titleRes: Int,
            val count: Int,
            val isFavorites: Boolean,
            val stableId: Long
        ) : AdapterItem()

        data class GameRow(val game: InstalledGame, val isFavorite: Boolean) : AdapterItem()
    }

    private class HeaderViewHolder(
        val container: View,
        val icon: ImageView,
        val title: TextView,
        val count: TextView
    )

    private class RowViewHolder(
        val card: View,
        val iconFrame: View,
        val icon: ImageView,
        val title: TextView,
        val favoriteStar: ImageView,
        val badge: TextView,
        val engineBadge: TextView,
        val translationBadge: TextView
    ) {
        var boundAccent: Int = 0
        var boundNight: Boolean? = null
        var boundIconKey: String? = null
        var boundChipTone: UiKit.Tone? = null
        var boundEngineTone: UiKit.Tone? = null
        var boundTranslation: Boolean? = null
        var boundIsFavorite: Boolean? = null
    }

    private inner class GameCardAdapter : BaseAdapter() {
        private val viewTypeGame = 0
        private val viewTypeHeader = 1
        private val stableRowIds = HashMap<String, Long>(64)
        private var nextStableRowId: Long = 1L
        private val favoriteStarDesc: String = getString(R.string.action_favorite)

        override fun hasStableIds(): Boolean = true

        override fun getViewTypeCount(): Int = 2

        override fun getItemViewType(position: Int): Int = when (displayItems.getOrNull(position)) {
            is AdapterItem.SectionHeader -> viewTypeHeader
            else -> viewTypeGame
        }

        override fun areAllItemsEnabled(): Boolean = false

        override fun isEnabled(position: Int): Boolean =
            displayItems.getOrNull(position) is AdapterItem.GameRow

        override fun getCount(): Int = displayItems.size

        override fun getItem(position: Int): Any? = when (val item = displayItems.getOrNull(position)) {
            is AdapterItem.GameRow -> item.game
            is AdapterItem.SectionHeader -> getString(item.titleRes)
            null -> null
        }

        fun getGame(position: Int): InstalledGame? =
            (displayItems.getOrNull(position) as? AdapterItem.GameRow)?.game

        override fun getItemId(position: Int): Long {
            // ListView.setSelection(0) can query a stable ID even while the filtered list is empty
            // (for example the Favorites tab with no favorites). Return INVALID_ROW_ID rather than
            // indexing into an empty list.
            val item = displayItems.getOrNull(position) ?: return AdapterView.INVALID_ROW_ID
            return when (item) {
                is AdapterItem.GameRow -> {
                    val key = "${item.game.entry.id}:${item.game.gameRoot?.absolutePath.orEmpty()}"
                    stableRowIds.getOrPut(key) { nextStableRowId++ }
                }
                is AdapterItem.SectionHeader -> item.stableId
            }
        }

        override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
            when (val item = displayItems[position]) {
                is AdapterItem.SectionHeader -> {
                    val view: View
                    val holder: HeaderViewHolder
                    if (convertView != null && convertView.tag is HeaderViewHolder) {
                        view = convertView
                        holder = view.tag as HeaderViewHolder
                    } else {
                        view = LayoutInflater.from(this@LauncherActivity)
                            .inflate(R.layout.launcher_section_header, parent, false)
                        holder = HeaderViewHolder(
                            container = view.findViewById(R.id.section_header_container),
                            icon = view.findViewById(R.id.section_header_icon),
                            title = view.findViewById(R.id.section_header_title),
                            count = view.findViewById(R.id.section_header_count)
                        )
                        view.tag = holder
                    }
                    holder.icon.visibility = if (item.isFavorites) View.VISIBLE else View.GONE
                    holder.title.setText(item.titleRes)
                    holder.title.setTextColor(UiKit.primaryColor(this@LauncherActivity))
                    holder.count.text = item.count.toString()
                    val sidePad = UiKit.dpInt(this@LauncherActivity, 4)
                    val topPad = UiKit.dpInt(this@LauncherActivity, if (item.isFavorites) 4 else 12)
                    holder.container.setPaddingRelative(sidePad, topPad, sidePad, 0)
                    return view
                }
                is AdapterItem.GameRow -> {
                    val view: View
                    val holder: RowViewHolder
                    if (convertView != null && convertView.tag is RowViewHolder) {
                        view = convertView
                        holder = view.tag as RowViewHolder
                    } else {
                        view = LayoutInflater.from(this@LauncherActivity)
                            .inflate(R.layout.launcher_item, parent, false)
                        holder = RowViewHolder(
                            card = view.findViewById(R.id.card_container),
                            iconFrame = view.findViewById(R.id.icon_frame),
                            icon = view.findViewById(R.id.icon),
                            title = view.findViewById(R.id.title),
                            favoriteStar = view.findViewById(R.id.favorite_star),
                            badge = view.findViewById(R.id.status_badge),
                            engineBadge = view.findViewById(R.id.engine_badge),
                            translationBadge = view.findViewById(R.id.translation_badge)
                        )
                        view.tag = holder
                    }

                    val game = item.game
                    val entry = game.entry
                    val runningId = cachedRunningGameId
                    val isInstalling = InstallManager.isInstallingForGame(entry.id)
                    val isRunning = game.isInstalled && runningId == entry.id
                    val night = UiKit.isNight(this@LauncherActivity)

                    if (holder.boundAccent != entry.accentColor || holder.boundNight != night) {
                        holder.card.background = UiKit.accentCard(
                            this@LauncherActivity, entry.accentColor, R.dimen.ui_radius_card, clickable = true
                        )
                        holder.boundAccent = entry.accentColor
                    }

                    val iconKey = "game:${entry.id}:${game.isInstalled}:${game.gameRoot?.absolutePath.orEmpty()}"
                    if (holder.boundIconKey != iconKey) {
                        UiKit.bindGameIcon(
                            frame = holder.iconFrame,
                            iconView = holder.icon,
                            entry = entry,
                            gameRoot = game.gameRoot,
                            installed = game.isInstalled,
                            radiusDp = 16f
                        )
                        holder.boundIconKey = iconKey
                    }

                    val titleText = entry.localizedTitle(this@LauncherActivity)
                    if (holder.title.text != titleText) {
                        holder.title.text = titleText
                    }

                    val (statusLabel, statusTone) = when {
                        isInstalling -> getString(R.string.game_status_installing) to UiKit.Tone.INFO
                        isRunning -> getString(R.string.game_status_running) to UiKit.Tone.SUCCESS
                        game.isInstalled -> getString(R.string.game_status_installed) to UiKit.Tone.SUCCESS
                        else -> getString(R.string.game_status_not_installed) to UiKit.Tone.NEUTRAL
                    }
                    if (holder.badge.text != statusLabel) holder.badge.text = statusLabel
                    if (holder.boundChipTone != statusTone || holder.boundNight != night) {
                        UiKit.styleChip(holder.badge, statusTone, dot = true)
                        holder.boundChipTone = statusTone
                    }

                    val effEngine = game.effectiveEngine(this@LauncherActivity)
                    val engLabel = effEngine.displayName
                    val engTone = if (effEngine == ElfEngine.AI6WIN) UiKit.Tone.PRIMARY else UiKit.Tone.INFO
                    if (holder.engineBadge.text != engLabel) holder.engineBadge.text = engLabel
                    if (holder.boundEngineTone != engTone || holder.boundNight != night) {
                        UiKit.styleChip(holder.engineBadge, engTone, dot = false)
                        holder.boundEngineTone = engTone
                    }

                    if (holder.boundTranslation != game.hasChinesePatch || holder.boundNight != night) {
                        if (game.hasChinesePatch) {
                            holder.translationBadge.visibility = View.VISIBLE
                            holder.translationBadge.text = getString(R.string.game_translation_cn)
                            UiKit.styleChip(holder.translationBadge, UiKit.Tone.WARNING, dot = false)
                        } else {
                            holder.translationBadge.visibility = View.GONE
                        }
                        holder.boundTranslation = game.hasChinesePatch
                    }

                    if (holder.boundIsFavorite != item.isFavorite) {
                        holder.favoriteStar.visibility = if (item.isFavorite) View.VISIBLE else View.GONE
                        holder.favoriteStar.contentDescription = if (item.isFavorite) favoriteStarDesc else null
                        holder.boundIsFavorite = item.isFavorite
                    }

                    holder.boundNight = night
                    return view
                }
            }
        }
    }
}
