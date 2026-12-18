package io.github.elfhub

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Log
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.nio.charset.StandardCharsets
import java.nio.file.Files
import java.security.KeyStore
import java.security.MessageDigest
import java.text.SimpleDateFormat
import java.util.Base64
import java.util.Date
import java.util.Locale
import java.util.UUID
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

data class WebDavConfig(
    val enabled: Boolean = false,
    val autoSync: Boolean = true,
    val serverUrl: String = "",
    val username: String = "",
    val password: String = "",
    val remotePath: String = DEFAULT_REMOTE_PATH,
    val lastSyncTimeMs: Long = 0L,
    val syncAllGames: Boolean = true,
    val selectedGames: Set<String> = emptySet()
) {
    companion object {
        const val DEFAULT_REMOTE_PATH = "/ElfHub/Saves"
    }

    val isConfigured: Boolean
        get() = serverUrl.isNotBlank()

    val isActive: Boolean
        get() = enabled && isConfigured

    val isAutoSyncActive: Boolean
        get() = isActive && autoSync

    fun shouldSyncGame(gameKey: String): Boolean =
        syncAllGames || selectedGames.contains(gameKey)

    fun normalizedRemotePath(): String =
        WebDavClient.normalizeRemotePath(remotePath.ifBlank { DEFAULT_REMOTE_PATH })

    fun serverFingerprint(): String {
        val key = "${WebDavClient.normalizeServerUrl(serverUrl)}|${username.trim()}|${normalizedRemotePath()}"
        return sha256Hex(key.toByteArray(StandardCharsets.UTF_8)).take(16)
    }

    private fun sha256Hex(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }
}

/**
 * Thread-safe cancellation gate that aborts active network I/O and guarantees no further local
 * save file mutations can occur once [cancel] returns.
 */
class WebDavCancelHandle {
    private val cancelled = AtomicBoolean(false)
    private val writeGate = Any()
    private var writesDisallowed = false
    private val activeClient = AtomicReference<WebDavClient?>(null)

    val isCancelled: Boolean
        get() = cancelled.get()

    internal fun attach(client: WebDavClient) {
        activeClient.set(client)
        if (cancelled.get()) {
            client.cancel()
        }
    }

    internal fun detach(client: WebDavClient) {
        activeClient.compareAndSet(client, null)
    }

    fun cancel() {
        cancelled.set(true)
        synchronized(writeGate) {
            writesDisallowed = true
        }
        activeClient.get()?.cancel()
    }

    internal fun runWriteIfActive(block: () -> Unit): Boolean {
        synchronized(writeGate) {
            if (writesDisallowed || cancelled.get()) return false
            block()
            return true
        }
    }
}

object WebDavSaveSync {
    private const val TAG = "WebDavSaveSync"
    private const val CONFIG_FILE_NAME = ".webdav_sync_config.json"
    private const val PENDING_UPLOAD_FILE = ".webdav_pending_upload"
    private const val STATE_DIR_NAME = "webdav_sync_state"
    private const val KEYSTORE_ALIAS = "elfhub_webdav_aes_v1"
    private const val MAX_SCAN_DEPTH = 16

    enum class Mode { TWO_WAY, UPLOAD_ONLY }

    data class Summary(
        var pulled: Int = 0,
        var pushed: Int = 0,
        var conflicts: Int = 0,
        var skipped: Int = 0
    ) {
        fun merge(other: Summary) {
            pulled += other.pulled
            pushed += other.pushed
            conflicts += other.conflicts
            skipped += other.skipped
        }
    }

    private data class FileRecord(
        val hash: String,
        val remoteEtag: String?,
        val remoteModified: String?,
        val remoteSize: Long,
        val conflictHashes: List<String>? = null
    )

    private val syncLock = Any()
    private val backgroundExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "ElfHub-WebDavSync").apply { isDaemon = true }
    }

    fun loadConfig(context: Context): WebDavConfig {
        val file = configFile(context)
        if (!file.isFile) return WebDavConfig()
        return try {
            val json = JSONObject(file.readText(StandardCharsets.UTF_8))
            val encPass = json.optString("password_enc", "")
            val password = if (encPass.isNotEmpty()) decryptPassword(encPass) else json.optString("password", "")
            val selectedArr = json.optJSONArray("selectedGames")
            val selected = LinkedHashSet<String>()
            if (selectedArr != null) {
                for (i in 0 until selectedArr.length()) {
                    val item = selectedArr.optString(i, "").trim()
                    if (isSafeSegment(item)) selected.add(item)
                }
            }
            WebDavConfig(
                enabled = json.optBoolean("enabled", false),
                autoSync = json.optBoolean("autoSync", true),
                serverUrl = json.optString("serverUrl", ""),
                username = json.optString("username", ""),
                password = password,
                remotePath = json.optString("remotePath", WebDavConfig.DEFAULT_REMOTE_PATH)
                    .ifBlank { WebDavConfig.DEFAULT_REMOTE_PATH },
                lastSyncTimeMs = json.optLong("lastSyncTimeMs", 0L),
                syncAllGames = json.optBoolean("syncAllGames", true),
                selectedGames = selected
            )
        } catch (t: Throwable) {
            Log.w(TAG, "Failed to read WebDAV config", t)
            WebDavConfig()
        }
    }

    fun saveConfig(context: Context, config: WebDavConfig) {
        val cleanSelected = config.selectedGames.map { it.trim() }.filter { isSafeSegment(it) }.toSortedSet()
        val normalized = config.copy(
            serverUrl = WebDavClient.normalizeServerUrl(config.serverUrl),
            username = config.username.trim(),
            remotePath = config.normalizedRemotePath().ifEmpty { WebDavConfig.DEFAULT_REMOTE_PATH },
            selectedGames = cleanSelected
        )
        val json = JSONObject().apply {
            put("enabled", normalized.enabled)
            put("autoSync", normalized.autoSync)
            put("serverUrl", normalized.serverUrl)
            put("username", normalized.username)
            put("password_enc", encryptPassword(normalized.password))
            put("remotePath", normalized.remotePath)
            put("lastSyncTimeMs", normalized.lastSyncTimeMs)
            put("syncAllGames", normalized.syncAllGames)
            put("selectedGames", JSONArray(normalized.selectedGames.toList()))
        }
        writeAtomicBytes(configFile(context), json.toString().toByteArray(StandardCharsets.UTF_8))
    }

    fun clearConfig(context: Context) {
        configFile(context).delete()
        pendingUploadFile(context).delete()
    }

    fun availableGameKeys(context: Context, extraSelected: Set<String> = emptySet()): List<String> {
        val appCtx = context.applicationContext ?: context
        val keys = LinkedHashSet<String>()
        for (root in AppStorage.saveRoots(appCtx)) {
            val children = root.listFiles() ?: continue
            for (child in children) {
                if (child.isDirectory && isSafeSegment(child.name) && !child.name.startsWith(".")) {
                    keys.add(child.name)
                }
            }
        }
        for (root in AppStorage.gameRoots(appCtx)) {
            val children = root.listFiles() ?: continue
            for (child in children) {
                if (!child.isDirectory || child.name.startsWith(".")) continue
                if (isSafeSegment(child.name)) {
                    keys.add(child.name)
                }
            }
        }
        runCatching {
            val lctx = AppSettings.wrapThemeContext(appCtx)
            for (g in GameList.scanAll(lctx, GameSortMode.CATALOG)) {
                if (g.isInstalled && isSafeSegment(g.entry.id) && !g.entry.id.startsWith(".")) {
                    keys.add(g.entry.id)
                }
            }
        }
        for (sel in extraSelected) {
            if (isSafeSegment(sel) && !sel.startsWith(".")) keys.add(sel)
        }
        return keys.sortedWith(String.CASE_INSENSITIVE_ORDER)
    }

    fun markGameSessionStarted(context: Context, saveDir: File) {
        val config = loadConfig(context)
        if (!config.isAutoSyncActive || !config.shouldSyncGame(saveDir.name)) return
        try {
            val token = UUID.randomUUID().toString()
            val payload = "$token\n${saveDir.absolutePath}"
            writeAtomicBytes(
                pendingUploadFile(context),
                payload.toByteArray(StandardCharsets.UTF_8)
            )
        } catch (_: Throwable) {
        }
    }

    fun triggerBackgroundUploadAsync(context: Context, saveDir: File) {
        val appCtx = context.applicationContext ?: context
        val config = loadConfig(appCtx)
        if (!config.isAutoSyncActive || !config.shouldSyncGame(saveDir.name)) return
        backgroundExecutor.execute {
            try {
                syncGame(appCtx, saveDir, Mode.UPLOAD_ONLY, configOverride = config)
            } catch (t: Throwable) {
                Log.w(TAG, "Background WebDAV upload failed for ${saveDir.name}: ${t.message}")
            }
        }
    }

    private val flushQueued = AtomicBoolean(false)

    private fun parsePendingMarker(file: File): Pair<String, String>? {
        if (!file.isFile) return null
        val text = try {
            file.readText(StandardCharsets.UTF_8).trim()
        } catch (_: Throwable) {
            return null
        }
        if (text.isEmpty()) return null
        val nl = text.indexOf('\n')
        return if (nl > 0) {
            Pair(text.substring(0, nl).trim(), text.substring(nl + 1).trim())
        } else {
            Pair("", text)
        }
    }

    fun flushPendingExitUploadAsync(context: Context) {
        val appCtx = context.applicationContext ?: context
        val marker = pendingUploadFile(appCtx)
        if (!marker.isFile) return
        if (!flushQueued.compareAndSet(false, true)) return
        backgroundExecutor.execute {
            try {
                // Wait boundedly if :game process is still tearing down SDL on return to hub.
                val deadline = System.currentTimeMillis() + 10_000L
                while (ElfRuntimeUtils.isGameProcessRunning(appCtx) && System.currentTimeMillis() < deadline) {
                    try {
                        Thread.sleep(200L)
                    } catch (_: InterruptedException) {
                        return@execute
                    }
                }
                if (ElfRuntimeUtils.isGameProcessRunning(appCtx)) return@execute

                val parsed = parsePendingMarker(marker) ?: return@execute
                val (token, savePath) = parsed
                if (savePath.isEmpty()) {
                    marker.delete()
                    return@execute
                }
                val saveDir = File(savePath)
                if (!saveDir.isDirectory) {
                    marker.delete()
                    return@execute
                }
                val config = loadConfig(appCtx)
                if (!config.isAutoSyncActive || !config.shouldSyncGame(saveDir.name)) {
                    marker.delete()
                    return@execute
                }
                val summary = syncGame(appCtx, saveDir, Mode.UPLOAD_ONLY, configOverride = config)
                Log.i(TAG, "Exit WebDAV upload (${saveDir.name}): pushed=${summary.pushed}, skipped=${summary.skipped}")
                // Delete marker only if no newer session overwrote it during upload.
                val current = parsePendingMarker(marker)
                if (current != null && current.first == token && current.second == savePath) {
                    marker.delete()
                }
            } catch (t: Throwable) {
                Log.w(TAG, "Exit WebDAV upload failed: ${t.message}")
            } finally {
                flushQueued.set(false)
            }
        }
    }

    fun testConnection(config: WebDavConfig) {
        val client = createClient(config)
        client.testConnection(config.normalizedRemotePath())
    }

    @JvmOverloads
    fun syncGame(
        context: Context,
        saveDir: File,
        mode: Mode = Mode.TWO_WAY,
        configOverride: WebDavConfig? = null,
        isCancelled: () -> Boolean = { false },
        cancelHandle: WebDavCancelHandle? = null
    ): Summary = synchronized(syncLock) {
        val appCtx = context.applicationContext ?: context
        val config = configOverride ?: loadConfig(appCtx)
        if (!config.isConfigured || isCancelled() || cancelHandle?.isCancelled == true) {
            return@synchronized Summary()
        }
        val client = createClient(config)
        cancelHandle?.attach(client)
        try {
            val summary = syncGameInternal(
                context = appCtx,
                client = client,
                config = config,
                gameName = saveDir.name,
                localDir = saveDir,
                mode = mode,
                isCancelled = { isCancelled() || cancelHandle?.isCancelled == true },
                cancelHandle = cancelHandle
            )
            if (!isCancelled() && cancelHandle?.isCancelled != true) {
                touchLastSyncTime(appCtx, config)
            }
            summary
        } finally {
            cancelHandle?.detach(client)
        }
    }

    @JvmOverloads
    fun syncAll(
        context: Context,
        mode: Mode = Mode.TWO_WAY,
        configOverride: WebDavConfig? = null,
        isCancelled: () -> Boolean = { false },
        onProgress: ((current: Int, total: Int, gameName: String) -> Unit)? = null,
        cancelHandle: WebDavCancelHandle? = null
    ): Summary = synchronized(syncLock) {
        val appCtx = context.applicationContext ?: context
        val config = configOverride ?: loadConfig(appCtx)
        if (!config.isConfigured) {
            throw IOException("WebDAV is not configured")
        }
        val client = createClient(config)
        cancelHandle?.attach(client)
        try {
            val remoteRoot = config.normalizedRemotePath().trimStart('/')

            val localGames = LinkedHashMap<String, File>()
            val localGamesWithFiles = HashSet<String>()
            for (root in AppStorage.saveRoots(appCtx)) {
                val children = root.listFiles() ?: continue
                for (child in children) {
                    if (!child.isDirectory || child.name.startsWith(".")) continue
                    val name = child.name
                    if (name in localGamesWithFiles) continue
                    if (hasLocalSaveFiles(child)) {
                        localGames[name] = child
                        localGamesWithFiles.add(name)
                    } else if (!localGames.containsKey(name)) {
                        localGames[name] = AppStorage.gameSaveDirPath(appCtx, name)
                    }
                }
            }

            val remoteGames = LinkedHashSet<String>()
            if (mode == Mode.TWO_WAY && config.syncAllGames) {
                val entries = client.listDirectory(remoteRoot)
                if (entries != null) {
                    for (entry in entries) {
                        if (entry.isDirectory && isSafeSegment(entry.name) && !entry.name.startsWith(".")) {
                            remoteGames.add(entry.name)
                        }
                    }
                }
            }

            val candidateNames = if (config.syncAllGames) {
                (localGames.keys + remoteGames)
            } else {
                config.selectedGames.filter { isSafeSegment(it) }
            }
            val allNames = candidateNames.toSortedSet(String.CASE_INSENSITIVE_ORDER).toList()
            val total = Summary()
            allNames.forEachIndexed { idx, name ->
                if (isCancelled() || cancelHandle?.isCancelled == true) return@synchronized total
                onProgress?.invoke(idx + 1, allNames.size, name)
                val localDir = localGames[name] ?: AppStorage.gameSaveDirPath(appCtx, name)
                val gameSummary = syncGameInternal(
                    context = appCtx,
                    client = client,
                    config = config,
                    gameName = name,
                    localDir = localDir,
                    mode = mode,
                    isCancelled = { isCancelled() || cancelHandle?.isCancelled == true },
                    cancelHandle = cancelHandle
                )
                total.merge(gameSummary)
            }
            if (!isCancelled() && cancelHandle?.isCancelled != true) {
                touchLastSyncTime(appCtx, config)
            }
            total
        } finally {
            cancelHandle?.detach(client)
        }
    }

    private fun createClient(config: WebDavConfig): WebDavClient =
        WebDavClient(
            rawBaseUrl = config.serverUrl,
            username = config.username,
            password = config.password
        )

    private fun syncGameInternal(
        context: Context,
        client: WebDavClient,
        config: WebDavConfig,
        gameName: String,
        localDir: File,
        mode: Mode,
        isCancelled: () -> Boolean,
        cancelHandle: WebDavCancelHandle? = null
    ): Summary {
        val summary = Summary()
        if (!isSafeSegment(gameName) || isCancelled()) return summary

        val remoteRoot = config.normalizedRemotePath().trimStart('/')
        val remoteGamePath = if (remoteRoot.isEmpty()) gameName else "$remoteRoot/$gameName"

        val localFiles = scanLocalFiles(localDir)
        val remoteFiles = scanRemoteFiles(client, remoteGamePath, isCancelled)
        if (isCancelled()) return summary
        if (localFiles.isEmpty() && remoteFiles.isEmpty()) return summary

        val stateFile = stateFileFor(context, config, gameName)
        val records = loadRecords(stateFile)
        var stateDirty = false
        var backedUp = false
        val ensuredRemoteDirs = HashSet<String>()

        fun ensureRemoteParent(relPath: String) {
            val parentRel = relPath.substringBeforeLast('/', "")
            val targetDir = if (parentRel.isEmpty()) remoteGamePath else "$remoteGamePath/$parentRel"
            if (ensuredRemoteDirs.add(targetDir)) {
                client.ensureDirectory(targetDir)
            }
        }

        fun guardedWrite(target: File, data: ByteArray): Boolean {
            if (isCancelled()) return false
            return if (cancelHandle != null) {
                cancelHandle.runWriteIfActive { writeAtomicBytes(target, data) }
            } else {
                writeAtomicBytes(target, data)
                true
            }
        }

        fun recordConflict(
            relPath: String,
            base: FileRecord?,
            localHash: String,
            remoteBytes: ByteArray,
            remoteHash: String,
            etag: String?,
            lastMod: String?
        ) {
            if (mode == Mode.TWO_WAY) {
                val pair = listOf(localHash, remoteHash)
                if (base?.conflictHashes != pair) {
                    val conflictFile = uniqueConflictFile(localDir, relPath)
                    if (!guardedWrite(conflictFile, remoteBytes)) return
                    records[relPath] = FileRecord(
                        hash = base?.hash.orEmpty(),
                        remoteEtag = etag,
                        remoteModified = lastMod,
                        remoteSize = remoteBytes.size.toLong(),
                        conflictHashes = pair
                    )
                    stateDirty = true
                }
            }
            summary.conflicts++
        }

        fun uploadWithConflictCheck(
            relPath: String,
            localBytes: ByteArray,
            localHash: String,
            base: FileRecord?,
            expectedEtag: String?,
            createOnly: Boolean
        ) {
            ensureRemoteParent(relPath)
            try {
                val (etag, lastMod) = client.upload(
                    "$remoteGamePath/$relPath",
                    localBytes,
                    expectedEtag = expectedEtag,
                    createOnly = createOnly
                )
                records[relPath] = FileRecord(
                    hash = localHash,
                    remoteEtag = etag,
                    remoteModified = lastMod,
                    remoteSize = localBytes.size.toLong()
                )
                stateDirty = true
                summary.pushed++
            } catch (e: WebDavHttpException) {
                if (e.statusCode != 412) throw e
                // Concurrent modification on server since PROPFIND: re-download and preserve conflict.
                val remoteBytes = client.download("$remoteGamePath/$relPath")
                if (isCancelled()) return
                val remoteHash = sha256Hex(remoteBytes)
                if (remoteHash == localHash) {
                    records[relPath] = FileRecord(
                        hash = localHash,
                        remoteEtag = null,
                        remoteModified = null,
                        remoteSize = remoteBytes.size.toLong()
                    )
                    stateDirty = true
                } else {
                    recordConflict(relPath, base, localHash, remoteBytes, remoteHash, null, null)
                }
            }
        }

        val allPaths = (localFiles.keys + remoteFiles.keys).sorted()
        for (relPath in allPaths) {
            if (isCancelled()) break
            val localFile = localFiles[relPath]
            val remoteEntry = remoteFiles[relPath]
            if (mode == Mode.UPLOAD_ONLY && localFile == null) continue

            val base = records[relPath]
            if (localFile != null && remoteEntry != null) {
                val localBytes = readStableBytes(localFile)
                if (localBytes == null) {
                    summary.skipped++
                    continue
                }
                val localHash = sha256Hex(localBytes)
                val localChanged = base == null || localHash != base.hash
                val remoteMetaUnchanged = base != null && remoteMetadataMatches(remoteEntry, base)

                if (!localChanged && remoteMetaUnchanged) {
                    continue
                }
                if (localChanged && remoteMetaUnchanged) {
                    uploadWithConflictCheck(
                        relPath = relPath,
                        localBytes = localBytes,
                        localHash = localHash,
                        base = base,
                        expectedEtag = remoteEntry.etag,
                        createOnly = false
                    )
                    continue
                }

                // Remote may have changed (or first sync): download to compare exact content hash.
                val remoteBytes = client.download("$remoteGamePath/$relPath")
                if (isCancelled()) break
                val remoteHash = sha256Hex(remoteBytes)
                if (remoteHash == localHash) {
                    records[relPath] = FileRecord(
                        hash = localHash,
                        remoteEtag = remoteEntry.etag,
                        remoteModified = remoteEntry.lastModified,
                        remoteSize = remoteBytes.size.toLong()
                    )
                    stateDirty = true
                    continue
                }

                val remoteChanged = base == null || remoteHash != base.hash
                if (localChanged && remoteChanged) {
                    recordConflict(
                        relPath, base, localHash, remoteBytes, remoteHash,
                        remoteEntry.etag, remoteEntry.lastModified
                    )
                    continue
                }

                if (remoteChanged) {
                    if (mode != Mode.TWO_WAY || isCancelled()) continue
                    if (!backedUp) {
                        createAutoBackupOrThrow(context, localDir)
                        backedUp = true
                    }
                    val target = safeLocalFile(localDir, relPath) ?: continue
                    if (!guardedWrite(target, remoteBytes)) break
                    records[relPath] = FileRecord(
                        hash = remoteHash,
                        remoteEtag = remoteEntry.etag,
                        remoteModified = remoteEntry.lastModified,
                        remoteSize = remoteBytes.size.toLong()
                    )
                    stateDirty = true
                    summary.pulled++
                } else if (localChanged) {
                    uploadWithConflictCheck(
                        relPath = relPath,
                        localBytes = localBytes,
                        localHash = localHash,
                        base = base,
                        expectedEtag = remoteEntry.etag,
                        createOnly = false
                    )
                }
            } else if (localFile != null) {
                val localBytes = readStableBytes(localFile)
                if (localBytes == null) {
                    summary.skipped++
                    continue
                }
                val localHash = sha256Hex(localBytes)
                uploadWithConflictCheck(
                    relPath = relPath,
                    localBytes = localBytes,
                    localHash = localHash,
                    base = base,
                    expectedEtag = null,
                    createOnly = true
                )
            } else if (remoteEntry != null && mode == Mode.TWO_WAY) {
                val target = safeLocalFile(localDir, relPath) ?: continue
                val remoteBytes = client.download("$remoteGamePath/$relPath")
                if (isCancelled()) break
                val remoteHash = sha256Hex(remoteBytes)
                if (!guardedWrite(target, remoteBytes)) break
                records[relPath] = FileRecord(
                    hash = remoteHash,
                    remoteEtag = remoteEntry.etag,
                    remoteModified = remoteEntry.lastModified,
                    remoteSize = remoteBytes.size.toLong()
                )
                stateDirty = true
                summary.pulled++
            }
        }

        if (stateDirty) {
            try {
                saveRecords(stateFile, records)
            } catch (t: Throwable) {
                Log.w(TAG, "Failed to persist WebDAV sync state for $gameName", t)
            }
        }
        return summary
    }

    private fun remoteMetadataMatches(entry: WebDavEntry, record: FileRecord): Boolean {
        if (record.conflictHashes != null) return false
        if (!entry.etag.isNullOrEmpty() && !record.remoteEtag.isNullOrEmpty()) {
            return entry.etag == record.remoteEtag
        }
        if (!entry.lastModified.isNullOrEmpty() && !record.remoteModified.isNullOrEmpty() &&
            entry.size >= 0L && record.remoteSize >= 0L
        ) {
            return entry.lastModified == record.remoteModified && entry.size == record.remoteSize
        }
        return false
    }

    private fun hasLocalSaveFiles(root: File): Boolean {
        if (!root.isDirectory) return false
        fun visit(dir: File, depth: Int): Boolean {
            if (depth > MAX_SCAN_DEPTH) return false
            val children = dir.listFiles() ?: return false
            for (child in children) {
                val name = child.name
                if (shouldIgnoreEntry(name)) continue
                try {
                    if (Files.isSymbolicLink(child.toPath())) continue
                } catch (_: Throwable) {
                }
                if (child.isDirectory) {
                    if (visit(child, depth + 1)) return true
                } else if (child.isFile) {
                    return true
                }
            }
            return false
        }
        return visit(root, 0)
    }

    private fun scanLocalFiles(root: File): Map<String, File> {
        if (!root.isDirectory) return emptyMap()
        val result = LinkedHashMap<String, File>()
        fun visit(dir: File, prefix: String, depth: Int) {
            if (depth > MAX_SCAN_DEPTH) return
            val children = dir.listFiles() ?: return
            for (child in children) {
                val name = child.name
                if (shouldIgnoreEntry(name)) continue
                try {
                    if (Files.isSymbolicLink(child.toPath())) continue
                } catch (_: Throwable) {
                }
                val rel = if (prefix.isEmpty()) name else "$prefix/$name"
                if (child.isDirectory) {
                    visit(child, rel, depth + 1)
                } else if (child.isFile) {
                    result[rel] = child
                }
            }
        }
        visit(root, "", 0)
        return result
    }

    private fun scanRemoteFiles(
        client: WebDavClient,
        remoteGamePath: String,
        isCancelled: () -> Boolean
    ): Map<String, WebDavEntry> {
        val result = LinkedHashMap<String, WebDavEntry>()
        fun visit(remoteDir: String, relPrefix: String, depth: Int) {
            if (depth > MAX_SCAN_DEPTH || isCancelled()) return
            val entries = client.listDirectory(remoteDir, relPrefix) ?: return
            for (entry in entries) {
                if (isCancelled()) return
                if (!isSafeSegment(entry.name) || shouldIgnoreEntry(entry.name)) continue
                if (entry.isDirectory) {
                    visit("$remoteDir/${entry.name}", entry.relativePath, depth + 1)
                } else {
                    result[entry.relativePath] = entry
                }
            }
        }
        visit(remoteGamePath, "", 0)
        return result
    }

    internal fun shouldIgnoreEntry(name: String): Boolean {
        if (name.isEmpty() || name.startsWith(".")) return true
        val lower = name.lowercase(Locale.ROOT)
        if (lower == "screenshots") return true
        if (SaveBackupRestore.isDiagnosticLogFile(lower)) return true
        if (lower.endsWith(".hub-edit.bak") || lower.endsWith(".tmp") || lower.endsWith(".part")) return true
        if (lower.contains(".conflict-")) return true
        return false
    }

    internal fun isSafeSegment(name: String): Boolean =
        name.isNotEmpty() && name != "." && name != ".." && !name.contains('/') && !name.contains('\\')

    private fun safeLocalFile(root: File, relPath: String): File? {
        val parts = relPath.split('/')
        if (parts.any { !isSafeSegment(it) }) return null
        val rootCanonical = root.canonicalFile
        val target = File(rootCanonical, relPath).canonicalFile
        if (!target.path.startsWith(rootCanonical.path + File.separator)) return null
        return target
    }

    private fun uniqueConflictFile(root: File, relPath: String): File {
        val parentRel = relPath.substringBeforeLast('/', "")
        val leaf = relPath.substringAfterLast('/')
        val dot = leaf.lastIndexOf('.')
        val stem = if (dot > 0) leaf.substring(0, dot) else leaf
        val ext = if (dot > 0) leaf.substring(dot) else ""
        val stamp = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())
        val parentDir = if (parentRel.isEmpty()) root else File(root, parentRel)
        var candidate = File(parentDir, "$stem.conflict-$stamp$ext")
        var idx = 2
        while (candidate.exists()) {
            candidate = File(parentDir, "$stem.conflict-$stamp-$idx$ext")
            idx++
        }
        return candidate
    }

    private fun readStableBytes(file: File): ByteArray? {
        return try {
            val lenBefore = file.length()
            val modBefore = file.lastModified()
            val bytes = file.readBytes()
            if (bytes.size.toLong() == lenBefore && file.lastModified() == modBefore) bytes else null
        } catch (_: Throwable) {
            null
        }
    }

    private fun createAutoBackupOrThrow(context: Context, localDir: File) {
        if (!localDir.isDirectory) return
        val files = scanLocalFiles(localDir)
        if (files.isEmpty()) return
        val backup = SaveManagerActivity.backupSavesInDir(context, localDir, localDir.name)
        if (backup == null || !backup.isFile || backup.length() <= 0L) {
            throw IOException("Failed to create local save backup before WebDAV overwrite")
        }
    }

    private fun writeAtomicBytes(target: File, data: ByteArray) {
        val parent = target.parentFile
        if (parent != null && !parent.isDirectory && !parent.mkdirs()) {
            throw IOException("Cannot create directory: $parent")
        }
        val tmp = File(parent, ".${target.name}.${UUID.randomUUID()}.tmp")
        try {
            FileOutputStream(tmp).use { fos ->
                fos.write(data)
                fos.flush()
                try {
                    fos.fd.sync()
                } catch (_: Throwable) {
                }
            }
            if (!tmp.renameTo(target)) {
                if (target.exists() && !target.delete()) {
                    throw IOException("Cannot replace file: $target")
                }
                if (!tmp.renameTo(target)) {
                    throw IOException("Cannot commit file: $target")
                }
            }
        } catch (t: Throwable) {
            tmp.delete()
            throw t
        }
    }

    private fun loadRecords(stateFile: File): MutableMap<String, FileRecord> {
        val out = LinkedHashMap<String, FileRecord>()
        if (!stateFile.isFile) return out
        try {
            val root = JSONObject(stateFile.readText(StandardCharsets.UTF_8))
            val filesObj = root.optJSONObject("files") ?: return out
            val keys = filesObj.keys()
            while (keys.hasNext()) {
                val path = keys.next()
                val obj = filesObj.optJSONObject(path) ?: continue
                val conflictArr = obj.optJSONArray("conflict")
                val conflicts = if (conflictArr != null && conflictArr.length() == 2) {
                    listOf(conflictArr.optString(0), conflictArr.optString(1))
                } else {
                    null
                }
                out[path] = FileRecord(
                    hash = obj.optString("hash", ""),
                    remoteEtag = obj.optString("etag", "").takeIf { it.isNotEmpty() },
                    remoteModified = obj.optString("lastModified", "").takeIf { it.isNotEmpty() },
                    remoteSize = obj.optLong("size", -1L),
                    conflictHashes = conflicts
                )
            }
        } catch (_: Throwable) {
        }
        return out
    }

    private fun saveRecords(stateFile: File, records: Map<String, FileRecord>) {
        val filesObj = JSONObject()
        for ((path, rec) in records) {
            val obj = JSONObject().apply {
                put("hash", rec.hash)
                if (!rec.remoteEtag.isNullOrEmpty()) put("etag", rec.remoteEtag)
                if (!rec.remoteModified.isNullOrEmpty()) put("lastModified", rec.remoteModified)
                if (rec.remoteSize >= 0L) put("size", rec.remoteSize)
                if (rec.conflictHashes != null) {
                    put("conflict", JSONArray(rec.conflictHashes))
                }
            }
            filesObj.put(path, obj)
        }
        val root = JSONObject().put("files", filesObj)
        writeAtomicBytes(stateFile, root.toString().toByteArray(StandardCharsets.UTF_8))
    }

    private fun touchLastSyncTime(context: Context, config: WebDavConfig) {
        try {
            val stored = loadConfig(context)
            if (stored.serverUrl == WebDavClient.normalizeServerUrl(config.serverUrl) &&
                stored.username == config.username.trim()
            ) {
                saveConfig(context, stored.copy(lastSyncTimeMs = System.currentTimeMillis()))
            }
        } catch (_: Throwable) {
        }
    }

    private fun configFile(context: Context): File = File(context.filesDir, CONFIG_FILE_NAME)
    private fun pendingUploadFile(context: Context): File = File(context.filesDir, PENDING_UPLOAD_FILE)

    private fun stateFileFor(context: Context, config: WebDavConfig, gameName: String): File {
        val gameHash = sha256Hex(gameName.toByteArray(StandardCharsets.UTF_8)).take(24)
        return File(File(File(context.filesDir, STATE_DIR_NAME), config.serverFingerprint()), "$gameHash.json")
    }

    private fun sha256Hex(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

    private fun getOrCreateSecretKey(): SecretKey? {
        return try {
            val ks = KeyStore.getInstance("AndroidKeyStore")
            ks.load(null)
            (ks.getKey(KEYSTORE_ALIAS, null) as? SecretKey) ?: run {
                val kg = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore")
                kg.init(
                    KeyGenParameterSpec.Builder(
                        KEYSTORE_ALIAS,
                        KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT
                    )
                        .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                        .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                        .setKeySize(256)
                        .build()
                )
                kg.generateKey()
            }
        } catch (_: Throwable) {
            null
        }
    }

    private fun encryptPassword(plain: String): String {
        if (plain.isEmpty()) return ""
        val key = getOrCreateSecretKey()
        if (key != null) {
            try {
                val cipher = Cipher.getInstance("AES/GCM/NoPadding")
                cipher.init(Cipher.ENCRYPT_MODE, key)
                val iv = cipher.iv
                val ct = cipher.doFinal(plain.toByteArray(StandardCharsets.UTF_8))
                val combined = ByteArray(1 + iv.size + ct.size)
                combined[0] = iv.size.toByte()
                System.arraycopy(iv, 0, combined, 1, iv.size)
                System.arraycopy(ct, 0, combined, 1 + iv.size, ct.size)
                return "ks:" + Base64.getEncoder().encodeToString(combined)
            } catch (_: Throwable) {
            }
        }
        return "b64:" + Base64.getEncoder().encodeToString(plain.toByteArray(StandardCharsets.UTF_8))
    }

    private fun decryptPassword(encoded: String): String {
        if (encoded.isEmpty()) return ""
        return try {
            when {
                encoded.startsWith("ks:") -> {
                    val key = getOrCreateSecretKey() ?: return ""
                    val raw = Base64.getDecoder().decode(encoded.substring(3))
                    if (raw.size < 2) return ""
                    val ivLen = raw[0].toInt() and 0xFF
                    if (raw.size <= 1 + ivLen) return ""
                    val iv = raw.copyOfRange(1, 1 + ivLen)
                    val ct = raw.copyOfRange(1 + ivLen, raw.size)
                    val cipher = Cipher.getInstance("AES/GCM/NoPadding")
                    cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(128, iv))
                    String(cipher.doFinal(ct), StandardCharsets.UTF_8)
                }
                encoded.startsWith("b64:") -> {
                    String(Base64.getDecoder().decode(encoded.substring(4)), StandardCharsets.UTF_8)
                }
                else -> encoded
            }
        } catch (_: Throwable) {
            ""
        }
    }
}
