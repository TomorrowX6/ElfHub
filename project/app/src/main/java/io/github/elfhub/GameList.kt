package io.github.elfhub

import android.content.Context
import android.os.Handler
import android.os.Looper
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.security.MessageDigest
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors

data class InstalledGame(
    val entry: ElfCatalogEntry,
    val gameRoot: File?,
    val detectedEngine: ElfEngine?,
    val hasChinesePatch: Boolean,
    val ai5GameId: String? = null,
    val hasExplicitDetectedEngine: Boolean? = null,
    val isLinked: Boolean = false,
    val linkedEntryPath: String? = null
) {
    val isInstalled: Boolean get() = gameRoot != null && detectedEngine != null

    fun effectiveEngine(context: Context): ElfEngine {
        val override = AppSettings.getGameEngineOverride(context, entry.id)
        ElfEngine.fromId(override)?.let { return it }
        if (gameRoot != null && GameCatalog.findById(entry.id) != null && detectedEngine != entry.engine) {
            if (hasExplicitDetectedEngine != true) {
                return entry.engine
            }
        }
        return detectedEngine ?: entry.engine
    }

    fun effectiveEncoding(context: Context): String {
        val pref = AppSettings.getGameEncodingOverride(context, entry.id)
        if (pref != AppSettings.ENCODING_AUTO) return pref
        return AppSettings.ENCODING_AUTO
    }
}

object GameList {
    class InstallFailureException(val messageRes: Int) : IOException("Install failure ($messageRes)")

    private val NON_ROOT_SUBDIRS = setOf(
        "save", "savedata", "save52", "save53", "save54", "savedatsui3",
        "directx", "directx9c", "htmlhelp", "redist", "__macosx",
        "movie", "bgm", "se", "voice", "rmt", "menu", "ie501", "delenv",
        ".elfhub_backup", ".git", "patch", "crack", "nodvd", "omake", "bonus", "extras", "manual"
    )

    private val GAME_ASSET_EXTENSIONS = setOf(
        "arc", "dat", "mes", "awd", "awf", "bin", "vsd", "gpx", "gp8", "gcc", "g24", "akb"
    )

    internal fun isNonRootSubdir(name: String): Boolean =
        name.lowercase(Locale.ROOT) in NON_ROOT_SUBDIRS

    internal data class RootCandidate(
        val root: File,
        val engine: ElfEngine,
        val hasGameAssets: Boolean,
        val assetBytes: Long,
        val assetCount: Int,
        val hasExplicit: Boolean,
        val snapshot: DirSnapshot
    )

    private val CUSTOM_SLUG_REGEX = Regex("[^a-z0-9]+")
    private val LEGACY_SLUG_REGEX = Regex("[^a-z0-9_]")

    private val catalogIndexMap: Map<String, Int> by lazy {
        val map = HashMap<String, Int>(GameCatalog.entries.size * 2)
        GameCatalog.entries.forEachIndexed { idx, entry ->
            map[entry.id] = idx
        }
        map
    }

    private fun parentIniReferencesSubdir(parentIniFiles: List<File>, subdirLower: String): Boolean {
        val slash1 = "$subdirLower\\"
        val slash2 = "$subdirLower/"
        for (f in parentIniFiles) {
            if (f.length() !in 1L..65_536L) continue
            val text = runCatching { f.readBytes().toString(Charsets.ISO_8859_1).lowercase(Locale.ROOT) }
                .getOrDefault("")
            if (text.contains(slash1) || text.contains(slash2)) {
                return true
            }
        }
        return false
    }

    private fun nestedAssetSubdirFiles(
        parentSnapshot: DirSnapshot,
        hasExplicitParent: Boolean,
        child: File
    ): List<File>? {
        if (!hasExplicitParent) return null
        val childLower = child.name.lowercase(Locale.ROOT)
        if (childLower != "elfimage" && childLower != "data") return null
        val childSnap = DirSnapshot.capture(child) ?: return null
        val assetFiles = childSnap.filesMatching { it.substringAfterLast('.', "") in GAME_ASSET_EXTENSIONS }
        if (assetFiles.isEmpty()) return null
        val parentIniFiles = parentSnapshot.iniFiles
        if (childLower == "elfimage") {
            val parentHasIni = parentIniFiles.any { f ->
                val l = f.name.lowercase(Locale.ROOT)
                l.startsWith("ai6win") || l.startsWith("ai5win") || l.startsWith("ai5eng")
            }
            if (parentHasIni || parentIniReferencesSubdir(parentIniFiles, childLower)) {
                return assetFiles
            }
            return null
        }
        return if (parentIniReferencesSubdir(parentIniFiles, childLower)) assetFiles else null
    }

    private fun scoreRootCandidate(
        snapshot: DirSnapshot,
        engine: ElfEngine,
        nestedSkipOut: MutableSet<File>? = null
    ): RootCandidate {
        val hasExplicit = GameCatalog.hasExplicitEngineFiles(snapshot, engine)
        val assetFiles = snapshot.filesMatching { it.substringAfterLast('.', "") in GAME_ASSET_EXTENSIONS }
        var assetBytes = 0L
        var assetCount = 0
        for (f in assetFiles) {
            assetCount++
            assetBytes += f.length().coerceAtLeast(0L)
        }
        if (hasExplicit) {
            val nestedCandidates = snapshot.subdirsMatching { it == "elfimage" || it == "data" }
            for (sub in nestedCandidates) {
                val subAssetFiles = nestedAssetSubdirFiles(snapshot, hasExplicit, sub) ?: continue
                nestedSkipOut?.add(sub)
                for (f in subAssetFiles) {
                    assetCount++
                    assetBytes += f.length().coerceAtLeast(0L)
                }
            }
        }
        return RootCandidate(
            root = snapshot.dir,
            engine = engine,
            hasGameAssets = assetCount > 0,
            assetBytes = assetBytes,
            assetCount = assetCount,
            hasExplicit = hasExplicit,
            snapshot = snapshot
        )
    }

    private fun collectElfGameRoots(dir: File, maxDepth: Int, out: MutableList<RootCandidate>) {
        val snapshot = DirSnapshot.capture(dir) ?: return
        val detected = GameCatalog.detectEngine(snapshot)
        val nestedAssetDirs: Set<File>?
        if (detected != null) {
            val nested = HashSet<File>()
            val cand = scoreRootCandidate(snapshot, detected, nested)
            out += cand
            // Once an explicit game root with real assets is confirmed at this level
            // (including ELFIMAGE/ or data/ asset subdirs), do not recursively walk
            // unrelated subdirectories such as ie501/, backup folders, or save trees.
            if (cand.hasExplicit && cand.hasGameAssets) return
            nestedAssetDirs = nested
        } else {
            if (maxDepth <= 0) return
            nestedAssetDirs = null
        }
        if (maxDepth <= 0) return
        val children = snapshot.subdirsMatching { lower -> lower !in NON_ROOT_SUBDIRS }
            .filter { child -> nestedAssetDirs == null || child !in nestedAssetDirs }
            .sortedBy { it.name }
        for (child in children) {
            collectElfGameRoots(child, maxDepth - 1, out)
        }
    }

    internal fun findElfGameRootDetailed(dir: File, maxDepth: Int = 3): RootCandidate? {
        if (!dir.isDirectory) return null
        val candidates = ArrayList<RootCandidate>()
        collectElfGameRoots(dir, maxDepth, candidates)
        return candidates.minWithOrNull(
            compareByDescending<RootCandidate> { it.hasGameAssets }
                .thenByDescending { it.assetBytes }
                .thenByDescending { it.hasExplicit }
                .thenByDescending { it.assetCount }
                .thenBy { it.root.path }
        )
    }

    fun findElfGameRoot(dir: File, maxDepth: Int = 3): Pair<File, ElfEngine>? {
        val best = findElfGameRootDetailed(dir, maxDepth) ?: return null
        return best.root to best.engine
    }

    private val legacyMigrationLock = Any()
    private const val LEGACY_MIGRATION_JOURNAL = ".custom_id_migration_journal"

    private fun migrationJournalFile(context: Context): File =
        File(context.applicationContext.filesDir, LEGACY_MIGRATION_JOURNAL)

    private fun writeMigrationJournal(context: Context, legacyId: String, newId: String): Boolean {
        val target = migrationJournalFile(context)
        val dir = target.parentFile ?: return false
        dir.mkdirs()
        val tmp = File(dir, ".${target.name}.${System.nanoTime()}.tmp")
        return try {
            tmp.writeText("$legacyId\n$newId\n", Charsets.UTF_8)
            tmp.renameTo(target) || run {
                target.writeText("$legacyId\n$newId\n", Charsets.UTF_8)
                true
            }
        } catch (_: Throwable) {
            false
        } finally {
            if (tmp.exists()) runCatching { tmp.delete() }
        }
    }

    private fun deleteMigrationJournal(context: Context) {
        runCatching {
            val f = migrationJournalFile(context)
            if (f.exists()) f.delete()
        }
    }

    private fun rollbackSaveDirMove(oldDir: File, newDir: File): Boolean {
        if (!newDir.exists()) return true
        if (!oldDir.exists() && newDir.renameTo(oldDir)) return true
        return AppStorage.moveDirectorySafely(newDir, oldDir)
    }

    private fun rollbackPendingJournalIfNeeded(context: Context) {
        if (ElfRuntimeUtils.isGameProcessRunning(context) || AppStorage.isMigrationInProgress()) return
        val journal = migrationJournalFile(context)
        if (!journal.isFile) return
        val lines = runCatching { journal.readLines(Charsets.UTF_8) }.getOrNull() ?: return
        if (lines.size < 2) {
            deleteMigrationJournal(context)
            return
        }
        val legacyId = lines[0].trim()
        val newId = lines[1].trim()
        if (legacyId.isEmpty() || newId.isEmpty() || legacyId == newId) {
            deleteMigrationJournal(context)
            return
        }
        var allOk = true
        for (saveRoot in AppStorage.saveRoots(context)) {
            val oldDir = File(saveRoot, legacyId)
            val newDir = File(saveRoot, newId)
            if (newDir.isDirectory && hasAnyFileRecursively(newDir)) {
                if (!rollbackSaveDirMove(oldDir, newDir)) {
                    allOk = false
                }
            }
        }
        if (GamepadBridge.hasPerGameOverride(context, newId) && !GamepadBridge.hasPerGameOverride(context, legacyId)) {
            if (!GamepadBridge.migratePerGameProfile(context, newId, legacyId)) {
                allOk = false
            }
        }
        if (AppSettings.hasPerGamePrefs(context, newId)) {
            if (!AppSettings.migratePerGamePrefs(context, newId, legacyId)) {
                allOk = false
            }
        }
        if (allOk) {
            deleteMigrationJournal(context)
        }
    }

    internal fun buildCustomGameId(folderName: String): String {
        val slug = folderName.lowercase(Locale.ROOT)
            .replace(CUSTOM_SLUG_REGEX, "_")
            .trim('_')
            .take(24)
        val digest = MessageDigest.getInstance("SHA-256")
            .digest(folderName.toByteArray(Charsets.UTF_8))
        val hash8 = buildString(8) {
            for (i in 0 until 4) {
                append(String.format(Locale.ROOT, "%02x", digest[i]))
            }
        }
        return if (slug.isNotEmpty()) "custom_${slug}_$hash8" else "custom_$hash8"
    }

    internal fun buildLinkedCustomGameId(folderName: String, canonicalPath: String): String {
        val slug = folderName.lowercase(Locale.ROOT)
            .replace(CUSTOM_SLUG_REGEX, "_")
            .trim('_')
            .take(24)
        val hash8 = LinkedGameStorage.shortPathHash(canonicalPath)
        return if (slug.isNotEmpty()) "custom_${slug}_$hash8" else "custom_$hash8"
    }

    internal fun buildLegacyCustomGameId(folderName: String): String =
        "custom_" + folderName.lowercase(Locale.ROOT).replace(LEGACY_SLUG_REGEX, "_")

    private fun hasAnyFileRecursively(dir: File): Boolean {
        if (!dir.isDirectory) return false
        return dir.walkTopDown().any { it.isFile }
    }

    private fun hasSaveFilesForId(context: Context, gameId: String): Boolean {
        if (gameId.isBlank()) return false
        for (saveRoot in AppStorage.saveRoots(context)) {
            if (hasAnyFileRecursively(File(saveRoot, gameId))) return true
        }
        return false
    }

    private fun hasCustomArtifacts(context: Context, gameId: String): Boolean {
        if (gameId.isBlank()) return false
        return hasSaveFilesForId(context, gameId) ||
            AppSettings.hasPerGamePrefs(context, gameId) ||
            GamepadBridge.hasPerGameOverride(context, gameId)
    }

    private fun migrateLegacyCustomGameArtifacts(context: Context, legacyId: String, newId: String): Boolean {
        if (legacyId == newId) return true
        if (ElfRuntimeUtils.isGameProcessRunning(context) || AppStorage.isMigrationInProgress()) return false
        synchronized(legacyMigrationLock) {
            if (ElfRuntimeUtils.isGameProcessRunning(context) || AppStorage.isMigrationInProgress()) return false
            rollbackPendingJournalIfNeeded(context)
            if (migrationJournalFile(context).isFile) return false
            if (!hasCustomArtifacts(context, legacyId)) return true
            if (hasCustomArtifacts(context, newId)) return false

            // Pre-flight validate all save roots before moving anything so conflicts abort cleanly.
            val plannedSaveMoves = ArrayList<Pair<File, File>>()
            for (saveRoot in AppStorage.saveRoots(context)) {
                val oldDir = File(saveRoot, legacyId)
                if (!oldDir.isDirectory || !hasAnyFileRecursively(oldDir)) continue
                val newDir = File(saveRoot, newId)
                if (newDir.isDirectory && !hasAnyFileRecursively(newDir)) {
                    runCatching { newDir.deleteRecursively() }
                }
                if (newDir.exists()) return false
                plannedSaveMoves.add(oldDir to newDir)
            }

            if (!writeMigrationJournal(context, legacyId, newId)) {
                return false
            }

            val movedSaveDirs = ArrayList<Pair<File, File>>(plannedSaveMoves.size)
            var gamepadMoved = false
            var prefsMoved = false

            fun rollbackAll(): Boolean {
                var clean = true
                if (prefsMoved) {
                    if (!AppSettings.migratePerGamePrefs(context, newId, legacyId)) {
                        clean = false
                    }
                }
                if (gamepadMoved) {
                    if (!GamepadBridge.migratePerGameProfile(context, newId, legacyId)) {
                        clean = false
                    }
                }
                for ((oldDir, newDir) in movedSaveDirs.asReversed()) {
                    if (!rollbackSaveDirMove(oldDir, newDir)) {
                        clean = false
                    }
                }
                return clean
            }

            try {
                for ((oldDir, newDir) in plannedSaveMoves) {
                    val moved = oldDir.renameTo(newDir) || AppStorage.moveDirectorySafely(oldDir, newDir)
                    val oldStillHasFiles = oldDir.isDirectory && hasAnyFileRecursively(oldDir)
                    if (!moved || oldStillHasFiles) {
                        var rollbackClean = rollbackSaveDirMove(oldDir, newDir)
                        if (!rollbackAll()) rollbackClean = false
                        if (rollbackClean) deleteMigrationJournal(context)
                        return false
                    }
                    movedSaveDirs.add(oldDir to newDir)
                }

                val hadLegacyGamepad = GamepadBridge.hasPerGameOverride(context, legacyId)
                if (!GamepadBridge.migratePerGameProfile(context, legacyId, newId)) {
                    if (rollbackAll()) deleteMigrationJournal(context)
                    return false
                }
                gamepadMoved = hadLegacyGamepad

                if (!AppSettings.migratePerGamePrefs(context, legacyId, newId)) {
                    if (rollbackAll()) deleteMigrationJournal(context)
                    return false
                }
                prefsMoved = true

                // Clean up stale cached icon thumbnails keyed by legacyId (re-generated automatically).
                runCatching {
                    val iconPrefix = "${legacyId}_"
                    AppStorage.iconCacheDir(context).listFiles()?.forEach { f ->
                        if (f.isFile && f.name.startsWith(iconPrefix)) {
                            f.delete()
                        }
                    }
                }

                deleteMigrationJournal(context)
                return true
            } catch (_: Throwable) {
                if (rollbackAll()) deleteMigrationJournal(context)
                return false
            }
        }
    }

    private const val SCAN_CACHE_PREFS = "elfhub_scan_cache"
    private const val KEY_SCAN_SNAPSHOT = "snapshot_v1"

    @Volatile
    private var memoryCachedGames: List<InstalledGame>? = null

    @Volatile
    private var lastSavedSnapshotJson: String? = null

    internal fun sortGames(
        context: Context,
        games: List<InstalledGame>,
        sortMode: GameSortMode
    ): List<InstalledGame> = when (sortMode) {
        GameSortMode.NAME -> games.sortedWith(
            compareBy<InstalledGame> { it.entry.localizedTitle(context).lowercase(Locale.ROOT) }
        )
        GameSortMode.RELEASE_DATE -> games.sortedWith(
            compareByDescending<InstalledGame> { it.entry.year }
                .thenBy { catalogIndex(it) }
        )
        GameSortMode.CATALOG -> games.sortedWith(
            compareByDescending<InstalledGame> { it.isInstalled }
                .thenBy { catalogIndex(it) }
        )
    }

    /**
     * Returns an instant first-frame game list from in-memory or SharedPreferences cache
     * (zero filesystem scanning) so [LauncherActivity] never shows a blank screen while
     * [scanAll] refreshes real disk state in the background.
     *
     * Pair.second is `true` when loaded from a prior real scan snapshot, or `false` when
     * falling back to the uncached built-in catalog on first launch.
     */
    fun loadCachedSnapshot(
        context: Context,
        sortMode: GameSortMode = AppSettings.getGameSortMode(context)
    ): Pair<List<InstalledGame>, Boolean> {
        memoryCachedGames?.let { cached ->
            return sortGames(context, cached, sortMode) to true
        }

        val raw = runCatching {
            context.applicationContext
                .getSharedPreferences(SCAN_CACHE_PREFS, Context.MODE_PRIVATE)
                .getString(KEY_SCAN_SNAPSHOT, null)
        }.getOrNull()

        if (!raw.isNullOrBlank()) {
            val parsed = parseSnapshotJson(raw)
            if (parsed != null) {
                lastSavedSnapshotJson = raw
                memoryCachedGames = parsed
                return sortGames(context, parsed, sortMode) to true
            }
        }

        val fallback = GameCatalog.entries.map { entry ->
            InstalledGame(entry = entry, gameRoot = null, detectedEngine = null, hasChinesePatch = false)
        }
        return sortGames(context, fallback, sortMode) to false
    }

    private fun parseSnapshotJson(raw: String): List<InstalledGame>? = runCatching {
        val rootObj = JSONObject(raw)
        val builtInMap = HashMap<String, JSONObject>()
        val builtInArr = rootObj.optJSONArray("b")
        if (builtInArr != null) {
            for (i in 0 until builtInArr.length()) {
                val obj = builtInArr.optJSONObject(i) ?: continue
                val id = obj.optString("id", "")
                if (id.isNotEmpty()) builtInMap[id] = obj
            }
        }

        val builtIn = GameCatalog.entries.map { entry ->
            val obj = builtInMap[entry.id]
            val rootPath = obj?.optString("r", "")?.takeIf { it.isNotEmpty() }
            val eng = obj?.optString("e", "")?.let { ElfEngine.fromId(it) }
            if (rootPath != null && eng != null) {
                InstalledGame(
                    entry = entry,
                    gameRoot = File(rootPath),
                    detectedEngine = eng,
                    hasChinesePatch = obj.optBoolean("c", false),
                    ai5GameId = obj.optString("a", "").takeIf { it.isNotEmpty() },
                    hasExplicitDetectedEngine = if (obj.has("x")) obj.optBoolean("x") else null,
                    isLinked = obj.optBoolean("l", false),
                    linkedEntryPath = obj.optString("lp", "").takeIf { it.isNotEmpty() }
                )
            } else {
                InstalledGame(entry = entry, gameRoot = null, detectedEngine = null, hasChinesePatch = false)
            }
        }

        val customList = ArrayList<InstalledGame>()
        val customArr = rootObj.optJSONArray("u")
        if (customArr != null) {
            for (i in 0 until customArr.length()) {
                val obj = customArr.optJSONObject(i) ?: continue
                val id = obj.optString("id", "")
                val title = obj.optString("t", "")
                val rootPath = obj.optString("r", "")
                val eng = ElfEngine.fromId(obj.optString("e", "")) ?: continue
                if (id.isEmpty() || rootPath.isEmpty()) continue
                val customEntry = ElfCatalogEntry(
                    id = id,
                    titleJa = title.ifEmpty { id },
                    titleZh = title.ifEmpty { id },
                    titleEn = title.ifEmpty { id },
                    year = 0,
                    engine = eng,
                    accentColor = if (eng == ElfEngine.AI6WIN) 0xFFD84374.toInt() else 0xFF00897B.toInt()
                )
                customList += InstalledGame(
                    entry = customEntry,
                    gameRoot = File(rootPath),
                    detectedEngine = eng,
                    hasChinesePatch = obj.optBoolean("c", false),
                    ai5GameId = obj.optString("a", "").takeIf { it.isNotEmpty() },
                    hasExplicitDetectedEngine = if (obj.has("x")) obj.optBoolean("x") else null,
                    isLinked = obj.optBoolean("l", false),
                    linkedEntryPath = obj.optString("lp", "").takeIf { it.isNotEmpty() }
                )
            }
        }

        builtIn + customList
    }.getOrNull()

    private fun saveCachedSnapshot(context: Context, games: List<InstalledGame>) {
        memoryCachedGames = games
        runCatching {
            val builtInArr = JSONArray()
            val customArr = JSONArray()
            for (g in games) {
                val root = g.gameRoot ?: continue
                val eng = g.detectedEngine ?: continue
                if (GameCatalog.findById(g.entry.id) != null) {
                    builtInArr.put(JSONObject().apply {
                        put("id", g.entry.id)
                        put("r", root.absolutePath)
                        put("e", eng.id)
                        if (g.hasChinesePatch) put("c", true)
                        if (!g.ai5GameId.isNullOrEmpty()) put("a", g.ai5GameId)
                        g.hasExplicitDetectedEngine?.let { put("x", it) }
                        if (g.isLinked) put("l", true)
                        if (!g.linkedEntryPath.isNullOrEmpty()) put("lp", g.linkedEntryPath)
                    })
                } else {
                    customArr.put(JSONObject().apply {
                        put("id", g.entry.id)
                        put("t", g.entry.titleJa)
                        put("r", root.absolutePath)
                        put("e", eng.id)
                        if (g.hasChinesePatch) put("c", true)
                        if (!g.ai5GameId.isNullOrEmpty()) put("a", g.ai5GameId)
                        g.hasExplicitDetectedEngine?.let { put("x", it) }
                        if (g.isLinked) put("l", true)
                        if (!g.linkedEntryPath.isNullOrEmpty()) put("lp", g.linkedEntryPath)
                    })
                }
            }
            val encoded = JSONObject().apply {
                put("b", builtInArr)
                if (customArr.length() > 0) put("u", customArr)
            }.toString()
            if (encoded != lastSavedSnapshotJson) {
                lastSavedSnapshotJson = encoded
                context.applicationContext
                    .getSharedPreferences(SCAN_CACHE_PREFS, Context.MODE_PRIVATE)
                    .edit()
                    .putString(KEY_SCAN_SNAPSHOT, encoded)
                    .apply()
            }
        }
    }

    private fun resolveAi5IdIfNeeded(
        context: Context,
        gameId: String,
        root: File?,
        detectedEngine: ElfEngine?,
        entryEngine: ElfEngine,
        knownEntry: ElfCatalogEntry? = null,
        snapshot: DirSnapshot? = null,
        hasExplicitDetectedEngine: Boolean? = null
    ): String? {
        if (root == null) return null
        val override = ElfEngine.fromId(AppSettings.getGameEngineOverride(context, gameId))
        val effective = override ?: if (knownEntry != null && detectedEngine != entryEngine && hasExplicitDetectedEngine != true) {
            entryEngine
        } else {
            detectedEngine ?: entryEngine
        }
        if (effective != ElfEngine.AI5WIN) return null
        val encoding = AppSettings.getGameEncodingOverride(context, gameId)
        return if (snapshot != null) {
            GameCatalog.detectAi5GameId(snapshot, knownEntry, alreadyResolved = true, encoding = encoding)
        } else {
            GameCatalog.detectAi5GameId(root, knownEntry, encoding)
        }
    }

    private data class ScannedCustomCandidate(
        val folderName: String,
        val root: File,
        val detectedEngine: ElfEngine,
        val hasExplicit: Boolean,
        val snapshot: DirSnapshot,
        val newId: String,
        val legacyId: String
    )

    fun invalidateScanCache(context: Context) {
        memoryCachedGames = null
        lastSavedSnapshotJson = null
        runCatching {
            context.applicationContext
                .getSharedPreferences(SCAN_CACHE_PREFS, Context.MODE_PRIVATE)
                .edit()
                .remove(KEY_SCAN_SNAPSHOT)
                .apply()
        }
    }

    private val linkExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "ElfHubLinkDir").apply { isDaemon = true }
    }

    fun linkDirectoryAsync(
        context: Context,
        dir: File,
        targetGameId: String? = null,
        onComplete: (LinkApplyResult) -> Unit
    ) {
        val appCtx = context.applicationContext
        linkExecutor.execute {
            val result = try {
                LinkedGameStorage.linkDirectory(appCtx, dir, targetGameId)
            } catch (_: Throwable) {
                LinkApplyResult(emptyList(), libraryAdded = false, alreadyLinked = false, error = LinkError.NOT_READABLE)
            }
            if (result.error == null) {
                invalidateScanCache(appCtx)
            }
            deleteMainHandler.post { onComplete(result) }
        }
    }

    fun removeLinkedEntryAsync(
        context: Context,
        path: String,
        type: LinkedEntryType? = null,
        onComplete: (Boolean) -> Unit
    ) {
        val appCtx = context.applicationContext
        linkExecutor.execute {
            val removed = runCatching { LinkedGameStorage.removeEntry(appCtx, path, type) }.getOrDefault(false)
            if (removed) {
                invalidateScanCache(appCtx)
            }
            deleteMainHandler.post { onComplete(removed) }
        }
    }

    private fun matchLinkedCatalogEntry(lg: LinkedGameStorage.ResolvedLinkedGame): ElfCatalogEntry? {
        lg.explicitTargetGameId?.let { id ->
            GameCatalog.findById(id)?.let { return it }
        }
        GameCatalog.findById(lg.entryDir.name)?.let { return it }
        val hints = collectAncestorFolderHints(lg.entryDir, lg.candidate.root)
        return GameCatalog.matchDirectory(
            lg.candidate.snapshot,
            hints,
            detectedEngine = lg.candidate.engine,
            alreadyResolved = true
        ) ?: if (lg.entryDir != lg.candidate.root) {
            GameCatalog.matchDirectory(lg.entryDir)
        } else null
    }

    fun scanAll(
        context: Context,
        sortMode: GameSortMode = AppSettings.getGameSortMode(context)
    ): List<InstalledGame> {
        val detectedById = mutableMapOf<String, RootCandidate>()
        val linkedById = mutableMapOf<String, LinkedGameStorage.ResolvedLinkedGame>()
        val customCandidates = mutableListOf<ScannedCustomCandidate>()
        val linkedCustomEntries = mutableListOf<InstalledGame>()
        val seenNewCustomIds = HashSet<String>()

        for (gamesDir in AppStorage.gameRoots(context)) {
            val folders = gamesDir.listFiles()
                ?.filter { it.isDirectory && !it.name.startsWith(".") }
                ?.sortedWith(compareByDescending<File> { ElfRuntimeUtils.isBuiltInGameId(it.name) }.thenBy { it.name })
                ?: continue
            for (folder in folders) {
                val found = findElfGameRootDetailed(folder, maxDepth = 3) ?: continue
                val root = found.root
                val detectedEngine = found.engine
                val catalogMatch = GameCatalog.findById(folder.name)
                    ?: run {
                        val ancestorHints = collectAncestorFolderHints(folder, root)
                        GameCatalog.matchDirectory(found.snapshot, ancestorHints, detectedEngine = detectedEngine, alreadyResolved = true)
                            ?: if (folder != root) GameCatalog.matchDirectory(folder) else null
                    }
                if (catalogMatch != null) {
                    detectedById.putIfAbsent(catalogMatch.id, found)
                } else {
                    val newId = buildCustomGameId(folder.name)
                    if (seenNewCustomIds.add(newId)) {
                        customCandidates += ScannedCustomCandidate(
                            folderName = folder.name,
                            root = root,
                            detectedEngine = detectedEngine,
                            hasExplicit = found.hasExplicit,
                            snapshot = found.snapshot,
                            newId = newId,
                            legacyId = buildLegacyCustomGameId(folder.name)
                        )
                    }
                }
            }
        }

        val resolvedLinked = LinkedGameStorage.resolveLinkedGames(context)
        for (lg in resolvedLinked) {
            val catalogMatch = matchLinkedCatalogEntry(lg)
            if (catalogMatch != null) {
                if (catalogMatch.id !in detectedById) {
                    linkedById.putIfAbsent(catalogMatch.id, lg)
                }
            } else {
                val normEntry = LinkedGameStorage.normalizePath(lg.entryDir)
                val linkedId = buildLinkedCustomGameId(lg.entryDir.name, normEntry)
                if (seenNewCustomIds.add(linkedId)) {
                    val customEntry = ElfCatalogEntry(
                        id = linkedId,
                        titleJa = lg.entryDir.name,
                        titleZh = lg.entryDir.name,
                        titleEn = lg.entryDir.name,
                        year = 0,
                        engine = lg.candidate.engine,
                        accentColor = if (lg.candidate.engine == ElfEngine.AI6WIN) 0xFFD84374.toInt() else 0xFF00897B.toInt()
                    )
                    val hasCn = GameCatalog.hasChinesePatch(lg.candidate.snapshot, alreadyResolved = true)
                    val ai5Id = resolveAi5IdIfNeeded(
                        context, linkedId, lg.candidate.root, lg.candidate.engine,
                        lg.candidate.engine, null, lg.candidate.snapshot, lg.candidate.hasExplicit
                    )
                    linkedCustomEntries += InstalledGame(
                        entry = customEntry,
                        gameRoot = lg.candidate.root,
                        detectedEngine = lg.candidate.engine,
                        hasChinesePatch = hasCn,
                        ai5GameId = ai5Id,
                        hasExplicitDetectedEngine = lg.candidate.hasExplicit,
                        isLinked = true,
                        linkedEntryPath = lg.entryDir.path
                    )
                }
            }
        }

        val legacyIdCounts = HashMap<String, Int>()
        for (cand in customCandidates) {
            legacyIdCounts[cand.legacyId] = (legacyIdCounts[cand.legacyId] ?: 0) + 1
        }

        val customEntries = mutableListOf<InstalledGame>()
        val seenEffectiveCustomIds = HashSet<String>()
        synchronized(legacyMigrationLock) {
            rollbackPendingJournalIfNeeded(context)
        }
        for (cand in customCandidates) {
            val effectiveId = if (
                cand.legacyId != cand.newId &&
                legacyIdCounts[cand.legacyId] == 1 &&
                hasCustomArtifacts(context, cand.legacyId) &&
                !hasCustomArtifacts(context, cand.newId)
            ) {
                if (migrateLegacyCustomGameArtifacts(context, cand.legacyId, cand.newId)) {
                    cand.newId
                } else {
                    cand.legacyId
                }
            } else {
                cand.newId
            }
            if (seenEffectiveCustomIds.add(effectiveId)) {
                val customEntry = ElfCatalogEntry(
                    id = effectiveId,
                    titleJa = cand.folderName,
                    titleZh = cand.folderName,
                    titleEn = cand.folderName,
                    year = 0,
                    engine = cand.detectedEngine,
                    accentColor = if (cand.detectedEngine == ElfEngine.AI6WIN) 0xFFD84374.toInt() else 0xFF00897B.toInt()
                )
                val hasCn = GameCatalog.hasChinesePatch(cand.snapshot, alreadyResolved = true)
                val ai5Id = resolveAi5IdIfNeeded(context, effectiveId, cand.root, cand.detectedEngine, cand.detectedEngine, null, cand.snapshot, cand.hasExplicit)
                customEntries += InstalledGame(customEntry, cand.root, cand.detectedEngine, hasCn, ai5Id, cand.hasExplicit)
            }
        }
        for (linkedCustom in linkedCustomEntries) {
            if (seenEffectiveCustomIds.add(linkedCustom.entry.id)) {
                customEntries += linkedCustom
            }
        }

        val builtIn = GameCatalog.entries.map { entry ->
            val found = detectedById[entry.id]
            if (found != null) {
                val root = found.root
                val eng = found.engine
                val hasCn = GameCatalog.hasChinesePatch(found.snapshot, alreadyResolved = true)
                val ai5Id = resolveAi5IdIfNeeded(context, entry.id, root, eng, entry.engine, entry, found.snapshot, found.hasExplicit)
                InstalledGame(
                    entry = entry,
                    gameRoot = root,
                    detectedEngine = eng,
                    hasChinesePatch = hasCn,
                    ai5GameId = ai5Id,
                    hasExplicitDetectedEngine = found.hasExplicit
                )
            } else {
                val lg = linkedById[entry.id]
                val cand = lg?.candidate
                val root = cand?.root
                val eng = cand?.engine
                val hasCn = cand?.snapshot?.let { GameCatalog.hasChinesePatch(it, alreadyResolved = true) } ?: false
                val ai5Id = resolveAi5IdIfNeeded(context, entry.id, root, eng, entry.engine, entry, cand?.snapshot, cand?.hasExplicit)
                InstalledGame(
                    entry = entry,
                    gameRoot = root,
                    detectedEngine = eng,
                    hasChinesePatch = hasCn,
                    ai5GameId = ai5Id,
                    hasExplicitDetectedEngine = cand?.hasExplicit,
                    isLinked = lg != null,
                    linkedEntryPath = lg?.entryDir?.path
                )
            }
        }

        val all = builtIn + customEntries
        saveCachedSnapshot(context, all)
        return sortGames(context, all, sortMode)
    }

    internal fun collectAncestorFolderHints(outerFolder: File, resolvedRoot: File): List<String> {
        val hints = ArrayList<String>()
        var cur: File? = resolvedRoot.parentFile
        val outerPath = runCatching { outerFolder.canonicalPath }.getOrDefault(outerFolder.absolutePath)
        val rootName = resolvedRoot.name
        var steps = 0
        while (cur != null && steps < 6) {
            val node = cur
            val curPath = runCatching { node.canonicalPath }.getOrDefault(node.absolutePath)
            if (node.name.isNotBlank() && !node.name.equals(rootName, ignoreCase = true)) {
                hints += node.name
            }
            if (curPath == outerPath) break
            cur = node.parentFile
            steps++
        }
        if (outerFolder.name.isNotBlank() &&
            !outerFolder.name.equals(rootName, ignoreCase = true) &&
            hints.none { it.equals(outerFolder.name, ignoreCase = true) }
        ) {
            hints += outerFolder.name
        }
        return hints
    }

    private fun catalogIndex(game: InstalledGame): Int =
        catalogIndexMap[game.entry.id] ?: 999

    fun findInstalledById(context: Context, id: String): InstalledGame? {
        if (id.isBlank()) return null
        val builtInEntry = GameCatalog.findById(id)
        if (builtInEntry != null) {
            for (gamesDir in AppStorage.gameRoots(context)) {
                val exactDir = File(gamesDir, id)
                if (exactDir.isDirectory) {
                    val found = findElfGameRootDetailed(exactDir, maxDepth = 3)
                    if (found != null) {
                        val root = found.root
                        val eng = found.engine
                        val ai5Id = resolveAi5IdIfNeeded(context, id, root, eng, builtInEntry.engine, builtInEntry, found.snapshot, found.hasExplicit)
                        val hasCn = GameCatalog.hasChinesePatch(found.snapshot, alreadyResolved = true)
                        return InstalledGame(builtInEntry, root, eng, hasCn, ai5Id, found.hasExplicit)
                    }
                }
                val others = gamesDir.listFiles()
                    ?.filter {
                        it.isDirectory &&
                            !it.name.startsWith(".") &&
                            it.name != id &&
                            !ElfRuntimeUtils.isBuiltInGameId(it.name)
                    }
                    ?.sortedBy { it.name }
                    ?: continue
                for (folder in others) {
                    val found = findElfGameRootDetailed(folder, maxDepth = 3) ?: continue
                    val root = found.root
                    val eng = found.engine
                    val ancestorHints = collectAncestorFolderHints(folder, root)
                    val matched = GameCatalog.matchDirectory(found.snapshot, ancestorHints, detectedEngine = eng, alreadyResolved = true)
                        ?: if (folder != root) GameCatalog.matchDirectory(folder) else null
                    if (matched?.id == id) {
                        val ai5Id = resolveAi5IdIfNeeded(context, id, root, eng, builtInEntry.engine, builtInEntry, found.snapshot, found.hasExplicit)
                        val hasCn = GameCatalog.hasChinesePatch(found.snapshot, alreadyResolved = true)
                        return InstalledGame(builtInEntry, root, eng, hasCn, ai5Id, found.hasExplicit)
                    }
                }
            }
            for (lg in LinkedGameStorage.resolveLinkedGames(context)) {
                val matched = matchLinkedCatalogEntry(lg)
                if (matched?.id == id) {
                    val cand = lg.candidate
                    val ai5Id = resolveAi5IdIfNeeded(context, id, cand.root, cand.engine, builtInEntry.engine, builtInEntry, cand.snapshot, cand.hasExplicit)
                    val hasCn = GameCatalog.hasChinesePatch(cand.snapshot, alreadyResolved = true)
                    return InstalledGame(
                        entry = builtInEntry,
                        gameRoot = cand.root,
                        detectedEngine = cand.engine,
                        hasChinesePatch = hasCn,
                        ai5GameId = ai5Id,
                        hasExplicitDetectedEngine = cand.hasExplicit,
                        isLinked = true,
                        linkedEntryPath = lg.entryDir.path
                    )
                }
            }
            return InstalledGame(builtInEntry, null, null, false)
        }
        val scanned = scanAll(context, GameSortMode.CATALOG)
        scanned.firstOrNull { it.entry.id == id }?.let { return it }
        if (id.startsWith("custom_")) {
            val legacyMatches = scanned.filter { g ->
                g.entry.id.startsWith("custom_") && buildLegacyCustomGameId(g.entry.titleJa) == id
            }
            if (legacyMatches.size == 1) return legacyMatches[0]
        }
        return null
    }

    private val deletingGameIds: ConcurrentHashMap.KeySetView<String, Boolean> = ConcurrentHashMap.newKeySet()
    private val deleteExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "ElfHubGameDelete").apply { isDaemon = true }
    }
    private val deleteMainHandler = Handler(Looper.getMainLooper())

    fun isDeletingGame(gameId: String): Boolean =
        gameId.isNotBlank() && deletingGameIds.contains(gameId)

    fun startDeleteGame(
        context: Context,
        game: InstalledGame,
        onComplete: (Boolean) -> Unit
    ): Boolean {
        val id = game.entry.id
        if (id.isBlank() || !deletingGameIds.add(id)) return false
        val appCtx = context.applicationContext
        try {
            deleteExecutor.execute {
                val ok = try {
                    deleteGame(appCtx, game)
                } catch (_: Throwable) {
                    false
                } finally {
                    deletingGameIds.remove(id)
                }
                deleteMainHandler.post { onComplete(ok) }
            }
            return true
        } catch (_: Throwable) {
            deletingGameIds.remove(id)
            return false
        }
    }

    private fun removeGameFromScanCache(context: Context, gameId: String) {
        val current = memoryCachedGames ?: run {
            val raw = runCatching {
                context.applicationContext
                    .getSharedPreferences(SCAN_CACHE_PREFS, Context.MODE_PRIVATE)
                    .getString(KEY_SCAN_SNAPSHOT, null)
            }.getOrNull()
            if (!raw.isNullOrBlank()) parseSnapshotJson(raw) else null
        } ?: return
        val updated = current.mapNotNull { item ->
            if (item.entry.id != gameId) {
                item
            } else if (GameCatalog.findById(item.entry.id) != null) {
                InstalledGame(item.entry, null, null, false)
            } else {
                null
            }
        }
        saveCachedSnapshot(context, updated)
    }

    fun deleteGame(context: Context, game: InstalledGame): Boolean {
        val root = game.gameRoot ?: return false
        // Safety invariant: NEVER delete user-owned externally linked directories on disk.
        if (game.isLinked || LinkedGameStorage.isLinkedPath(context, root)) {
            val target = game.linkedEntryPath?.let { File(it) } ?: root
            val unlinked = LinkedGameStorage.unlinkGamePath(context, target) ||
                (target != root && LinkedGameStorage.unlinkGamePath(context, root))
            if (unlinked) {
                removeGameFromScanCache(context, game.entry.id)
            }
            return unlinked
        }
        var deleted = false
        for (gamesDir in AppStorage.gameRoots(context)) {
            val canonGames = runCatching { gamesDir.canonicalFile }.getOrNull() ?: continue
            var target = runCatching { root.canonicalFile }.getOrNull() ?: root
            while (target.parentFile != null && target.parentFile != canonGames) {
                target = target.parentFile!!
            }
            if (target.parentFile == canonGames) {
                deleted = AppStorage.trashDirectoryAsync(target)
                break
            }
        }
        if (!deleted && root.exists() && LinkedGameStorage.isInsideManagedRoots(context, root)) {
            deleted = AppStorage.trashDirectoryAsync(root)
        }
        if (deleted) {
            removeGameFromScanCache(context, game.entry.id)
        }
        return deleted
    }
}
