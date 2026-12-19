package io.github.elfhub

import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.os.storage.StorageManager
import android.os.storage.StorageVolume
import android.provider.DocumentsContract
import android.util.Log
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.security.MessageDigest
import java.util.Locale
import java.util.concurrent.atomic.AtomicLong

enum class LinkedEntryType(val wire: String) {
    GAME("game"),
    LIBRARY("library");

    companion object {
        fun fromWire(value: String?): LinkedEntryType =
            if (value.equals(LIBRARY.wire, ignoreCase = true)) LIBRARY else GAME
    }
}

data class LinkedPathEntry(
    val path: String,
    val type: LinkedEntryType,
    val addedAtMs: Long = 0L
)

data class MountedStorageRoot(
    val label: String,
    val root: File,
    val isRemovable: Boolean,
    val uuid: String?
)

enum class LinkError {
    NOT_FOUND,
    NOT_READABLE,
    ALREADY_MANAGED,
    WRONG_GAME,
    NO_GAME_FOUND
}

sealed class LinkInspectResult {
    data class SingleGame(val gameDir: File) : LinkInspectResult()
    data class LibraryFolder(val libraryDir: File, val detectedGames: List<File>) : LinkInspectResult()
    data class ScopedMultipleGames(val matchedGames: List<File>) : LinkInspectResult()
    data class Failure(val reason: LinkError) : LinkInspectResult()
}

data class LinkApplyResult(
    val addedGames: List<File>,
    val libraryAdded: Boolean,
    val alreadyLinked: Boolean,
    val error: LinkError? = null
)

/**
 * Manages externally linked game directories and game library folders (including removable
 * TF / microSD cards and USB storage) so games can be loaded and launched directly from their
 * existing paths without copying files into ElfHub's managed storage.
 *
 * Safety invariant: linked directories are owned by the user. ElfHub must NEVER delete them
 * when unlinking and must never write metadata/cache files (`.nomedia`, temp files, saves)
 * into linked directories during discovery or launch.
 */
object LinkedGameStorage {
    private const val TAG = "LinkedGameStorage"
    private const val PREFS_NAME = "elfhub_linked_games"
    private const val KEY_ENTRIES = "entries_json"
    private const val KEY_EXCLUDED = "excluded_paths_json"
    private const val KEY_TARGET_OVERRIDES = "target_overrides_json"

    private val GENERIC_WRAPPER_NAMES = setOf(
        "elfimage", "data", "game", "files", "app", "bin", "install", "disc1", "cd1"
    )

    private val prefsLock = Any()
    private val linkedStateGeneration = AtomicLong(0L)

    private fun prefs(context: Context) =
        context.applicationContext.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    internal fun stateGeneration(): Long = linkedStateGeneration.get()

    @JvmStatic
    fun normalizePath(file: File): String {
        val raw = try {
            file.canonicalPath
        } catch (_: IOException) {
            file.absolutePath
        }
        return normalizePathString(raw)
    }

    @JvmStatic
    fun normalizePathString(raw: String): String {
        val trimmed = raw.trim()
        if (trimmed.length <= 1) return trimmed
        return trimmed.trimEnd('/', '\\')
    }

    internal fun shortPathHash(normalizedPath: String): String {
        val digest = MessageDigest.getInstance("SHA-256")
            .digest(normalizedPath.toByteArray(Charsets.UTF_8))
        val sb = StringBuilder(8)
        for (i in 0 until 4) {
            sb.append(String.format(Locale.US, "%02x", digest[i]))
        }
        return sb.toString()
    }

    @JvmStatic
    fun isDetectedGameDir(dir: File): Boolean {
        if (!dir.isDirectory) return false
        return GameList.findElfGameRootDetailed(dir, maxDepth = 0) != null
    }

    @JvmStatic
    @JvmOverloads
    fun isInsideManagedRoots(
        context: Context,
        dir: File,
        managedRoots: List<File> = AppStorage.gameRoots(context)
    ): Boolean {
        val target = normalizePath(dir)
        if (target.isEmpty()) return false
        for (root in managedRoots) {
            val rootPath = normalizePath(root)
            if (rootPath.isEmpty()) continue
            if (target == rootPath || target.startsWith(rootPath + File.separator)) {
                return true
            }
        }
        return false
    }

    /**
     * Returns `true` if [dir] is equal to or inside any externally linked game or library entry.
     * Used as a defense-in-depth guard so destructive operations never delete user-owned folders.
     */
    @JvmStatic
    fun isLinkedPath(context: Context, dir: File): Boolean {
        val target = normalizePath(dir)
        if (target.isEmpty()) return false
        val entries = getEntries(context)
        for (entry in entries) {
            val ep = entry.path
            if (ep.isEmpty()) continue
            if (target == ep || target.startsWith(ep + File.separator)) {
                return true
            }
            if (entry.type == LinkedEntryType.LIBRARY && libraryContainsCanonicalChild(File(ep), target)) {
                return true
            }
        }
        return false
    }

    @JvmStatic
    fun isChildOf(child: File, parent: File): Boolean {
        val childPath = normalizePath(child)
        val parentPath = normalizePath(parent)
        if (parentPath.isEmpty()) return false
        return childPath.startsWith(parentPath + File.separator)
    }

    @JvmStatic
    fun getEntries(context: Context): List<LinkedPathEntry> = synchronized(prefsLock) {
        readEntriesLocked(context)
    }

    private fun readEntriesLocked(context: Context): MutableList<LinkedPathEntry> {
        val raw = prefs(context).getString(KEY_ENTRIES, null) ?: return mutableListOf()
        val out = mutableListOf<LinkedPathEntry>()
        try {
            val arr = JSONArray(raw)
            val seen = HashSet<String>()
            for (i in 0 until arr.length()) {
                val obj = arr.optJSONObject(i) ?: continue
                val path = normalizePathString(obj.optString("path", ""))
                if (path.isEmpty() || !path.startsWith("/")) continue
                val type = LinkedEntryType.fromWire(obj.optString("type", LinkedEntryType.GAME.wire))
                val key = "${type.wire}:$path"
                if (seen.add(key)) {
                    out.add(
                        LinkedPathEntry(
                            path = path,
                            type = type,
                            addedAtMs = obj.optLong("addedAt", 0L)
                        )
                    )
                }
            }
        } catch (t: Throwable) {
            Log.w(TAG, "Failed to parse linked game entries", t)
        }
        return out
    }

    private fun writeEntriesLocked(context: Context, entries: List<LinkedPathEntry>) {
        val arr = JSONArray()
        for (e in entries) {
            arr.put(
                JSONObject()
                    .put("path", e.path)
                    .put("type", e.type.wire)
                    .put("addedAt", e.addedAtMs)
            )
        }
        prefs(context).edit().putString(KEY_ENTRIES, arr.toString()).apply()
        linkedStateGeneration.incrementAndGet()
    }

    @JvmStatic
    fun getExcludedPaths(context: Context): Set<String> = synchronized(prefsLock) {
        readExcludedLocked(context)
    }

    private fun readExcludedLocked(context: Context): LinkedHashSet<String> {
        val raw = prefs(context).getString(KEY_EXCLUDED, null) ?: return LinkedHashSet()
        val out = LinkedHashSet<String>()
        try {
            val arr = JSONArray(raw)
            for (i in 0 until arr.length()) {
                val p = normalizePathString(arr.optString(i, ""))
                if (p.isNotEmpty()) out.add(p)
            }
        } catch (t: Throwable) {
            Log.w(TAG, "Failed to parse excluded linked paths", t)
        }
        return out
    }

    private fun writeExcludedLocked(context: Context, excluded: Set<String>) {
        val arr = JSONArray()
        for (p in excluded) {
            arr.put(p)
        }
        prefs(context).edit().putString(KEY_EXCLUDED, arr.toString()).apply()
        linkedStateGeneration.incrementAndGet()
    }

    private fun readTargetOverridesLocked(context: Context): LinkedHashMap<String, String> {
        val raw = prefs(context).getString(KEY_TARGET_OVERRIDES, null) ?: return LinkedHashMap()
        val out = LinkedHashMap<String, String>()
        try {
            val obj = JSONObject(raw)
            val keys = obj.keys()
            while (keys.hasNext()) {
                val k = normalizePathString(keys.next())
                val v = obj.optString(k, "").trim()
                if (k.isNotEmpty() && v.isNotEmpty()) {
                    out[k] = v
                }
            }
        } catch (t: Throwable) {
            Log.w(TAG, "Failed to parse linked target overrides", t)
        }
        return out
    }

    private fun writeTargetOverridesLocked(context: Context, map: Map<String, String>) {
        val obj = JSONObject()
        for ((k, v) in map) {
            obj.put(k, v)
        }
        prefs(context).edit().putString(KEY_TARGET_OVERRIDES, obj.toString()).apply()
        linkedStateGeneration.incrementAndGet()
    }

    @JvmStatic
    fun clearAllForTest(context: Context) {
        synchronized(prefsLock) {
            prefs(context).edit().clear().apply()
            linkedStateGeneration.incrementAndGet()
        }
    }

    private fun libraryContainsCanonicalChild(libraryDir: File, canonicalChildPath: String): Boolean {
        val libNorm = normalizePath(libraryDir)
        if (libNorm.isEmpty()) return false
        val directParent = File(canonicalChildPath).parentFile?.let { normalizePath(it) }
        if (directParent == libNorm) return true
        if (!libraryDir.isDirectory) return false
        val children = libraryDir.listFiles() ?: return false
        return children.any { child ->
            if (child.name.startsWith(".") || !child.isDirectory) return@any false
            val childNorm = normalizePath(child)
            childNorm == canonicalChildPath || canonicalChildPath.startsWith(childNorm + File.separator)
        }
    }

    @JvmStatic
    @JvmOverloads
    fun addGameEntry(
        context: Context,
        gameDir: File,
        explicitTargetGameId: String? = null
    ): Boolean = synchronized(prefsLock) {
        val norm = normalizePath(gameDir)
        if (norm.isEmpty()) return@synchronized false
        val entries = readEntriesLocked(context)
        val excluded = readExcludedLocked(context)
        val unexcluded = excluded.remove(norm)
        if (unexcluded) {
            writeExcludedLocked(context, excluded)
        }
        var targetUpdated = false
        if (!explicitTargetGameId.isNullOrBlank() && ElfRuntimeUtils.isBuiltInGameId(explicitTargetGameId)) {
            val overrides = readTargetOverridesLocked(context)
            if (overrides[norm] != explicitTargetGameId) {
                overrides[norm] = explicitTargetGameId
                writeTargetOverridesLocked(context, overrides)
                targetUpdated = true
            }
        }
        val alreadyDirect = entries.any { it.type == LinkedEntryType.GAME && it.path == norm }
        val coveredByLibrary = entries.any {
            it.type == LinkedEntryType.LIBRARY && libraryContainsCanonicalChild(File(it.path), norm)
        }
        if (alreadyDirect) {
            if (targetUpdated) {
                // Bump timestamp so this explicit target link takes precedence over stale links.
                val updated = entries.map { e ->
                    if (e.type == LinkedEntryType.GAME && e.path == norm) {
                        e.copy(addedAtMs = System.currentTimeMillis())
                    } else e
                }
                writeEntriesLocked(context, updated)
                return@synchronized true
            }
            return@synchronized false
        }
        if (coveredByLibrary && !unexcluded) {
            return@synchronized targetUpdated
        }
        if (!coveredByLibrary) {
            entries.add(LinkedPathEntry(norm, LinkedEntryType.GAME, System.currentTimeMillis()))
            writeEntriesLocked(context, entries)
        }
        true
    }

    @JvmStatic
    fun addLibraryEntry(context: Context, libraryDir: File): Boolean = synchronized(prefsLock) {
        val norm = normalizePath(libraryDir)
        if (norm.isEmpty()) return@synchronized false
        val canonicalLib = File(norm)
        val entries = readEntriesLocked(context)
        val excluded = readExcludedLocked(context)
        val clearedExcluded = excluded.removeAll { libraryContainsCanonicalChild(canonicalLib, it) }
        if (clearedExcluded) {
            writeExcludedLocked(context, excluded)
        }
        val alreadyExists = entries.any { it.type == LinkedEntryType.LIBRARY && it.path == norm }
        if (alreadyExists) {
            return@synchronized clearedExcluded
        }
        // Drop redundant single-game links that are children (direct or symlinked) of this library folder.
        entries.removeAll { entry ->
            entry.type == LinkedEntryType.GAME && libraryContainsCanonicalChild(canonicalLib, entry.path)
        }
        entries.add(LinkedPathEntry(norm, LinkedEntryType.LIBRARY, System.currentTimeMillis()))
        writeEntriesLocked(context, entries)
        true
    }

    @JvmStatic
    fun removeEntry(context: Context, path: String, type: LinkedEntryType? = null): Boolean = synchronized(prefsLock) {
        val norm = normalizePathString(path)
        val entries = readEntriesLocked(context)
        val removedEntries = entries.filter { it.path == norm && (type == null || it.type == type) }
        if (removedEntries.isEmpty()) return@synchronized false
        entries.removeAll(removedEntries)
        writeEntriesLocked(context, entries)

        val overrides = readTargetOverridesLocked(context)
        val prefix = norm + File.separator
        if (overrides.keys.removeAll { it == norm || it.startsWith(prefix) }) {
            writeTargetOverridesLocked(context, overrides)
        }

        if (removedEntries.any { it.type == LinkedEntryType.LIBRARY }) {
            val excluded = readExcludedLocked(context)
            val libDir = File(norm)
            if (excluded.removeAll { it.startsWith(prefix) || libraryContainsCanonicalChild(libDir, it) }) {
                writeExcludedLocked(context, excluded)
            }
        }
        true
    }

    /**
     * Unlinks a specific game directory from ElfHub WITHOUT deleting any files on disk.
     * If the game was linked directly, removes that entry. If it came from a linked library
     * folder (including via a symlinked child), adds its canonical path to the library exclusion
     * list so sibling games remain linked.
     */
    @JvmStatic
    fun unlinkGamePath(context: Context, gameDir: File): Boolean = synchronized(prefsLock) {
        val norm = normalizePath(gameDir)
        if (norm.isEmpty()) return@synchronized false
        val entries = readEntriesLocked(context)
        var changed = entries.removeAll {
            it.type == LinkedEntryType.GAME && (it.path == norm || norm.startsWith(it.path + File.separator))
        }
        if (changed) {
            writeEntriesLocked(context, entries)
        }

        val overrides = readTargetOverridesLocked(context)
        if (overrides.keys.removeAll { it == norm || norm.startsWith(it + File.separator) || it.startsWith(norm + File.separator) }) {
            writeTargetOverridesLocked(context, overrides)
        }

        val inLibrary = entries.any {
            it.type == LinkedEntryType.LIBRARY && libraryContainsCanonicalChild(File(it.path), norm)
        }
        if (inLibrary) {
            val excluded = readExcludedLocked(context)
            if (excluded.add(norm)) {
                writeExcludedLocked(context, excluded)
                changed = true
            }
        }
        changed
    }

    internal data class ResolvedLinkedGame(
        val entryDir: File,
        val candidate: GameList.RootCandidate,
        val explicitTargetGameId: String?,
        val addedAtMs: Long
    )

    internal fun resolveLinkedGames(
        context: Context,
        managedRoots: List<File> = AppStorage.gameRoots(context)
    ): List<ResolvedLinkedGame> {
        val entries: List<LinkedPathEntry>
        val excluded: Set<String>
        val overrides: Map<String, String>
        synchronized(prefsLock) {
            entries = readEntriesLocked(context)
            excluded = readExcludedLocked(context)
            overrides = readTargetOverridesLocked(context)
        }
        if (entries.isEmpty()) return emptyList()

        val result = ArrayList<ResolvedLinkedGame>()
        val seenRoots = HashSet<String>()
        val managedRootNorms = managedRoots.mapNotNull { normalizePath(it).takeIf { p -> p.isNotEmpty() } }
        fun isManagedNorm(normPath: String): Boolean = managedRootNorms.any { rootPath ->
            normPath == rootPath || normPath.startsWith(rootPath + File.separator)
        }
        fun isExcludedNorm(normPath: String): Boolean =
            normPath in excluded || excluded.any { ex -> normPath.startsWith(ex + File.separator) }

        // Direct GAME entries first (newest first so an explicit re-link wins), then LIBRARY entries.
        val orderedEntries = entries.sortedWith(
            compareBy<LinkedPathEntry> { if (it.type == LinkedEntryType.GAME) 0 else 1 }
                .thenByDescending { it.addedAtMs }
        )

        for (entry in orderedEntries) {
            val dir = File(entry.path)
            if (!dir.isDirectory) continue
            when (entry.type) {
                LinkedEntryType.GAME -> {
                    if (dir.listFiles() == null) continue
                    val norm = normalizePath(dir)
                    if (isManagedNorm(norm)) continue
                    val canonicalDir = File(norm)
                    val found = GameList.findElfGameRootDetailed(canonicalDir, maxDepth = 3) ?: continue
                    val rootNorm = normalizePath(found.root)
                    if (isManagedNorm(rootNorm) || !seenRoots.add(rootNorm)) continue
                    val explicitTarget = overrides[norm] ?: overrides[rootNorm]
                    result.add(
                        ResolvedLinkedGame(
                            entryDir = canonicalDir,
                            candidate = found,
                            explicitTargetGameId = explicitTarget,
                            addedAtMs = entry.addedAtMs
                        )
                    )
                }
                LinkedEntryType.LIBRARY -> {
                    val children = dir.listFiles() ?: continue
                    val sorted = children.sortedBy { it.name.lowercase(Locale.ROOT) }
                    for (child in sorted) {
                        if (child.name.startsWith(".") || !child.isDirectory) continue
                        if (GameList.isNonRootSubdir(child.name)) continue
                        val norm = normalizePath(child)
                        if (isExcludedNorm(norm) || isManagedNorm(norm)) continue
                        val canonicalChild = File(norm)
                        if (canonicalChild.listFiles() == null) continue
                        val found = GameList.findElfGameRootDetailed(canonicalChild, maxDepth = 2) ?: continue
                        val rootNorm = normalizePath(found.root)
                        if (isExcludedNorm(rootNorm) || isManagedNorm(rootNorm) || !seenRoots.add(rootNorm)) continue
                        val explicitTarget = overrides[norm] ?: overrides[rootNorm]
                        result.add(
                            ResolvedLinkedGame(
                                entryDir = canonicalChild,
                                candidate = found,
                                explicitTargetGameId = explicitTarget,
                                addedAtMs = entry.addedAtMs
                            )
                        )
                    }
                }
            }
        }
        return result
    }

    @JvmStatic
    @JvmOverloads
    fun resolveLinkedGameDirs(
        context: Context,
        managedRoots: List<File> = AppStorage.gameRoots(context)
    ): List<File> = resolveLinkedGames(context, managedRoots).map { it.entryDir }

    private fun isCompatibleTargetId(matchedId: String, targetId: String): Boolean {
        val a = matchedId.trim().lowercase(Locale.ROOT)
        val b = targetId.trim().lowercase(Locale.ROOT)
        if (a == b) return true
        return (a == "words_worth" && b == "words_worth_classic") ||
            (a == "words_worth_classic" && b == "words_worth")
    }

    internal fun validateLinkedGameDir(
        gameRoot: File,
        outerFolder: File,
        detectedEngine: ElfEngine,
        targetGameId: String?
    ): Boolean {
        if (targetGameId.isNullOrBlank()) return true
        if (!ElfRuntimeUtils.isBuiltInGameId(targetGameId)) return true

        val hints = ArrayList<String>()
        if (outerFolder.name.isNotBlank()) hints += outerFolder.name
        hints.addAll(GameList.collectAncestorFolderHints(outerFolder, gameRoot))
        val matched = GameCatalog.matchDirectory(gameRoot, hints)
            ?: hints.firstNotNullOfOrNull { GameCatalog.matchHintName(it, detectedEngine) }

        val hintMatchedIds = hints.mapNotNull { GameCatalog.matchHintName(it, detectedEngine)?.id }
        val exactHintMatches = hintMatchedIds.any { isCompatibleTargetId(it, targetGameId) }
        val dirMatches = matched == null || isCompatibleTargetId(matched.id, targetGameId)
        val binikuGaidenOverride = targetGameId.equals("biniku_gaiden", ignoreCase = true) &&
            matched?.id == "biniku" && exactHintMatches

        if (!dirMatches && !binikuGaidenOverride) return false
        if (matched == null && hintMatchedIds.isNotEmpty() && !exactHintMatches) return false
        return true
    }

    private data class DetectedChildGame(
        val childDir: File,
        val candidate: GameList.RootCandidate
    )

    private fun detectChildGames(
        context: Context,
        childDirs: List<File>,
        managedRoots: List<File>,
        maxDepth: Int
    ): List<DetectedChildGame> {
        val out = ArrayList<DetectedChildGame>()
        val seenRoots = HashSet<String>()
        for (child in childDirs) {
            if (GameList.isNonRootSubdir(child.name)) continue
            if (isInsideManagedRoots(context, child, managedRoots)) continue
            if (child.listFiles() == null) continue
            val found = GameList.findElfGameRootDetailed(child, maxDepth = maxDepth) ?: continue
            val rootNorm = normalizePath(found.root)
            if (isInsideManagedRoots(context, found.root, managedRoots)) continue
            if (seenRoots.add(rootNorm)) {
                out.add(DetectedChildGame(child, found))
            }
        }
        return out
    }

    /**
     * Inspects [dir] to determine whether it is a single Elf game folder, a 1-level wrapper
     * containing a single game (e.g. `<Game>/ELFIMAGE/`), or a library folder holding multiple games.
     */
    @JvmStatic
    @JvmOverloads
    fun inspectLinkTarget(
        context: Context,
        dir: File,
        targetGameId: String? = null,
        managedRoots: List<File> = AppStorage.gameRoots(context)
    ): LinkInspectResult {
        if (!dir.exists() || !dir.isDirectory) {
            return LinkInspectResult.Failure(LinkError.NOT_FOUND)
        }
        val canonicalDir = File(normalizePath(dir))
        val entries = canonicalDir.listFiles()
            ?: return LinkInspectResult.Failure(LinkError.NOT_READABLE)
        if (isInsideManagedRoots(context, canonicalDir, managedRoots)) {
            return LinkInspectResult.Failure(LinkError.ALREADY_MANAGED)
        }

        val directCandidate = GameList.findElfGameRootDetailed(canonicalDir, maxDepth = 0)
        if (directCandidate != null) {
            if (!validateLinkedGameDir(directCandidate.root, canonicalDir, directCandidate.engine, targetGameId)) {
                return LinkInspectResult.Failure(LinkError.WRONG_GAME)
            }
            return LinkInspectResult.SingleGame(canonicalDir)
        }

        val childDirs = entries
            .filter { !it.name.startsWith(".") && it.isDirectory && !GameList.isNonRootSubdir(it.name) }
            .map { File(normalizePath(it)) }
            .distinctBy { it.path }
            .sortedBy { it.name.lowercase(Locale.ROOT) }

        val directGames = detectChildGames(context, childDirs, managedRoots, maxDepth = 2)

        // Single generic wrapper child (e.g. `<GameTitle>/ELFIMAGE/`): keep the outer folder so the
        // meaningful title folder name stays intact for catalog matching and display.
        if (directGames.size == 1 && childDirs.size == 1 &&
            directGames[0].childDir.name.lowercase(Locale.ROOT) in GENERIC_WRAPPER_NAMES
        ) {
            val g = directGames[0]
            if (!validateLinkedGameDir(g.candidate.root, canonicalDir, g.candidate.engine, targetGameId)) {
                return LinkInspectResult.Failure(LinkError.WRONG_GAME)
            }
            return LinkInspectResult.SingleGame(canonicalDir)
        }

        if (targetGameId != null) {
            if (directGames.isNotEmpty()) {
                val matched = directGames.filter {
                    validateLinkedGameDir(it.candidate.root, it.childDir, it.candidate.engine, targetGameId)
                }
                return when {
                    matched.size == 1 -> LinkInspectResult.SingleGame(matched[0].childDir)
                    matched.size > 1 -> LinkInspectResult.ScopedMultipleGames(matched.map { it.childDir })
                    else -> LinkInspectResult.Failure(LinkError.WRONG_GAME)
                }
            }
            if (childDirs.size == 1) {
                val subChildren = childDirs[0].listFiles().orEmpty()
                    .filter { !it.name.startsWith(".") && it.isDirectory && !GameList.isNonRootSubdir(it.name) }
                    .map { File(normalizePath(it)) }
                    .distinctBy { it.path }
                    .sortedBy { it.name.lowercase(Locale.ROOT) }
                val grandGames = detectChildGames(context, subChildren, managedRoots, maxDepth = 1)
                if (grandGames.isNotEmpty()) {
                    val matched = grandGames.filter {
                        validateLinkedGameDir(it.candidate.root, it.childDir, it.candidate.engine, targetGameId)
                    }
                    return when {
                        matched.size == 1 -> LinkInspectResult.SingleGame(matched[0].childDir)
                        matched.size > 1 -> LinkInspectResult.ScopedMultipleGames(matched.map { it.childDir })
                        else -> LinkInspectResult.Failure(LinkError.WRONG_GAME)
                    }
                }
            }
            return LinkInspectResult.Failure(LinkError.NO_GAME_FOUND)
        }

        if (directGames.size == 1 && childDirs.size == 1) {
            return LinkInspectResult.SingleGame(directGames[0].childDir)
        }
        if (directGames.isNotEmpty()) {
            return LinkInspectResult.LibraryFolder(canonicalDir, directGames.map { it.childDir })
        }
        if (childDirs.size == 1) {
            val wrapperSub = childDirs[0]
            val subChildren = wrapperSub.listFiles().orEmpty()
                .filter { !it.name.startsWith(".") && it.isDirectory && !GameList.isNonRootSubdir(it.name) }
                .map { File(normalizePath(it)) }
                .distinctBy { it.path }
                .sortedBy { it.name.lowercase(Locale.ROOT) }
            val grandGames = detectChildGames(context, subChildren, managedRoots, maxDepth = 1)
            if (grandGames.size == 1) {
                return LinkInspectResult.SingleGame(grandGames[0].childDir)
            }
            if (grandGames.size > 1) {
                return LinkInspectResult.LibraryFolder(wrapperSub, grandGames.map { it.childDir })
            }
        }
        return LinkInspectResult.Failure(LinkError.NO_GAME_FOUND)
    }

    @JvmStatic
    @JvmOverloads
    fun linkDirectory(
        context: Context,
        dir: File,
        targetGameId: String? = null,
        managedRoots: List<File> = AppStorage.gameRoots(context)
    ): LinkApplyResult {
        return when (val inspected = inspectLinkTarget(context, dir, targetGameId, managedRoots)) {
            is LinkInspectResult.Failure -> LinkApplyResult(
                addedGames = emptyList(),
                libraryAdded = false,
                alreadyLinked = false,
                error = inspected.reason
            )
            is LinkInspectResult.SingleGame -> {
                val added = addGameEntry(context, inspected.gameDir, explicitTargetGameId = targetGameId)
                LinkApplyResult(
                    addedGames = listOf(inspected.gameDir),
                    libraryAdded = false,
                    alreadyLinked = !added
                )
            }
            is LinkInspectResult.LibraryFolder -> {
                val added = addLibraryEntry(context, inspected.libraryDir)
                LinkApplyResult(
                    addedGames = inspected.detectedGames,
                    libraryAdded = true,
                    alreadyLinked = !added
                )
            }
            is LinkInspectResult.ScopedMultipleGames -> {
                val newlyAdded = ArrayList<File>()
                for (g in inspected.matchedGames) {
                    if (addGameEntry(context, g, explicitTargetGameId = targetGameId)) {
                        newlyAdded.add(g)
                    }
                }
                LinkApplyResult(
                    addedGames = if (newlyAdded.isNotEmpty()) newlyAdded else inspected.matchedGames,
                    libraryAdded = false,
                    alreadyLinked = newlyAdded.isEmpty()
                )
            }
        }
    }

    /**
     * Resolves a SAF directory tree URI (from `ACTION_OPEN_DOCUMENT_TREE`) or `file://` URI
     * into a real POSIX filesystem [File], supporting both primary internal storage (`primary:`)
     * and external TF/microSD cards / USB OTG volumes (`<UUID>:`).
     */
    @JvmStatic
    @JvmOverloads
    fun resolveTreeUriToFile(
        context: Context,
        uri: Uri,
        primaryRootOverride: File? = null,
        volumeRootsOverride: Map<String, File>? = null
    ): File? {
        if (uri.scheme.equals("file", ignoreCase = true)) {
            val p = uri.path?.takeIf { it.isNotBlank() } ?: return null
            return File(p)
        }
        val authority = uri.authority ?: return null
        val docId = try {
            DocumentsContract.getTreeDocumentId(uri)
        } catch (_: Throwable) {
            try {
                DocumentsContract.getDocumentId(uri)
            } catch (_: Throwable) {
                null
            }
        } ?: return null

        return resolveDocumentIdToFile(
            context = context,
            authority = authority,
            docId = docId,
            primaryRootOverride = primaryRootOverride,
            volumeRootsOverride = volumeRootsOverride
        )
    }

    @JvmStatic
    @JvmOverloads
    fun resolveDocumentIdToFile(
        context: Context,
        authority: String,
        docId: String,
        primaryRootOverride: File? = null,
        volumeRootsOverride: Map<String, File>? = null
    ): File? {
        if (docId.isBlank() || docId.indexOf('\u0000') >= 0) return null
        if (docId.startsWith("raw:")) {
            val rawPath = docId.removePrefix("raw:")
            return rawPath.takeIf { it.startsWith("/") }?.let { File(it) }
        }
        if (authority != "com.android.externalstorage.documents") {
            return null
        }
        if (docId.startsWith("/")) {
            return File(docId)
        }
        val colonIdx = docId.indexOf(':')
        val volumeId = if (colonIdx >= 0) docId.substring(0, colonIdx) else docId
        val relPath = if (colonIdx >= 0) docId.substring(colonIdx + 1) else ""
        if (volumeId.isEmpty()) return null

        val primaryRoot = primaryRootOverride ?: Environment.getExternalStorageDirectory()
        return when {
            volumeId.equals("primary", ignoreCase = true) -> resolveSafeChild(primaryRoot, relPath)
            volumeId.equals("home", ignoreCase = true) -> {
                val docsRoot = File(primaryRoot, Environment.DIRECTORY_DOCUMENTS)
                resolveSafeChild(docsRoot, relPath)
            }
            else -> {
                val volumeRoot = findExternalVolumeRoot(context, volumeId, volumeRootsOverride) ?: return null
                resolveSafeChild(volumeRoot, relPath)
            }
        }
    }

    internal fun resolveSafeChild(root: File, relativePath: String): File? {
        if (relativePath.indexOf('\u0000') >= 0) return null
        val trimmed = relativePath.trim('/').trim('\\')
        if (trimmed.isEmpty()) return root
        val segments = trimmed.split('/', '\\')
        var cur = root
        for (seg in segments) {
            if (seg.isEmpty() || seg == ".") continue
            if (seg == "..") return null
            cur = File(cur, seg)
        }
        val rootNorm = normalizePath(root)
        val curNorm = normalizePath(cur)
        if (curNorm != rootNorm && !curNorm.startsWith(rootNorm + File.separator)) {
            return null
        }
        return cur
    }

    private fun findExternalVolumeRoot(
        context: Context,
        volumeId: String,
        volumeRootsOverride: Map<String, File>?
    ): File? {
        if (volumeId.contains('/') || volumeId.contains('\\') || volumeId == "." || volumeId == "..") {
            return null
        }
        val roots = volumeRootsOverride ?: discoverExternalVolumeRoots(context)
        roots.entries.firstOrNull { it.key.equals(volumeId, ignoreCase = true) }?.let { return it.value }

        val standardCandidates = listOf(
            File("/storage", volumeId),
            File("/mnt/media_rw", volumeId),
            File("/mnt/runtime/full", volumeId),
            File("/mnt/runtime/read", volumeId)
        )
        standardCandidates.firstOrNull { it.isDirectory }?.let { return it }

        val defaultMount = File("/storage", volumeId)
        return if (volumeRootsOverride == null && File("/storage").isDirectory) defaultMount else null
    }

    internal fun discoverExternalVolumeRoots(context: Context): Map<String, File> {
        val map = LinkedHashMap<String, File>()

        try {
            val sm = context.getSystemService(Context.STORAGE_SERVICE) as? StorageManager
            sm?.storageVolumes?.forEach { vol ->
                if (!vol.isPrimary) {
                    val dir = extractStorageVolumeDirectory(vol)
                    if (dir != null) {
                        val uuid = vol.uuid?.takeIf { it.isNotBlank() }
                        if (uuid != null) map[uuid] = dir
                        if (dir.name.isNotBlank()) map.putIfAbsent(dir.name, dir)
                    }
                }
            }
        } catch (t: Throwable) {
            Log.w(TAG, "Failed to query StorageManager volumes", t)
        }

        try {
            val primaryNorm = normalizePath(Environment.getExternalStorageDirectory())
            context.getExternalFilesDirs(null)?.filterNotNull()?.forEach { extDir ->
                val volRoot = extractVolumeRootFromAppExternalDir(extDir) ?: return@forEach
                val volNorm = normalizePath(volRoot)
                if (volNorm != primaryNorm && volRoot.name.isNotBlank()) {
                    map.putIfAbsent(volRoot.name, volRoot)
                }
            }
        } catch (t: Throwable) {
            Log.w(TAG, "Failed to inspect external files dirs", t)
        }

        return map
    }

    @JvmStatic
    fun extractVolumeRootFromAppExternalDir(appExternalDir: File): File? {
        val path = appExternalDir.absolutePath.replace('\\', '/')
        val marker = "/Android/data/"
        val idx = path.indexOf(marker)
        if (idx <= 0) return null
        val rootPath = path.substring(0, idx)
        return rootPath.takeIf { it.startsWith("/") }?.let { File(it) }
    }

    private fun extractStorageVolumeDirectory(volume: StorageVolume): File? {
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                volume.directory?.let { return it }
            } catch (_: Throwable) {
            }
        }
        try {
            val method = volume.javaClass.getMethod("getPathFile")
            (method.invoke(volume) as? File)?.let { return it }
        } catch (_: Throwable) {
        }
        try {
            val method = volume.javaClass.getMethod("getPath")
            val path = method.invoke(volume) as? String
            if (!path.isNullOrBlank()) return File(path)
        } catch (_: Throwable) {
        }
        return null
    }

    /**
     * Lists currently mounted storage roots (primary internal storage plus any removable TF/SD
     * cards or USB volumes) for quick-pick hints in the manual path dialog.
     */
    @JvmStatic
    fun listMountedStorageRoots(context: Context): List<MountedStorageRoot> {
        val result = ArrayList<MountedStorageRoot>()
        val seen = HashSet<String>()

        val primary = Environment.getExternalStorageDirectory()
        val primaryNorm = normalizePath(primary)
        seen.add(primaryNorm)
        result.add(
            MountedStorageRoot(
                label = context.getString(R.string.linked_storage_internal),
                root = primary,
                isRemovable = false,
                uuid = null
            )
        )

        try {
            val sm = context.getSystemService(Context.STORAGE_SERVICE) as? StorageManager
            sm?.storageVolumes?.forEach { vol ->
                if (!vol.isPrimary) {
                    val state = vol.state
                    if (state != Environment.MEDIA_MOUNTED && state != Environment.MEDIA_MOUNTED_READ_ONLY) {
                        return@forEach
                    }
                    val dir = extractStorageVolumeDirectory(vol) ?: return@forEach
                    val norm = normalizePath(dir)
                    if (seen.add(norm)) {
                        val desc = runCatching { vol.getDescription(context) }.getOrNull()?.takeIf { it.isNotBlank() }
                        val uuid = vol.uuid?.takeIf { it.isNotBlank() } ?: dir.name
                        val label = desc ?: context.getString(R.string.linked_storage_sd_card, uuid)
                        result.add(MountedStorageRoot(label, dir, vol.isRemovable, uuid))
                    }
                }
            }
        } catch (_: Throwable) {
        }

        for ((uuid, dir) in discoverExternalVolumeRoots(context)) {
            val norm = normalizePath(dir)
            if (seen.add(norm) && dir.isDirectory) {
                result.add(
                    MountedStorageRoot(
                        label = context.getString(R.string.linked_storage_sd_card, uuid),
                        root = dir,
                        isRemovable = true,
                        uuid = uuid
                    )
                )
            }
        }

        return result
    }

    @JvmStatic
    fun resolveManualPath(rawInput: String): File? {
        var cleaned = rawInput.trim()
        if (cleaned.length >= 2 &&
            ((cleaned.startsWith("\"") && cleaned.endsWith("\"")) ||
                (cleaned.startsWith("'") && cleaned.endsWith("'")))
        ) {
            cleaned = cleaned.substring(1, cleaned.length - 1).trim()
        }
        if (cleaned.isEmpty() || cleaned.indexOf('\u0000') >= 0) return null
        val primaryRoot = Environment.getExternalStorageDirectory().absolutePath
            .trimEnd('/')
            .ifEmpty { "/storage/emulated/0" }
        if (cleaned.startsWith("sdcard/", ignoreCase = true) || cleaned.equals("sdcard", ignoreCase = true)) {
            cleaned = primaryRoot + cleaned.substring("sdcard".length)
        } else if (cleaned.startsWith("/sdcard/", ignoreCase = true) ||
            cleaned.equals("/sdcard", ignoreCase = true)
        ) {
            cleaned = primaryRoot + cleaned.substring("/sdcard".length)
        }
        if (!cleaned.startsWith("/")) return null
        return File(cleaned)
    }

    /**
     * Verifies whether [dir] is actually writable on the underlying filesystem (not just POSIX
     * permission bits, which can misreport read-only FUSE/TF card mounts).
     * Call ONLY right before user-initiated mutations (e.g. MOD / patch installs), never during
     * passive scanning or game launch.
     */
    @JvmStatic
    fun isDirectoryWritable(dir: File): Boolean {
        if (!dir.isDirectory) return false
        val state = runCatching { Environment.getExternalStorageState(dir) }.getOrNull()
        if (state == Environment.MEDIA_MOUNTED_READ_ONLY) return false
        val probe = File(dir, ".elfhub_rw_probe_${System.nanoTime()}.tmp")
        return try {
            if (!probe.createNewFile()) return false
            true
        } catch (_: Throwable) {
            false
        } finally {
            try {
                if (probe.exists()) probe.delete()
            } catch (_: Throwable) {
            }
        }
    }
}
