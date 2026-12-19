package io.github.elfhub

import android.content.Context
import android.os.StatFs
import android.os.SystemClock
import org.json.JSONArray
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.security.MessageDigest
import java.util.Collections
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.TimeoutException
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.atomic.AtomicReference
import java.util.zip.ZipInputStream

data class OnlineCatalogEntry(
    val gameId: String,
    val gameName: String,
    val totalBytes: Long,
    val baseBytes: Long,
    val fileCount: Int,
    val manifestUrl: String,
    val hasCnPatch: Boolean,
    val updatedAt: String
)

data class OnlineManifestEntry(
    val path: String,
    val key: String,
    val size: Long,
    val sha256: String,
    val extract: Boolean
)

data class OnlineManifest(
    val gameName: String,
    val baseName: String,
    val totalBytes: Long,
    val files: List<OnlineManifestEntry>
)

data class OnlineInstallProgress(
    val currentFile: String,
    val fileIndex: Int,
    val fileCount: Int,
    val doneBytes: Long,
    val totalBytes: Long,
    val speedBps: Long,
    val phase: String,
    val extractDoneBytes: Long = 0L,
    val extractTotalBytes: Long = 0L,
    val extractDoneFiles: Int = 0,
    val extractTotalFiles: Int = 0
)

class InstallPausedException : IOException("Paused")
class InstallCancelledException : IOException("Cancelled")

/**
 * Online game installer for ElfHub backed by https://elf.000.moe.
 * Fetches live catalog.json and per-game manifest.json, downloads files concurrently
 * (honoring AppSettings.getDownloadConcurrency), resumes partial downloads via HTTP Range 206,
 * verifies SHA-256 of every file, and safely extracts zip bundles with atomic final install swap.
 */
object OnlineInstaller {
    const val CDN_ROOT = "https://elf.000.moe"
    private const val USER_AGENT = "ElfHub/1.1 (Android)"
    private const val STAGING_MARKER = ".staging_elfhub_v1"
    private const val STAGING_RESUMABLE_MARKER = ".resumable"
    private const val STAGING_CANCELLED_MARKER = ".cancelled"
    private const val MAX_REDIRECTS = 6
    private const val MAX_STALL_RECONNECTS = 64
    private const val PROGRESS_RETRY_RESET_BYTES = 1024L * 1024L
    private const val READ_SLICE_TIMEOUT_MS = 3_000
    private const val TOTAL_READ_TIMEOUT_MS = 45_000L
    private const val CATALOG_TTL_MS = 5L * 60L * 1000L
    enum class StagingDirState { ACTIVE, RESUMABLE, CANCELLED_OR_ORPHAN }

    const val LOW_SPEED_THRESHOLD_BPS = 16L * 1024L
    const val LOW_SPEED_RECOVERY_BPS = 32L * 1024L
    const val LOW_SPEED_RECOVERY_MIN_BYTES = 128L * 1024L
    const val LOW_SPEED_RAMP_UP_GRACE_MS = 5_000L
    const val LOW_SPEED_SAMPLE_WINDOW_MS = 1_000L
    const val DEFAULT_STALL_RECONNECT_DELAY_MS = 400L

    internal class LowSpeedStallException(message: String) : IOException(message)

    class LowSpeedStallDetector(
        private val config: Config = DEFAULT_CONFIG
    ) {
        class Config(
            val lowSpeedThresholdBps: Long = LOW_SPEED_THRESHOLD_BPS,
            val recoverySpeedBps: Long = LOW_SPEED_RECOVERY_BPS,
            val recoveryMinBytes: Long = LOW_SPEED_RECOVERY_MIN_BYTES,
            val rampUpGraceMs: Long = LOW_SPEED_RAMP_UP_GRACE_MS,
            val sampleWindowMs: Long = LOW_SPEED_SAMPLE_WINDOW_MS,
            stallWindowsMs: LongArray = longArrayOf(15_000L, 30_000L, 60_000L)
        ) {
            val stallWindowsMs: LongArray = stallWindowsMs.copyOf()
        }

        companion object {
            @JvmField
            val DEFAULT_CONFIG = Config()
        }

        var consecutiveUnrecoveredStalls: Int = 0
            private set

        var lastConnectionRecovered: Boolean = false
            private set

        private var connectionEnabled: Boolean = false
        private var connectionStartMs: Long = 0L
        private var connectionBytes: Long = 0L
        private var windowStartMs: Long = 0L
        private var windowBytes: Long = 0L
        private var inLowSpeed: Boolean = false
        private var lowSpeedSinceMs: Long = 0L
        private var lowSpeedBytes: Long = 0L
        private var consecutiveHealthyWindows: Int = 0
        private var pendingRecovery: Boolean = false
        private var lastSampleMs: Long = 0L
        private var stallFiredForConnection: Boolean = false

        val isEnabledForCurrentConnection: Boolean
            get() = connectionEnabled

        val currentStallWindowMs: Long
            get() {
                if (!connectionEnabled || consecutiveUnrecoveredStalls >= config.stallWindowsMs.size) {
                    return Long.MAX_VALUE
                }
                return config.stallWindowsMs[consecutiveUnrecoveredStalls]
            }

        fun startConnection(nowMs: Long, enabled: Boolean) {
            connectionEnabled = enabled && consecutiveUnrecoveredStalls < config.stallWindowsMs.size
            connectionStartMs = nowMs
            connectionBytes = 0L
            lastConnectionRecovered = false
            windowStartMs = nowMs
            windowBytes = 0L
            inLowSpeed = false
            lowSpeedSinceMs = 0L
            lowSpeedBytes = 0L
            consecutiveHealthyWindows = 0
            pendingRecovery = false
            lastSampleMs = nowMs
            stallFiredForConnection = false
        }

        fun recordSample(bytesRead: Long, nowMs: Long): Boolean {
            val ts = if (nowMs - lastSampleMs < 0L) lastSampleMs else nowMs
            lastSampleMs = ts
            if (bytesRead > 0L) {
                connectionBytes += bytesRead
                windowBytes += bytesRead
            }
            val sampleWindow = config.sampleWindowMs.coerceAtLeast(1L)
            val windowElapsed = ts - windowStartMs
            if (windowElapsed < sampleWindow) {
                return false
            }

            val windowBps = (windowBytes * 1000L) / windowElapsed
            val windowQualifiesForRecovery = windowBps >= config.recoverySpeedBps &&
                connectionBytes >= config.recoveryMinBytes
            val graceEndMs = connectionStartMs + config.rampUpGraceMs
            var triggered = false
            if (connectionEnabled && !stallFiredForConnection && ts - graceEndMs > 0L) {
                if (!inLowSpeed) {
                    if (windowBps < config.lowSpeedThresholdBps) {
                        inLowSpeed = true
                        if (windowStartMs - graceEndMs < 0L) {
                            lowSpeedSinceMs = graceEndMs
                            lowSpeedBytes = (windowBytes * (ts - graceEndMs)) / windowElapsed
                        } else {
                            lowSpeedSinceMs = windowStartMs
                            lowSpeedBytes = windowBytes
                        }
                        consecutiveHealthyWindows = 0
                        pendingRecovery = false
                    }
                } else {
                    lowSpeedBytes += windowBytes
                    val lowDurationMs = ts - lowSpeedSinceMs
                    val sustainedBps = if (lowDurationMs > 0L) (lowSpeedBytes * 1000L) / lowDurationMs else 0L
                    if (windowBps >= config.lowSpeedThresholdBps) {
                        consecutiveHealthyWindows++
                        if (windowQualifiesForRecovery) {
                            pendingRecovery = true
                        }
                    } else {
                        consecutiveHealthyWindows = 0
                        pendingRecovery = false
                    }
                    if (sustainedBps >= config.lowSpeedThresholdBps || consecutiveHealthyWindows >= 2) {
                        inLowSpeed = false
                        lowSpeedSinceMs = 0L
                        lowSpeedBytes = 0L
                        consecutiveHealthyWindows = 0
                    }
                }
            }

            if (!inLowSpeed) {
                if (!lastConnectionRecovered && (pendingRecovery || windowQualifiesForRecovery)) {
                    lastConnectionRecovered = true
                    consecutiveUnrecoveredStalls = 0
                }
                pendingRecovery = false
            }

            if (connectionEnabled && !stallFiredForConnection && inLowSpeed) {
                val idx = consecutiveUnrecoveredStalls.coerceAtMost(config.stallWindowsMs.size - 1)
                val activeWindowMs = config.stallWindowsMs[idx]
                if (ts - lowSpeedSinceMs >= activeWindowMs) {
                    stallFiredForConnection = true
                    consecutiveUnrecoveredStalls++
                    triggered = true
                }
            }

            windowStartMs = ts
            windowBytes = 0L
            return triggered
        }

        @JvmOverloads
        fun finishConnection(nowMs: Long, finalBytes: Long = 0L) {
            val ts = if (nowMs - lastSampleMs < 0L) lastSampleMs else nowMs
            lastSampleMs = ts
            if (finalBytes > 0L) {
                connectionBytes += finalBytes
            }
            if (!inLowSpeed && !lastConnectionRecovered && connectionBytes >= config.recoveryMinBytes) {
                val elapsed = (ts - connectionStartMs).coerceAtLeast(1L)
                val avgBps = (connectionBytes * 1000L) / elapsed
                if (avgBps >= config.recoverySpeedBps) {
                    lastConnectionRecovered = true
                    consecutiveUnrecoveredStalls = 0
                }
            }
        }
    }

    @Volatile
    @JvmField
    internal var lowSpeedStallConfig: LowSpeedStallDetector.Config = LowSpeedStallDetector.DEFAULT_CONFIG

    @Volatile
    @JvmField
    internal var stallReconnectDelayMs: Long = DEFAULT_STALL_RECONNECT_DELAY_MS

    @Volatile
    @JvmField
    internal var readSliceTimeoutMs: Int = READ_SLICE_TIMEOUT_MS

    @Volatile
    @JvmField
    internal var lowSpeedClockMs: () -> Long = { System.nanoTime() / 1_000_000L }

    @JvmName("resetLowSpeedStallConfigForTests")
    internal fun resetLowSpeedStallConfigForTests() {
        lowSpeedStallConfig = LowSpeedStallDetector.DEFAULT_CONFIG
        stallReconnectDelayMs = DEFAULT_STALL_RECONNECT_DELAY_MS
        readSliceTimeoutMs = READ_SLICE_TIMEOUT_MS
        lowSpeedClockMs = { System.nanoTime() / 1_000_000L }
    }

    private val SHA256_REGEX = Regex("^[0-9a-fA-F]{64}$")
    private val SAFE_GAME_ID_REGEX = Regex("^[a-z0-9_-]+$")
    private val HEX_CHARS = "0123456789abcdef".toCharArray()
    private val activeStagingPaths = ConcurrentHashMap<String, CountDownLatch>()
    private val activeInstallConnsRef = AtomicReference<MutableSet<HttpURLConnection>?>(null)

    private class HttpStatusException(val statusCode: Int, message: String) : IOException(message) {
        fun isPermanentClientError(): Boolean =
            statusCode == 401 || statusCode == 403 || statusCode == 404 || statusCode == 410
    }

    private class FatalDownloadException(message: String) : IOException(message)

    internal fun disconnectConnectionsAsync(conns: MutableSet<HttpURLConnection>) {
        val snapshot = synchronized(conns) { conns.toList() }
        if (snapshot.isEmpty()) return
        Thread({
            for (c in snapshot) {
                runCatching { c.disconnect() }
            }
        }, "ElfHubNetDisconnect").apply { isDaemon = true }.start()
    }

    internal fun disconnectActiveInstallConnections() {
        activeInstallConnsRef.get()?.let { disconnectConnectionsAsync(it) }
    }

    private fun toHexLower(bytes: ByteArray): String {
        val chars = CharArray(bytes.size * 2)
        for (i in bytes.indices) {
            val v = bytes[i].toInt() and 0xFF
            chars[i * 2] = HEX_CHARS[v ushr 4]
            chars[i * 2 + 1] = HEX_CHARS[v and 0x0F]
        }
        return String(chars)
    }

    private class StagingSessionLease(
        val staging: File,
        val canonPath: String,
        val latch: CountDownLatch
    ) {
        private val activeHolders = AtomicInteger(1)
        private val deleteOnLastExit = AtomicBoolean(false)

        fun addHolder() {
            activeHolders.incrementAndGet()
        }

        fun requestDeleteOnExit() {
            deleteOnLastExit.set(true)
        }

        fun releaseHolder() {
            if (activeHolders.decrementAndGet() == 0) {
                if (deleteOnLastExit.get()) {
                    runCatching { AppStorage.trashDirectoryAsync(staging) }
                }
                activeStagingPaths.remove(canonPath, latch)
                latch.countDown()
            }
        }
    }

    fun inspectStagingDir(dir: File): StagingDirState {
        val canon = runCatching { dir.canonicalPath }.getOrNull()
        if (canon != null && activeStagingPaths.containsKey(canon)) {
            return StagingDirState.ACTIVE
        }
        if (File(dir, STAGING_CANCELLED_MARKER).exists()) {
            return StagingDirState.CANCELLED_OR_ORPHAN
        }
        if (File(dir, STAGING_RESUMABLE_MARKER).isFile) {
            return StagingDirState.RESUMABLE
        }
        val rest = dir.name.removePrefix(".staging_")
        if (rest.isNotEmpty() && ElfRuntimeUtils.isBuiltInGameId(rest) && File(dir, STAGING_MARKER).isFile) {
            return StagingDirState.RESUMABLE
        }
        return StagingDirState.CANCELLED_OR_ORPHAN
    }

    /** Seed map so known uploaded games show up immediately before catalog.json finishes fetching. */
    val DEFAULT_ONLINE_GAMES: Map<String, Long> = mapOf(
        "aishimai" to 317_374_787L,
        "beyond" to 1_154_304_289L,
        "biniku" to 2_155_179_159L,
        "biniku_gaiden" to 312_081_147L,
        "datsuijan" to 512_299_930L,
        "datsuijan2" to 1_276_217_739L,
        "datsuijan3" to 3_229_502_265L,
        "doukyuusei" to 713_818_902L,
        "doukyuusei2" to 1_035_104_538L,
        "doushuusei" to 73_725_737L,
        "dragon_knight4" to 2_679_238_701L,
        "elf_wonderland" to 25_374_150L,
        "elle" to 613_339_530L,
        "gatenkei" to 1_737_907_110L,
        "hagesaku" to 163_133_015L,
        "hanatohebi" to 2_019_765_413L,
        "hyakki" to 1_383_472_971L,
        "isaku" to 477_873_033L,
        "kakyuusei" to 924_617_576L,
        "kakyuusei2" to 2_741_523_522L,
        "kawarazakike" to 567_289_820L,
        "kawarazakike2" to 2_495_534_079L,
        "kisaku" to 1_809_900_314L,
        "koihime" to 497_257_781L,
        "maro1" to 1_117_277_989L,
        "maro2" to 1_394_388_810L,
        "maro3" to 1_963_687_028L,
        "ningen_debris" to 2_763_351_667L,
        "nonomura" to 633_695_757L,
        "otto_no_mae" to 1_918_590_206L,
        "raimuiro_jankitan" to 2_101_842_793L,
        "raimuiro_ryuukitan_x" to 2_179_344_617L,
        "raimuiro_senkitan" to 2_139_887_423L,
        "refrain_blue" to 1_535_666_266L,
        "shangrlia" to 29_695_050L,
        "shuusaku" to 969_432_795L,
        "tousaku" to 477_873_033L,
        "words_worth" to 1_775_701_972L,
        "yukinojou" to 1_828_773_153L,
        "yukinojou2" to 1_532_367_821L,
        "yuno" to 1_169_761_781L
    )

    @Volatile
    private var memCatalog: Map<String, OnlineCatalogEntry>? = null
    private val catalogRefreshing = AtomicBoolean(false)
    private val catalogRefreshLock = Any()
    private val pendingCatalogCallbacks = ArrayList<() -> Unit>()
    private val catalogExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "ElfOnlineCatalog").apply { isDaemon = true }
    }

    private fun isSafeManifestRelPath(p: String): Boolean {
        if (p.isEmpty() || p.startsWith("/") || p.endsWith("/") || p.contains("\\") || p.contains('\u0000')) {
            return false
        }
        return p.split('/').none { it.isEmpty() || it == "." || it == ".." }
    }

    fun cdnUrlForGame(gameId: String): String? {
        val clean = gameId.trim().lowercase(Locale.ROOT)
        if (!SAFE_GAME_ID_REGEX.matches(clean)) return null
        return if (ElfRuntimeUtils.isBuiltInGameId(clean)) "$CDN_ROOT/$clean" else null
    }

    // --- Live catalog.json fetch & cache ---

    fun parseCatalog(raw: String): Map<String, OnlineCatalogEntry> {
        val root = JSONObject(raw)
        val out = LinkedHashMap<String, OnlineCatalogEntry>()

        fun parseObj(slugHint: String?, obj: JSONObject) {
            val slug = (obj.optString("gameId").ifBlank {
                obj.optString("id").ifBlank { slugHint.orEmpty() }
            }).trim().lowercase(Locale.ROOT)
            if (slug.isEmpty() || !SAFE_GAME_ID_REGEX.matches(slug)) return
            val gameName = obj.optString("gameName", obj.optString("title", slug))
            val totalBytes = obj.optLong("totalBytes", -1L)
            val baseBytes = obj.optLong("baseBytes", totalBytes).let { if (it > 0L) it else totalBytes }
            val fileCount = obj.optInt("fileCount", 0)
            val manifestUrl = obj.optString("manifestUrl", "$CDN_ROOT/$slug/manifest.json")
            val hasCnPatch = obj.optBoolean("hasCnPatch", obj.optBoolean("hasOnlineCnPatch", false))
            val updatedAt = obj.optString("updatedAt", "")
            out[slug] = OnlineCatalogEntry(
                gameId = slug,
                gameName = gameName,
                totalBytes = totalBytes,
                baseBytes = baseBytes,
                fileCount = fileCount,
                manifestUrl = manifestUrl,
                hasCnPatch = hasCnPatch,
                updatedAt = updatedAt
            )
        }

        val gamesRaw = root.opt("games")
        when (gamesRaw) {
            is JSONObject -> {
                val keys = gamesRaw.keys()
                while (keys.hasNext()) {
                    val k = keys.next()
                    gamesRaw.optJSONObject(k)?.let { parseObj(k, it) }
                }
            }
            is JSONArray -> {
                for (i in 0 until gamesRaw.length()) {
                    gamesRaw.optJSONObject(i)?.let { parseObj(null, it) }
                }
            }
        }
        return out
    }

    fun fetchCatalog(): Pair<String, Map<String, OnlineCatalogEntry>> {
        val url = "$CDN_ROOT/catalog.json"
        var lastErr: Exception? = null
        for (attempt in 0 until 2) {
            var conn: HttpURLConnection? = null
            try {
                conn = openConnection(url, readTimeoutMs = 15_000)
                val code = conn.responseCode
                if (code != HttpURLConnection.HTTP_OK) {
                    throw IOException("Catalog HTTP $code")
                }
                val raw = conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
                val parsed = parseCatalog(raw)
                return raw to parsed
            } catch (e: Exception) {
                lastErr = e
                if (attempt < 1) {
                    runCatching { Thread.sleep(800L) }
                }
            } finally {
                conn?.disconnect()
            }
        }
        throw IOException("Failed to fetch online catalog: ${lastErr?.message}", lastErr)
    }

    private fun loadCachedCatalogMap(context: Context): Map<String, OnlineCatalogEntry> {
        memCatalog?.let { return it }
        val raw = AppSettings.getOnlineCatalogJson(context) ?: return emptyMap()
        val parsed = runCatching { parseCatalog(raw) }.getOrDefault(emptyMap())
        memCatalog = parsed
        return parsed
    }

    fun getCachedCatalogEntry(context: Context, slug: String): OnlineCatalogEntry? {
        val clean = slug.trim().lowercase(Locale.ROOT)
        if (clean.isEmpty()) return null
        return loadCachedCatalogMap(context)[clean]
    }

    fun hasOnlineBase(context: Context, gameId: String): Boolean {
        val clean = gameId.trim().lowercase(Locale.ROOT)
        if (clean.isEmpty()) return false
        return getCachedCatalogEntry(context, clean) != null || clean in DEFAULT_ONLINE_GAMES
    }

    fun hasOnlineCnPatch(context: Context, gameId: String): Boolean {
        val clean = gameId.trim().lowercase(Locale.ROOT)
        if (clean.isEmpty()) return false
        return getCachedCatalogEntry(context, clean)?.hasCnPatch == true
    }

    fun onlineBaseSizeBytes(context: Context, gameId: String): Long {
        val clean = gameId.trim().lowercase(Locale.ROOT)
        if (clean.isEmpty()) return -1L
        val catalogEntry = getCachedCatalogEntry(context, clean)
        val catalogSize = catalogEntry?.let { if (it.baseBytes > 0L) it.baseBytes else it.totalBytes } ?: -1L
        if (catalogSize > 0L) return catalogSize
        cdnUrlForGame(clean)?.let { cdn ->
            val cached = AppSettings.getCachedBaseGameSize(context, cdn)
            if (cached > 0L) return cached
        }
        return DEFAULT_ONLINE_GAMES[clean] ?: -1L
    }

    fun refreshCatalogAsync(
        context: Context,
        force: Boolean = false,
        onUpdated: (() -> Unit)? = null
    ) {
        val appCtx = context.applicationContext
        val now = System.currentTimeMillis()
        val lastTs = AppSettings.getOnlineCatalogTimestamp(appCtx)
        if (!force && memCatalog != null && lastTs > 0L && now - lastTs < CATALOG_TTL_MS) {
            return
        }
        val shouldStart = synchronized(catalogRefreshLock) {
            if (onUpdated != null) {
                pendingCatalogCallbacks.add(onUpdated)
            }
            catalogRefreshing.compareAndSet(false, true)
        }
        if (!shouldStart) return
        catalogExecutor.execute {
            var succeeded = false
            try {
                val (raw, parsed) = fetchCatalog()
                memCatalog = parsed
                AppSettings.setOnlineCatalogCache(appCtx, raw, System.currentTimeMillis())
                val sizesToCache = HashMap<String, Long>(parsed.size)
                for ((slug, item) in parsed) {
                    val sz = if (item.baseBytes > 0L) item.baseBytes else item.totalBytes
                    if (sz > 0L) {
                        sizesToCache["$CDN_ROOT/$slug"] = sz
                    }
                }
                AppSettings.setCachedBaseGameSizes(appCtx, sizesToCache)
                succeeded = true
            } catch (_: Throwable) {
            } finally {
                val callbacks = synchronized(catalogRefreshLock) {
                    catalogRefreshing.set(false)
                    val copy = pendingCatalogCallbacks.toList()
                    pendingCatalogCallbacks.clear()
                    copy
                }
                if (succeeded) {
                    for (cb in callbacks) {
                        runCatching { cb.invoke() }
                    }
                }
            }
        }
    }

    // --- Manifest & patch classification ---

    fun isOnlineCnPatchEntry(entry: OnlineManifestEntry): Boolean {
        if (!entry.extract) return false
        val name = entry.path.substringAfterLast('/').lowercase(Locale.ROOT)
        return name == "patch_cn.zip" || name == "cn_patch.zip" || name.contains("cn_patch")
    }

    fun findOnlineCnPatchEntries(manifest: OnlineManifest): List<OnlineManifestEntry> =
        manifest.files.filter(::isOnlineCnPatchEntry)

    fun baseInstallEntries(manifest: OnlineManifest): List<OnlineManifestEntry> =
        manifest.files.filterNot(::isOnlineCnPatchEntry)

    fun baseInstallTotalBytes(manifest: OnlineManifest): Long =
        baseInstallEntries(manifest).sumOf { it.size }

    fun downloadAndVerifyPatchZip(
        cdnBase: String,
        entry: OnlineManifestEntry,
        destZip: File,
        cancelled: AtomicBoolean,
        activeConnections: MutableSet<HttpURLConnection>? = null,
        onProgress: (doneBytes: Long, totalBytes: Long, phase: String) -> Unit
    ) {
        val conns = activeConnections ?: Collections.synchronizedSet(HashSet())
        fun checkAbort() {
            if (cancelled.get()) {
                disconnectConnectionsAsync(conns)
                throw InstallCancelledException()
            }
        }
        destZip.parentFile?.mkdirs()
        val partFile = File(destZip.parentFile, "${destZip.name}.part")
        val encodedKey = entry.key.split("/").joinToString("/") {
            URLEncoder.encode(it, "UTF-8").replace("+", "%20")
        }
        val fileUrl = "${cdnBase.trimEnd('/')}/files/$encodedKey"
        try {
            val inlineSha = downloadWithResume(
                url = fileUrl,
                partFile = partFile,
                expectedSize = entry.size,
                checkAbort = ::checkAbort,
                activeConnections = conns
            ) { done, _ ->
                onProgress(done.coerceAtMost(entry.size), entry.size, "download")
            }
            checkAbort()
            onProgress(entry.size, entry.size, "verify")
            val actualSha = inlineSha ?: sha256Hex(partFile, ::checkAbort)
            if (actualSha != entry.sha256) {
                partFile.delete()
                throw IOException("SHA-256 mismatch for ${entry.path}")
            }
            if (destZip.exists()) destZip.delete()
            if (!partFile.renameTo(destZip)) {
                partFile.copyTo(destZip, overwrite = true, bufferSize = 256 * 1024)
                partFile.delete()
            }
        } finally {
            if (cancelled.get()) {
                disconnectConnectionsAsync(conns)
            }
        }
    }

    fun extractVerifiedZip(zipFile: File, destDir: File, cancelled: AtomicBoolean) {
        extractZipSafe(
            zipFile = zipFile,
            destDir = destDir,
            checkAbort = {
                if (cancelled.get()) throw InstallCancelledException()
            }
        )
    }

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

    fun formatSpeed(bps: Long): String {
        if (bps <= 0L) return "0 KB/s"
        val kb = 1024.0
        val mb = kb * 1024.0
        return when {
            bps >= mb -> String.format(Locale.US, "%.1f MB/s", bps / mb)
            else -> String.format(Locale.US, "%.0f KB/s", bps / kb)
        }
    }

    fun fetchManifest(
        cdnBaseUrl: String,
        checkAbort: (() -> Unit)? = null,
        activeConnections: MutableSet<HttpURLConnection>? = null
    ): OnlineManifest {
        val url = "${cdnBaseUrl.trimEnd('/')}/manifest.json"
        var lastErr: Exception? = null
        for (attempt in 0 until 3) {
            checkAbort?.invoke()
            var conn: HttpURLConnection? = null
            try {
                conn = openConnection(
                    url = url,
                    readTimeoutMs = 20_000,
                    activeConnections = activeConnections,
                    checkAbort = checkAbort
                )
                checkAbort?.invoke()
                val code = conn.responseCode
                if (code != HttpURLConnection.HTTP_OK) {
                    throw HttpStatusException(code, "Manifest HTTP $code")
                }
                val raw = conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
                checkAbort?.invoke()
                return parseManifest(raw)
            } catch (e: InstallPausedException) {
                throw e
            } catch (e: InstallCancelledException) {
                throw e
            } catch (e: HttpStatusException) {
                checkAbort?.invoke()
                if (e.isPermanentClientError()) {
                    throw IOException("Failed to fetch online manifest: ${e.message}", e)
                }
                lastErr = e
                if (attempt < 2) {
                    try {
                        Thread.sleep(1000L * (attempt + 1))
                    } catch (_: InterruptedException) {
                        Thread.currentThread().interrupt()
                        checkAbort?.invoke()
                        throw InstallCancelledException()
                    }
                }
            } catch (e: Exception) {
                checkAbort?.invoke()
                lastErr = e
                if (attempt < 2) {
                    try {
                        Thread.sleep(1000L * (attempt + 1))
                    } catch (_: InterruptedException) {
                        Thread.currentThread().interrupt()
                        checkAbort?.invoke()
                        throw InstallCancelledException()
                    }
                }
            } finally {
                conn?.let { c ->
                    activeConnections?.remove(c)
                    runCatching { c.disconnect() }
                }
            }
        }
        throw IOException("Failed to fetch online manifest: ${lastErr?.message}", lastErr)
    }

    fun parseManifest(raw: String): OnlineManifest {
        val root = JSONObject(raw)
        val gameName = root.optString("gameName", "ElfHub")
        val baseName = root.optString("baseName", "")
        val arr = root.getJSONArray("files")
        val list = ArrayList<OnlineManifestEntry>(arr.length())
        var sum = 0L
        for (i in 0 until arr.length()) {
            val obj = arr.getJSONObject(i)
            val path = obj.getString("path").trim()
            val key = obj.getString("key").trim()
            val size = obj.getLong("size")
            val sha = obj.getString("sha256").trim().lowercase(Locale.ROOT)
            val extract = obj.optBoolean("extract", false)
            if (!isSafeManifestRelPath(path)) {
                throw IOException("Unsafe manifest path: $path")
            }
            if (!isSafeManifestRelPath(key)) {
                throw IOException("Unsafe manifest key: $key")
            }
            if (size < 0L || !SHA256_REGEX.matches(sha)) {
                throw IOException("Invalid manifest entry: $path")
            }
            sum += size
            list.add(OnlineManifestEntry(path, key, size, sha, extract))
        }
        val total = root.optLong("totalBytes", sum).takeIf { it > 0L } ?: sum
        return OnlineManifest(gameName, baseName, total, list)
    }

    fun installGame(
        context: Context,
        gameId: String,
        paused: AtomicBoolean,
        cancelled: AtomicBoolean,
        onProgress: (OnlineInstallProgress) -> Unit
    ): File {
        val cleanGameId = gameId.trim().lowercase(Locale.ROOT)
        if (!SAFE_GAME_ID_REGEX.matches(cleanGameId)) {
            throw IOException("Invalid game ID: $gameId")
        }
        val cdnBase = cdnUrlForGame(cleanGameId)
            ?: throw IOException("Online install is not available for $gameId yet")

        fun checkAbort() {
            if (cancelled.get()) throw InstallCancelledException()
            if (paused.get()) throw InstallPausedException()
        }

        val activeConnections = Collections.synchronizedSet(HashSet<HttpURLConnection>())
        activeInstallConnsRef.set(activeConnections)
        try {
            checkAbort()
            val manifest = fetchManifest(
                cdnBaseUrl = cdnBase,
                checkAbort = ::checkAbort,
                activeConnections = activeConnections
            )
            checkAbort()
            val baseFiles = baseInstallEntries(manifest)
            val baseTotalBytes = baseInstallTotalBytes(manifest)
            AppSettings.setCachedBaseGameSize(context, cdnBase, baseTotalBytes)

            val gamesDir = AppStorage.gamesDir(context)
            gamesDir.mkdirs()
            val gamesCanonPrefix = gamesDir.canonicalPath + File.separator

            val lease = acquireSessionStagingDir(gamesDir, gamesCanonPrefix, cleanGameId, ::checkAbort)
            try {
                return installGameInStaging(
                    context = context,
                    cleanGameId = cleanGameId,
                    cdnBase = cdnBase,
                    gamesDir = gamesDir,
                    gamesCanonPrefix = gamesCanonPrefix,
                    lease = lease,
                    baseFiles = baseFiles,
                    baseTotalBytes = baseTotalBytes,
                    paused = paused,
                    cancelled = cancelled,
                    activeConnections = activeConnections,
                    onProgress = onProgress
                )
            } finally {
                lease.releaseHolder()
            }
        } finally {
            activeInstallConnsRef.compareAndSet(activeConnections, null)
        }
    }

    private fun acquireSessionStagingDir(
        gamesDir: File,
        gamesCanonPrefix: String,
        cleanGameId: String,
        checkAbort: () -> Unit
    ): StagingSessionLease {
        val prefix = ".staging_${cleanGameId}_"
        val legacyName = ".staging_$cleanGameId"

        // If a previous session's background workers are still winding down after Pause/Cancel,
        // wait briefly for their lease latch to release before reusing or creating a staging dir.
        val waitDeadlineMs = SystemClock.elapsedRealtime() + 5000L
        while (true) {
            checkAbort()
            val windingDownLatch = gamesDir.listFiles()
                ?.firstNotNullOfOrNull { d ->
                    if (!d.isDirectory || (d.name != legacyName && !d.name.startsWith(prefix))) {
                        null
                    } else {
                        runCatching { d.canonicalPath }.getOrNull()?.let { activeStagingPaths[it] }
                    }
                }
            if (windingDownLatch == null) break
            val remaining = waitDeadlineMs - SystemClock.elapsedRealtime()
            if (remaining <= 0L) {
                throw IOException("Previous download workers are still stopping; please retry in a moment")
            }
            try {
                windingDownLatch.await(minOf(100L, remaining), TimeUnit.MILLISECONDS)
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
                checkAbort()
                throw InstallCancelledException()
            }
        }

        val sessionStaging = File(gamesDir, ".staging_${cleanGameId}_${System.nanoTime()}")
        val sessionCanonPath = sessionStaging.canonicalPath
        if (!sessionCanonPath.startsWith(gamesCanonPrefix)) {
            throw IOException("Unsafe staging directory: ${sessionStaging.path}")
        }
        val sessionLatch = CountDownLatch(1)
        if (activeStagingPaths.putIfAbsent(sessionCanonPath, sessionLatch) != null) {
            throw IOException("Staging directory already active: ${sessionStaging.name}")
        }

        val resumableCandidate = gamesDir.listFiles()
            ?.filter { d ->
                d.isDirectory &&
                    (d.name == legacyName || d.name.startsWith(prefix)) &&
                    runCatching { d.canonicalPath }.getOrNull()?.let { !activeStagingPaths.containsKey(it) } == true &&
                    !File(d, STAGING_CANCELLED_MARKER).exists() &&
                    (File(d, STAGING_RESUMABLE_MARKER).isFile ||
                        (d.name == legacyName && File(d, STAGING_MARKER).isFile))
            }
            ?.maxByOrNull { it.lastModified() }
        if (resumableCandidate != null) {
            val candPath = runCatching { resumableCandidate.canonicalPath }.getOrNull()
            val claimLatch = CountDownLatch(1)
            if (candPath != null && activeStagingPaths.putIfAbsent(candPath, claimLatch) == null) {
                try {
                    // Keep .resumable intact across reuse so any non-cancelled failure (ENOSPC,
                    // game running, network error, renameTo failure) never orphans staging progress.
                    if (resumableCandidate.renameTo(sessionStaging)) {
                        runCatching {
                            val resMarker = File(sessionStaging, STAGING_RESUMABLE_MARKER)
                            if (!resMarker.isFile) resMarker.writeText("resumable\n")
                        }
                    }
                } finally {
                    activeStagingPaths.remove(candPath, claimLatch)
                    claimLatch.countDown()
                }
            }
        }
        return StagingSessionLease(sessionStaging, sessionCanonPath, sessionLatch)
    }

    private fun installGameInStaging(
        context: Context,
        cleanGameId: String,
        cdnBase: String,
        gamesDir: File,
        gamesCanonPrefix: String,
        lease: StagingSessionLease,
        baseFiles: List<OnlineManifestEntry>,
        baseTotalBytes: Long,
        paused: AtomicBoolean,
        cancelled: AtomicBoolean,
        activeConnections: MutableSet<HttpURLConnection>,
        onProgress: (OnlineInstallProgress) -> Unit
    ): File {
        val staging = lease.staging
        fun checkAbort() {
            if (cancelled.get()) throw InstallCancelledException()
            if (paused.get()) throw InstallPausedException()
        }

        fun markStagingResumable() {
            if (!cancelled.get() && staging.isDirectory && !File(staging, STAGING_CANCELLED_MARKER).exists()) {
                runCatching { File(staging, STAGING_RESUMABLE_MARKER).writeText("resumable\n") }
            }
        }

        fun scheduleCancelledCleanup() {
            runCatching { File(staging, STAGING_RESUMABLE_MARKER).delete() }
            if (staging.isDirectory) {
                runCatching { File(staging, STAGING_CANCELLED_MARKER).writeText("cancelled\n") }
            }
            lease.requestDeleteOnExit()
        }

        // Inspect only top-level staging entries (+ nested manifest files) instead of walkTopDown()
        // so resuming games with 30,000+ loose extracted files avoids 60,000+ FUSE syscalls.
        var existingStagedBytes = 0L
        var hasPendingZip = false
        var hasNonDotSubdir = false
        if (staging.isDirectory) {
            val manifestTopLevelNames = HashSet<String>(baseFiles.size)
            val manifestTopLevelDirs = HashSet<String>()
            for (entry in baseFiles) {
                if (!entry.extract) {
                    val slash = entry.path.indexOf('/')
                    if (slash < 0) {
                        manifestTopLevelNames.add(entry.path)
                    } else {
                        manifestTopLevelDirs.add(entry.path.substring(0, slash))
                    }
                }
            }
            staging.listFiles()?.forEach { f ->
                checkAbort()
                val name = f.name
                if (name == STAGING_MARKER ||
                    name == STAGING_RESUMABLE_MARKER ||
                    name == STAGING_CANCELLED_MARKER ||
                    name == ".nomedia"
                ) {
                    return@forEach
                }
                if (name.startsWith(".pending_") && name.endsWith(".zip")) {
                    if (f.isFile) {
                        hasPendingZip = true
                        existingStagedBytes = ArchiveExtractor.saturatingAddBytes(
                            existingStagedBytes,
                            f.length().coerceAtLeast(0L)
                        )
                    }
                } else if (name.endsWith(".part") || name in manifestTopLevelNames) {
                    if (f.isFile) {
                        existingStagedBytes = ArchiveExtractor.saturatingAddBytes(
                            existingStagedBytes,
                            f.length().coerceAtLeast(0L)
                        )
                    }
                } else if (!hasNonDotSubdir && !name.startsWith(".") && name !in manifestTopLevelDirs && f.isDirectory) {
                    hasNonDotSubdir = true
                }
            }
            for (entry in baseFiles) {
                if (!entry.extract && '/' in entry.path) {
                    checkAbort()
                    val target = File(staging, entry.path)
                    if (target.isFile) {
                        existingStagedBytes = ArchiveExtractor.saturatingAddBytes(
                            existingStagedBytes,
                            target.length().coerceAtLeast(0L)
                        )
                    } else {
                        val part = File(target.parentFile, "${target.name}.part")
                        if (part.isFile) {
                            existingStagedBytes = ArchiveExtractor.saturatingAddBytes(
                                existingStagedBytes,
                                part.length().coerceAtLeast(0L)
                            )
                        }
                    }
                }
            }
        }
        val resumingPartialPhase2Extract = hasPendingZip && hasNonDotSubdir

        val stat = StatFs(gamesDir.absolutePath)
        // Account for 2 * zipBytes for extract=true entries (downloaded archive + extracted payload),
        // skipping already-extracted archives and partially-extracted Phase 2 resume payloads.
        var remainingBaseBytes = 0L
        var remainingExtractZipBytes = 0L
        for ((entryIdx, entry) in baseFiles.withIndex()) {
            val sz = entry.size.coerceAtLeast(0L)
            if (entry.extract && staging.isDirectory) {
                val extractMarker = File(staging, ".extracted_${entryIdx}_${entry.sha256.take(16)}.ok")
                if (extractMarker.isFile) continue
                remainingBaseBytes = ArchiveExtractor.saturatingAddBytes(remainingBaseBytes, sz)
                val pendingZip = File(staging, ".pending_${entryIdx}_${entry.sha256.take(16)}.zip")
                if (!(resumingPartialPhase2Extract && pendingZip.isFile)) {
                    remainingExtractZipBytes = ArchiveExtractor.saturatingAddBytes(remainingExtractZipBytes, sz)
                }
            } else {
                remainingBaseBytes = ArchiveExtractor.saturatingAddBytes(remainingBaseBytes, sz)
                if (entry.extract) {
                    remainingExtractZipBytes = ArchiveExtractor.saturatingAddBytes(remainingExtractZipBytes, sz)
                }
            }
        }
        val requiredTotal = ArchiveExtractor.saturatingAddBytes(remainingBaseBytes, remainingExtractZipBytes)
        val needed = ArchiveExtractor.saturatingAddBytes(
            (requiredTotal - existingStagedBytes).coerceAtLeast(0L),
            128L * 1024L * 1024L
        )
        if (stat.availableBytes < needed) {
            markStagingResumable()
            val lctx = AppSettings.wrapThemeContext(context)
            throw IOException(
                GamepadBridge.tr(
                    lctx,
                    "存储空间不足：还需约 ${formatSize(needed)}，当前可用 ${formatSize(stat.availableBytes)}",
                    "空き容量が不足しています：あと約 ${formatSize(needed)} 必要（空き ${formatSize(stat.availableBytes)}）",
                    "Insufficient storage: need ~${formatSize(needed)}, available ${formatSize(stat.availableBytes)}"
                )
            )
        }

        staging.mkdirs()
        val stagingMarker = File(staging, STAGING_MARKER)
        if (!stagingMarker.isFile) {
            stagingMarker.writeText("v=1\n")
        }
        markStagingResumable()

        val totalBytes = baseTotalBytes
        val fileCount = baseFiles.size
        val completedFiles = AtomicInteger(0)
        val totalDoneBytes = AtomicLong(0L)
        val windowStartMs = AtomicLong(SystemClock.elapsedRealtime())
        val windowBytes = AtomicLong(0L)
        val lastSpeedBps = AtomicLong(0L)
        val lastReportMs = AtomicLong(0L)
        val reportLock = Any()

        fun reportProgress(currentFile: String, phase: String, deltaBytes: Long = 0L, force: Boolean = false) {
            if (deltaBytes > 0L) windowBytes.addAndGet(deltaBytes)
            val now = SystemClock.elapsedRealtime()
            if (!force && now - lastReportMs.get() < 250L) return
            synchronized(reportLock) {
                if (!force && now - lastReportMs.get() < 250L) return
                lastReportMs.set(now)
                val dt = now - windowStartMs.get()
                if (dt >= 750L) {
                    val wb = windowBytes.getAndSet(0L)
                    lastSpeedBps.set((wb * 1000L) / dt.coerceAtLeast(1L))
                    windowStartMs.set(now)
                }
                val sum = totalDoneBytes.get().coerceIn(0L, totalBytes)
                val idx = completedFiles.get().coerceIn(0, fileCount).let { if (it < fileCount) it + 1 else fileCount }
                onProgress(
                    OnlineInstallProgress(
                        currentFile = currentFile,
                        fileIndex = idx,
                        fileCount = fileCount,
                        doneBytes = sum,
                        totalBytes = totalBytes,
                        speedBps = if (phase == "download") lastSpeedBps.get() else 0L,
                        phase = phase
                    )
                )
            }
        }

        val concurrency = AppSettings.getDownloadConcurrency(context)
            .coerceIn(1, baseFiles.size.coerceAtLeast(1))
        val pool = Executors.newFixedThreadPool(concurrency)
        val failure = AtomicReference<Throwable?>(null)
        val stopWorkers = AtomicBoolean(false)
        val abortDispatched = AtomicBoolean(false)
        val taskStartedFlags = ArrayList<AtomicBoolean>(baseFiles.size)

        fun triggerImmediateAbort() {
            if (abortDispatched.compareAndSet(false, true)) {
                stopWorkers.set(true)
                pool.shutdownNow()
                val snapshot = synchronized(activeConnections) { activeConnections.toList() }
                for (c in snapshot) {
                    runCatching { c.disconnect() }
                }
            }
        }

        // Phase 1: Download & SHA-256 verify all entries concurrently (largest files first for optimal overlap).
        try {
            val downloadOrder = baseFiles.withIndex().sortedByDescending { it.value.size }
            val futures = downloadOrder.map { (entryIdx, entry) ->
                val started = AtomicBoolean(false)
                taskStartedFlags.add(started)
                lease.addHolder()
                try {
                    pool.submit {
                        if (!started.compareAndSet(false, true)) return@submit
                        try {
                            if (stopWorkers.get()) return@submit
                            checkAbort()
                            var lastEntryBytes = 0L
                            val alreadyDone = downloadAndVerifyEntry(
                                cdnBase = cdnBase,
                                staging = staging,
                                entryIndex = entryIdx,
                                entry = entry,
                                checkAbort = {
                                    if (stopWorkers.get()) throw InstallCancelledException()
                                    checkAbort()
                                },
                                activeConnections = activeConnections,
                                onFileProgress = { bytesInFile, delta, phase ->
                                    val clamped = bytesInFile.coerceIn(0L, entry.size)
                                    val diff = clamped - lastEntryBytes
                                    if (diff != 0L) {
                                        lastEntryBytes = clamped
                                        totalDoneBytes.addAndGet(diff)
                                    }
                                    reportProgress(entry.path, phase, delta, force = phase != "download")
                                }
                            )
                            val remainingDiff = entry.size - lastEntryBytes
                            if (remainingDiff != 0L) {
                                lastEntryBytes = entry.size
                                totalDoneBytes.addAndGet(remainingDiff)
                            }
                            if (!entry.extract || alreadyDone) {
                                completedFiles.incrementAndGet()
                            }
                            reportProgress(entry.path, "download", force = true)
                        } catch (t: Throwable) {
                            failure.compareAndSet(null, t)
                            stopWorkers.set(true)
                        } finally {
                            lease.releaseHolder()
                        }
                    }
                } catch (t: Throwable) {
                    if (started.compareAndSet(false, true)) {
                        lease.releaseHolder()
                    }
                    throw t
                }
            }
            var idx = 0
            while (idx < futures.size) {
                if (paused.get() || cancelled.get() || stopWorkers.get()) {
                    triggerImmediateAbort()
                    break
                }
                try {
                    futures[idx].get(100L, TimeUnit.MILLISECONDS)
                    idx++
                } catch (_: TimeoutException) {
                    // Re-check abort flags promptly so Pause/Cancel interrupts immediately.
                } catch (_: Throwable) {
                    idx++
                }
            }
            if (paused.get() || cancelled.get() || stopWorkers.get()) {
                triggerImmediateAbort()
            }
            val drainDeadline = SystemClock.elapsedRealtime() + 2000L
            for (f in futures) {
                if (f.isDone) continue
                val remainingMs = drainDeadline - SystemClock.elapsedRealtime()
                if (remainingMs <= 0L) {
                    f.cancel(true)
                    continue
                }
                try {
                    f.get(remainingMs, TimeUnit.MILLISECONDS)
                } catch (_: Throwable) {
                }
            }
        } finally {
            triggerImmediateAbort()
            runCatching { pool.awaitTermination(3000L, TimeUnit.MILLISECONDS) }
            // Release lease holders ONLY for queued tasks that never started; any worker thread
            // that is still running will release its own holder in its own finally block.
            for (started in taskStartedFlags) {
                if (started.compareAndSet(false, true)) {
                    lease.releaseHolder()
                }
            }
        }

        if (cancelled.get()) {
            scheduleCancelledCleanup()
            throw InstallCancelledException()
        }
        if (paused.get()) {
            markStagingResumable()
            throw InstallPausedException()
        }
        failure.get()?.let { err ->
            if (err is InstallCancelledException) {
                scheduleCancelledCleanup()
                throw err
            }
            if (err is InstallPausedException) {
                markStagingResumable()
                throw err
            }
            markStagingResumable()
            throw (err as? Exception) ?: IOException(err.message ?: "Download error", err)
        }

        // Phase 2: Extract verified zip bundles sequentially in manifest order.
        try {
            AppStorage.ensureNoMedia(staging)
            for ((entryIdx, entry) in baseFiles.withIndex()) {
                if (!entry.extract) continue
                checkAbort()
                val extractMarker = File(staging, ".extracted_${entryIdx}_${entry.sha256.take(16)}.ok")
                if (extractMarker.isFile) continue
                val pendingZip = File(staging, ".pending_${entryIdx}_${entry.sha256.take(16)}.zip")
                if (!pendingZip.isFile) {
                    throw IOException("Missing verified archive for extraction: ${entry.path}")
                }
                val extStartMs = SystemClock.elapsedRealtime()
                var extWindowStartMs = extStartMs
                var extWindowLastBytes = 0L
                var extLastReportMs = 0L
                var extSpeedBps = 0L
                var lastExtDoneBytes = 0L
                var lastExtTotalBytes = 0L
                var lastExtDoneFiles = 0
                var lastExtTotalFiles = 0

                fun emitExtractProgress(
                    extDoneBytes: Long,
                    extTotalBytes: Long,
                    extDoneFiles: Int,
                    extTotalFiles: Int,
                    force: Boolean
                ) {
                    lastExtDoneBytes = extDoneBytes
                    lastExtTotalBytes = extTotalBytes
                    lastExtDoneFiles = extDoneFiles
                    lastExtTotalFiles = extTotalFiles
                    val now = SystemClock.elapsedRealtime()
                    if (!force && now - extLastReportMs < 200L) return
                    extLastReportMs = now
                    val dt = now - extWindowStartMs
                    if (dt >= 500L) {
                        val delta = (extDoneBytes - extWindowLastBytes).coerceAtLeast(0L)
                        extSpeedBps = (delta * 1000L) / dt.coerceAtLeast(1L)
                        extWindowLastBytes = extDoneBytes
                        extWindowStartMs = now
                    } else if (extDoneBytes > 0L && now > extStartMs) {
                        extSpeedBps = (extDoneBytes * 1000L) / (now - extStartMs).coerceAtLeast(1L)
                    }
                    val idx = completedFiles.get().coerceIn(0, fileCount).let { if (it < fileCount) it + 1 else fileCount }
                    onProgress(
                        OnlineInstallProgress(
                            currentFile = entry.path,
                            fileIndex = idx,
                            fileCount = fileCount,
                            doneBytes = totalDoneBytes.get().coerceIn(0L, baseTotalBytes),
                            totalBytes = baseTotalBytes,
                            speedBps = extSpeedBps,
                            phase = "extract",
                            extractDoneBytes = extDoneBytes,
                            extractTotalBytes = extTotalBytes,
                            extractDoneFiles = extDoneFiles,
                            extractTotalFiles = extTotalFiles
                        )
                    )
                }

                emitExtractProgress(0L, 0L, 0, 0, force = true)
                extractZipSafe(
                    zipFile = pendingZip,
                    destDir = staging,
                    checkAbort = ::checkAbort,
                    skipPreflightFullSize = resumingPartialPhase2Extract,
                    onProgress = { extDoneBytes, extTotalBytes, extDoneFiles, extTotalFiles ->
                        emitExtractProgress(extDoneBytes, extTotalBytes, extDoneFiles, extTotalFiles, force = false)
                    }
                )
                pendingZip.delete()
                extractMarker.writeText("ok\n")
                completedFiles.incrementAndGet()
                emitExtractProgress(
                    extDoneBytes = if (lastExtTotalBytes > 0L) lastExtTotalBytes else lastExtDoneBytes,
                    extTotalBytes = lastExtTotalBytes,
                    extDoneFiles = if (lastExtTotalFiles > 0) lastExtTotalFiles else lastExtDoneFiles,
                    extTotalFiles = lastExtTotalFiles,
                    force = true
                )
            }
            checkAbort()
        } catch (e: InstallCancelledException) {
            scheduleCancelledCleanup()
            throw e
        } catch (e: InstallPausedException) {
            markStagingResumable()
            throw e
        } catch (t: Throwable) {
            markStagingResumable()
            throw t
        }

        // Validate final commit preconditions BEFORE deleting staging/resumable markers.
        if (ElfRuntimeUtils.isGameProcessRunning(context) && AppSettings.getRunningGameId(context) == cleanGameId) {
            markStagingResumable()
            val lctx = AppSettings.wrapThemeContext(context)
            throw IOException(
                GamepadBridge.tr(
                    lctx,
                    "该游戏正在后台运行，请先退出游戏后再完成安装",
                    "このゲームは実行中です。インストールを完了する前にゲームを終了してください",
                    "This game is currently running. Please exit the game before finishing installation."
                )
            )
        }

        val finalDir = File(gamesDir, cleanGameId)
        if (!finalDir.canonicalPath.startsWith(gamesCanonPrefix)) {
            markStagingResumable()
            throw IOException("Unsafe install directory: ${finalDir.path}")
        }
        var backupOld: File? = null
        if (finalDir.exists()) {
            val candidate = File(gamesDir, ".import_old_${System.currentTimeMillis()}_$cleanGameId")
            if (!finalDir.renameTo(candidate)) {
                markStagingResumable()
                throw IOException("Cannot back up existing $cleanGameId; existing installation preserved")
            }
            backupOld = candidate
        }
        if (!staging.renameTo(finalDir)) {
            backupOld?.let { old ->
                if (!finalDir.exists()) old.renameTo(finalDir)
            }
            markStagingResumable()
            throw IOException("Failed to finalize install directory: ${finalDir.absolutePath}")
        }

        // Only remove staging metadata files after the final directory swap has succeeded.
        // Check name BEFORE f.isFile to avoid FUSE stat() calls on non-marker entries.
        finalDir.listFiles()?.forEach { f ->
            val name = f.name
            if ((name == STAGING_MARKER ||
                name == STAGING_RESUMABLE_MARKER ||
                name == STAGING_CANCELLED_MARKER ||
                (name.startsWith(".extracted_") && name.endsWith(".ok")) ||
                (name.startsWith(".pending_") && name.endsWith(".zip"))) &&
                f.isFile
            ) {
                runCatching { f.delete() }
            }
        }
        backupOld?.let { runCatching { AppStorage.trashDirectoryAsync(it) } }
        return finalDir
    }

    private fun downloadAndVerifyEntry(
        cdnBase: String,
        staging: File,
        entryIndex: Int,
        entry: OnlineManifestEntry,
        checkAbort: () -> Unit,
        activeConnections: MutableSet<HttpURLConnection>?,
        onFileProgress: (bytesInFile: Long, deltaBytes: Long, phase: String) -> Unit
    ): Boolean {
        val target = safeChild(staging, entry.path)
        val extractMarker = File(staging, ".extracted_${entryIndex}_${entry.sha256.take(16)}.ok")
        val pendingZip = File(staging, ".pending_${entryIndex}_${entry.sha256.take(16)}.zip")

        if (entry.extract && extractMarker.isFile) {
            onFileProgress(entry.size, 0L, "skip")
            return true
        }
        if (entry.extract && pendingZip.isFile && pendingZip.length() == entry.size) {
            onFileProgress(entry.size, 0L, "verify")
            if (sha256Hex(pendingZip, checkAbort) == entry.sha256) {
                return false
            }
            pendingZip.delete()
        }
        if (!entry.extract && target.isFile && target.length() == entry.size) {
            onFileProgress(entry.size, 0L, "verify")
            if (sha256Hex(target, checkAbort) == entry.sha256) {
                return true
            }
        }

        val partFile = File(target.parentFile, "${target.name}.part")
        target.parentFile?.mkdirs()
        val encodedKey = entry.key.split("/").joinToString("/") {
            URLEncoder.encode(it, "UTF-8").replace("+", "%20")
        }
        val fileUrl = "${cdnBase.trimEnd('/')}/files/$encodedKey"

        val inlineSha = downloadWithResume(
            url = fileUrl,
            partFile = partFile,
            expectedSize = entry.size,
            checkAbort = checkAbort,
            activeConnections = activeConnections
        ) { done, delta ->
            onFileProgress(done, delta, "download")
        }

        checkAbort()
        onFileProgress(entry.size, 0L, "verify")
        val actualSha = inlineSha ?: sha256Hex(partFile, checkAbort)
        if (actualSha != entry.sha256) {
            partFile.delete()
            throw IOException("SHA-256 mismatch for ${entry.path}")
        }

        val dest = if (entry.extract) pendingZip else target
        if (dest.exists()) dest.delete()
        if (!partFile.renameTo(dest)) {
            partFile.copyTo(dest, overwrite = true, bufferSize = 256 * 1024)
            partFile.delete()
        }
        return !entry.extract
    }

    private fun downloadWithResume(
        url: String,
        partFile: File,
        expectedSize: Long,
        checkAbort: () -> Unit,
        activeConnections: MutableSet<HttpURLConnection>?,
        onBytes: (doneInFile: Long, deltaBytes: Long) -> Unit
    ): String? {
        var lastErr: Exception? = null
        var rangeResets = 0
        var attempt = 0
        var stallReconnects = 0
        var forceFreshConnection = false
        var rangeUnsupported = false
        val stallDetector = LowSpeedStallDetector(lowSpeedStallConfig)
        val sliceTimeoutMs = readSliceTimeoutMs.coerceAtLeast(250)

        while (attempt < 5) {
            checkAbort()
            var existing = if (partFile.isFile) partFile.length() else 0L
            if (existing > expectedSize) {
                partFile.delete()
                existing = 0L
            }
            if (existing == expectedSize && expectedSize > 0L) {
                onBytes(expectedSize, 0L)
                return null
            }
            if (existing > 0L) {
                onBytes(existing, 0L)
            }

            val existingBeforeConn = existing
            var conn: HttpURLConnection? = null
            var canSafelyResumeForConn = false
            try {
                conn = openConnection(
                    url = url,
                    readTimeoutMs = sliceTimeoutMs,
                    rangeHeader = if (existing > 0L) "bytes=$existing-" else null,
                    activeConnections = activeConnections,
                    checkAbort = checkAbort,
                    forceClose = forceFreshConnection
                )
                checkAbort()
                val code = conn.responseCode
                val append: Boolean
                var written: Long
                when (code) {
                    416 -> {
                        partFile.delete()
                        onBytes(0L, 0L)
                        if (rangeResets < 2) {
                            rangeResets++
                            continue
                        }
                        throw IOException("HTTP 416 Range Not Satisfiable for $url")
                    }
                    HttpURLConnection.HTTP_PARTIAL -> {
                        val contentRange = conn.getHeaderField("Content-Range")?.trim()
                        val expectedPrefix = "bytes $existing-"
                        if (contentRange == null || !contentRange.startsWith(expectedPrefix, ignoreCase = true)) {
                            partFile.delete()
                            onBytes(0L, 0L)
                            if (rangeResets < 2) {
                                rangeResets++
                                continue
                            }
                            throw IOException("Invalid Content-Range '$contentRange' (expected '$expectedPrefix') for $url")
                        }
                        append = existing > 0L
                        written = existing
                        canSafelyResumeForConn = true
                    }
                    HttpURLConnection.HTTP_OK -> {
                        if (existing > 0L) {
                            rangeUnsupported = true
                            onBytes(0L, 0L)
                        }
                        append = false
                        written = 0L
                        val acceptRanges = conn.getHeaderField("Accept-Ranges")?.trim()
                        canSafelyResumeForConn = !rangeUnsupported &&
                            !acceptRanges.equals("none", ignoreCase = true)
                    }
                    else -> throw HttpStatusException(code, "HTTP $code for $url")
                }

                stallDetector.startConnection(
                    lowSpeedClockMs(),
                    canSafelyResumeForConn && stallReconnects < MAX_STALL_RECONNECTS
                )

                val digest: MessageDigest? = if (!append) MessageDigest.getInstance("SHA-256") else null
                val buf = ByteArray(128 * 1024)
                BufferedInputStream(conn.inputStream, 128 * 1024).use { input ->
                    val fos = FileOutputStream(partFile, append)
                    BufferedOutputStream(fos, 256 * 1024).use { output ->
                        try {
                            var idleReadMs = 0L
                            while (true) {
                                checkAbort()
                                val n = try {
                                    input.read(buf)
                                } catch (ste: java.net.SocketTimeoutException) {
                                    checkAbort()
                                    if (stallDetector.recordSample(0L, lowSpeedClockMs())) {
                                        throw LowSpeedStallException("Download stalled at low speed")
                                    }
                                    idleReadMs += sliceTimeoutMs
                                    if (idleReadMs >= TOTAL_READ_TIMEOUT_MS) {
                                        throw ste
                                    }
                                    continue
                                }
                                idleReadMs = 0L
                                if (n < 0) break
                                if (n == 0) continue
                                written += n
                                if (written > expectedSize) {
                                    partFile.delete()
                                    throw FatalDownloadException("Server response exceeds expected size ($expectedSize)")
                                }
                                output.write(buf, 0, n)
                                digest?.update(buf, 0, n)
                                onBytes(written, n.toLong())
                                if (written < expectedSize &&
                                    stallDetector.recordSample(n.toLong(), lowSpeedClockMs())
                                ) {
                                    throw LowSpeedStallException("Download stalled at low speed")
                                }
                            }
                            output.flush()
                            runCatching { fos.fd.sync() }
                            stallDetector.finishConnection(lowSpeedClockMs())
                        } catch (e: LowSpeedStallException) {
                            runCatching {
                                output.flush()
                                fos.fd.sync()
                            }
                            throw e
                        }
                    }
                }
                forceFreshConnection = false
                if (written != expectedSize) {
                    throw IOException("Truncated download: got $written / $expectedSize bytes")
                }
                onBytes(written, 0L)
                return digest?.let { toHexLower(it.digest()) }
            } catch (e: LowSpeedStallException) {
                checkAbort()
                val diskLen = if (partFile.isFile) partFile.length() else 0L
                val bytesAdvanced = if (canSafelyResumeForConn && diskLen > existingBeforeConn) {
                    diskLen - existingBeforeConn
                } else {
                    0L
                }
                if (stallDetector.lastConnectionRecovered && bytesAdvanced >= PROGRESS_RETRY_RESET_BYTES) {
                    attempt = 0
                    stallReconnects = 0
                }
                stallReconnects++
                forceFreshConnection = true
                if (stallReconnectDelayMs > 0L) {
                    try {
                        Thread.sleep(stallReconnectDelayMs)
                    } catch (_: InterruptedException) {
                        Thread.currentThread().interrupt()
                        checkAbort()
                        throw InstallCancelledException()
                    }
                }
            } catch (e: InstallPausedException) {
                throw e
            } catch (e: InstallCancelledException) {
                throw e
            } catch (e: FatalDownloadException) {
                throw e
            } catch (e: InterruptedException) {
                Thread.currentThread().interrupt()
                checkAbort()
                throw InstallCancelledException()
            } catch (e: HttpStatusException) {
                checkAbort()
                if (e.isPermanentClientError()) throw e
                lastErr = e
                attempt++
                if (attempt < 5) {
                    try {
                        Thread.sleep(1500L * attempt)
                    } catch (_: InterruptedException) {
                        Thread.currentThread().interrupt()
                        checkAbort()
                        throw InstallCancelledException()
                    }
                }
            } catch (e: Exception) {
                checkAbort()
                if (Iso9660Extractor.isNoSpaceException(e)) {
                    throw e
                }
                lastErr = e
                attempt++
                if (attempt < 5) {
                    try {
                        Thread.sleep(1500L * attempt)
                    } catch (_: InterruptedException) {
                        Thread.currentThread().interrupt()
                        checkAbort()
                        throw InstallCancelledException()
                    }
                }
            } finally {
                conn?.let { c ->
                    activeConnections?.remove(c)
                    runCatching { c.disconnect() }
                }
            }
        }
        throw IOException("Download failed for $url: ${lastErr?.message}", lastErr)
    }

    private fun extractZipSafe(
        zipFile: File,
        destDir: File,
        checkAbort: () -> Unit,
        skipPreflightFullSize: Boolean = false,
        onProgress: ((doneBytes: Long, totalBytes: Long, doneFiles: Int, totalFiles: Int) -> Unit)? = null
    ) {
        destDir.mkdirs()
        var capturedAbort: Throwable? = null
        val extractedByNative = try {
            val res = ArchiveExtractor.extractFileToDirectory(
                archiveFile = zipFile,
                destDir = destDir,
                isCancelled = {
                    try {
                        checkAbort()
                        false
                    } catch (t: Throwable) {
                        capturedAbort = t
                        true
                    }
                },
                onDetailedProgress = onProgress,
                skipPreflightFullSize = skipPreflightFullSize
            )
            capturedAbort?.let { throw it }
            if (res.passwordProtected) {
                throw IOException("Archive is password-protected")
            }
            true
        } catch (e: InstallPausedException) {
            throw e
        } catch (e: InstallCancelledException) {
            capturedAbort?.let { throw it }
            throw e
        } catch (_: UnsatisfiedLinkError) {
            false
        }
        if (extractedByNative) return

        val buf = ByteArray(256 * 1024)
        val charsets = listOfNotNull(
            Charsets.UTF_8,
            runCatching { java.nio.charset.Charset.forName("Shift_JIS") }.getOrNull(),
            runCatching { java.nio.charset.Charset.forName("GBK") }.getOrNull()
        )
        var lastCharsetErr: Exception? = null
        val attemptParent = destDir.parentFile?.takeIf { it.isDirectory || it.mkdirs() } ?: destDir
        for ((csIdx, cs) in charsets.withIndex()) {
            val attemptDir = File(attemptParent, ".zip_attempt_${csIdx}_${System.nanoTime()}")
            if (!attemptDir.mkdirs() && !attemptDir.isDirectory) {
                throw IOException("Cannot create temporary extraction directory")
            }
            val attemptCanonRoot = attemptDir.canonicalPath + File.separator
            val resolver = ArchiveExtractor.CaseInsensitivePathResolver(attemptDir)
            var writtenTotal = 0L
            var filesExtracted = 0
            var lastSpaceCheck = 0L
            var lastProgressBytes = 0L
            var attemptSucceeded = false
            try {
                ZipInputStream(BufferedInputStream(FileInputStream(zipFile), 256 * 1024), cs).use { zis ->
                    while (true) {
                        checkAbort()
                        val entry = zis.nextEntry ?: break
                        val normRaw = entry.name.replace('\\', '/').trimStart('/')
                        val rawSegments = normRaw.trimEnd('/').split('/')
                        if (rawSegments.any { it == ".." }) {
                            throw IOException("Zip slip detected: ${entry.name}")
                        }
                        val cleanSegments = rawSegments.filter { it.isNotEmpty() && it != "." }
                        if (cleanSegments.isEmpty()) {
                            zis.closeEntry()
                            continue
                        }
                        val cleanRel = cleanSegments.joinToString("/")
                        val rawCheck = File(attemptDir, cleanRel)
                        if (!rawCheck.canonicalPath.startsWith(attemptCanonRoot) && rawCheck.canonicalFile != resolver.canonRoot) {
                            throw IOException("Zip slip detected: ${entry.name}")
                        }
                        if (entry.isDirectory) {
                            val outDir = resolver.resolveDir(cleanRel, createDirs = true)
                                ?: throw IOException("Zip slip detected: ${entry.name}")
                            outDir.mkdirs()
                        } else {
                            val outFile = resolver.resolveFile(
                                rawRelPath = cleanRel,
                                createParentDirs = true
                            ) ?: throw IOException("Zip slip detected: ${entry.name}")
                            outFile.parentFile?.mkdirs()
                            BufferedOutputStream(FileOutputStream(outFile), 256 * 1024).use { fos ->
                                while (true) {
                                    checkAbort()
                                    val n = zis.read(buf)
                                    if (n < 0) break
                                    fos.write(buf, 0, n)
                                    writtenTotal += n
                                    if (writtenTotal - lastProgressBytes >= 2L * 1024L * 1024L) {
                                        lastProgressBytes = writtenTotal
                                        onProgress?.invoke(writtenTotal, -1L, filesExtracted, -1)
                                    }
                                    if (writtenTotal - lastSpaceCheck >= 8L * 1024L * 1024L) {
                                        lastSpaceCheck = writtenTotal
                                        if (StatFs(destDir.absolutePath).availableBytes < 16L * 1024L * 1024L) {
                                            throw IOException("Insufficient storage space during extraction")
                                        }
                                    }
                                }
                            }
                            filesExtracted++
                            if ((filesExtracted and 127) == 0) {
                                onProgress?.invoke(writtenTotal, -1L, filesExtracted, -1)
                            }
                        }
                        zis.closeEntry()
                    }
                }
                val destResolver = ArchiveExtractor.CaseInsensitivePathResolver(destDir)
                val extractedFiles = attemptDir.walkTopDown().filter { it.isFile }.toList()
                for (src in extractedFiles) {
                    checkAbort()
                    val rel = ArchiveExtractor.sanitizeRelPath(src.relativeTo(attemptDir).path)
                        ?: throw IOException("Unsafe extracted entry path")
                    val dst = destResolver.resolveFile(rel, createParentDirs = true)
                        ?: throw IOException("Path collision during extraction: $rel")
                    dst.parentFile?.mkdirs()
                    if (dst.exists()) dst.delete()
                    if (!src.renameTo(dst)) {
                        src.copyTo(dst, overwrite = true, bufferSize = 256 * 1024)
                        src.delete()
                    }
                }
                attemptSucceeded = true
                return
            } catch (e: IllegalArgumentException) {
                lastCharsetErr = e
            } finally {
                if (!attemptSucceeded || attemptDir.exists()) {
                    runCatching { AppStorage.trashDirectoryAsync(attemptDir) }
                }
            }
        }
        throw lastCharsetErr ?: IOException("Unable to decode ZIP archive entries")
    }

    private fun openConnection(
        url: String,
        readTimeoutMs: Int,
        rangeHeader: String? = null,
        activeConnections: MutableSet<HttpURLConnection>? = null,
        checkAbort: (() -> Unit)? = null,
        forceClose: Boolean = false
    ): HttpURLConnection {
        var currentUrl = URL(url)
        var hops = 0
        while (hops <= MAX_REDIRECTS) {
            checkAbort?.invoke()
            if (!currentUrl.protocol.equals("https", ignoreCase = true)) {
                throw IOException("Refusing non-HTTPS URL: ${currentUrl.protocol}")
            }
            val conn = currentUrl.openConnection() as HttpURLConnection
            conn.instanceFollowRedirects = false
            conn.connectTimeout = 15_000
            conn.readTimeout = readTimeoutMs
            conn.setRequestProperty("User-Agent", USER_AGENT)
            conn.setRequestProperty("Accept-Encoding", "identity")
            if (forceClose) {
                conn.setRequestProperty("Connection", "close")
            }
            if (!rangeHeader.isNullOrEmpty()) {
                conn.setRequestProperty("Range", rangeHeader)
            }
            activeConnections?.add(conn)
            try {
                checkAbort?.invoke()
                val code = conn.responseCode
                if (code == HttpURLConnection.HTTP_MOVED_PERM ||
                    code == HttpURLConnection.HTTP_MOVED_TEMP ||
                    code == HttpURLConnection.HTTP_SEE_OTHER ||
                    code == 307 ||
                    code == 308
                ) {
                    val location = conn.getHeaderField("Location")
                        ?: throw IOException("Redirect without Location header")
                    val nextUrl = URL(currentUrl, location)
                    if (!nextUrl.protocol.equals("https", ignoreCase = true)) {
                        throw IOException("Refusing HTTP downgrade redirect to ${nextUrl.protocol}")
                    }
                    activeConnections?.remove(conn)
                    runCatching { conn.disconnect() }
                    currentUrl = nextUrl
                    hops++
                    continue
                }
                return conn
            } catch (t: Throwable) {
                activeConnections?.remove(conn)
                runCatching { conn.disconnect() }
                throw t
            }
        }
        throw IOException("Too many redirects for $url")
    }

    private fun safeChild(root: File, relPath: String): File {
        val out = File(root, relPath)
        val canonRoot = root.canonicalPath + File.separator
        if (!out.canonicalPath.startsWith(canonRoot)) {
            throw IOException("Path escapes root: $relPath")
        }
        return out
    }

    private fun sha256Hex(file: File, checkAbort: () -> Unit = {}): String {
        val md = MessageDigest.getInstance("SHA-256")
        val buf = ByteArray(256 * 1024)
        FileInputStream(file).use { fis ->
            while (true) {
                checkAbort()
                val n = fis.read(buf)
                if (n < 0) break
                md.update(buf, 0, n)
            }
        }
        return toHexLower(md.digest())
    }
}
