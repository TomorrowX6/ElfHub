package io.github.elfhub

import android.app.Activity
import android.app.Dialog
import android.content.Context
import android.content.res.ColorStateList
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.os.StatFs
import android.os.SystemClock
import android.provider.DocumentsContract
import android.util.Log
import android.view.View
import android.widget.Button
import android.widget.ProgressBar
import android.widget.TextView
import android.widget.Toast
import java.io.BufferedOutputStream
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.security.MessageDigest
import java.util.ArrayDeque
import java.util.Locale
import java.util.concurrent.CopyOnWriteArraySet
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

sealed class InstallState {
    object Idle : InstallState()
    data class Installing(
        val targetGameId: String?,
        val title: String,
        val text: String,
        val permille: Int?,
        val cancellable: Boolean,
        val resumable: Boolean = false,
        val backgrounded: Boolean
    ) : InstallState()
    data class Succeeded(val targetGameId: String?, val message: String) : InstallState()
    data class Failed(val targetGameId: String?, val errorMessage: String, val passwordProtected: Boolean = false) : InstallState()
    data class Cancelled(val targetGameId: String?, val paused: Boolean = false) : InstallState()
}

/**
 * Singleton background installer coordinating OnlineInstaller, ArchiveExtractor,
 * Iso9660Extractor, SAF folder import, InstallForegroundService notifications,
 * LauncherActivity's banner, and GameHubActivity's progress dialog.
 */
object InstallManager {
    private val executor = Executors.newSingleThreadExecutor()
    private val mainHandler = Handler(Looper.getMainLooper())
    private val listeners = CopyOnWriteArraySet<(InstallState) -> Unit>()
    private val installLock = AtomicBoolean(false)
    private val isBackgrounded = AtomicBoolean(false)

    @Volatile
    var state: InstallState = InstallState.Idle
        private set

    @Volatile private var activePaused: AtomicBoolean? = null
    @Volatile private var activeCancelled: AtomicBoolean? = null

    private const val IMPORT_SPACE_MARGIN_BYTES = 32L * 1024L * 1024L
    private const val FOLDER_COPY_BUFFER_BYTES = 256 * 1024
    private const val PROGRESS_THROTTLE_MS = 200L
    private const val MAX_SAF_SEARCH_DEPTH = 3
    private const val MAX_SAF_COPY_DEPTH = 16

    private val SKIP_DIR_NAMES = setOf(
        "__macosx", "directx", "redist", "savedata", ".git",
        "crack", "nodvd", "omake", "bonus", "extras", "manual"
    )
    private val SKIP_FILE_NAMES = setOf(".ds_store", "thumbs.db", "desktop.ini")

    fun addListener(listener: (InstallState) -> Unit) {
        listeners.add(listener)
    }

    fun removeListener(listener: (InstallState) -> Unit) {
        listeners.remove(listener)
    }

    fun isInstalling(): Boolean = installLock.get() || state is InstallState.Installing

    fun isInstallingForGame(gameId: String): Boolean {
        val st = state as? InstallState.Installing ?: return false
        return st.targetGameId == gameId
    }

    fun activeGameId(): String? = (state as? InstallState.Installing)?.targetGameId

    fun moveToBackground(context: Context) {
        val cur = state as? InstallState.Installing ?: return
        if (isBackgrounded.compareAndSet(false, true)) {
            publish(cur.copy(backgrounded = true))
            Toast.makeText(context, R.string.install_background_toast, Toast.LENGTH_SHORT).show()
        }
    }

    fun restoreDialog() {
        val cur = state as? InstallState.Installing ?: return
        if (isBackgrounded.compareAndSet(true, false)) {
            publish(cur.copy(backgrounded = false))
        }
    }

    fun pauseCurrent() {
        activePaused?.set(true)
        OnlineInstaller.disconnectActiveInstallConnections()
    }

    fun cancelCurrent() {
        activeCancelled?.set(true)
        OnlineInstaller.disconnectActiveInstallConnections()
    }

    fun consumeTerminalState() {
        if (state !is InstallState.Installing) {
            publish(InstallState.Idle)
        }
    }

    fun startOnlineInstall(context: Context, gameId: String) {
        if (AppStorage.isMigrationInProgress()) {
            val appCtx = context.applicationContext
            mainHandler.post { AppStorage.notifyMigrationInProgress(appCtx) }
            return
        }
        if (AppStorage.isClearingCache()) {
            val appCtx = context.applicationContext
            mainHandler.post { AppStorage.notifyCacheClearInProgress(appCtx) }
            return
        }
        if (!installLock.compareAndSet(false, true)) return
        val appCtx = context.applicationContext
        if (AppStorage.isMigrationInProgress()) {
            installLock.set(false)
            mainHandler.post { AppStorage.notifyMigrationInProgress(appCtx) }
            return
        }
        if (AppStorage.isClearingCache()) {
            installLock.set(false)
            mainHandler.post { AppStorage.notifyCacheClearInProgress(appCtx) }
            return
        }
        val lctx = AppSettings.wrapThemeContext(appCtx)
        if (ElfRuntimeUtils.isGameProcessRunning(appCtx) && AppSettings.getRunningGameId(appCtx) == gameId) {
            installLock.set(false)
            mainHandler.post {
                Toast.makeText(
                    lctx,
                    GamepadBridge.tr(
                        lctx,
                        "该游戏正在后台运行，请先退出游戏后再重新安装",
                        "このゲームは実行中です。再インストール前にゲームを終了してください",
                        "This game is currently running. Please exit the game before reinstalling."
                    ),
                    Toast.LENGTH_LONG
                ).show()
            }
            return
        }
        val entry = ElfRuntimeUtils.entryFor(lctx, gameId)
        val title = "${lctx.getString(R.string.notif_title_base_online)} · ${entry.localizedTitle(lctx)}"
        val initialText = lctx.getString(R.string.online_fetching_manifest)

        val paused = AtomicBoolean(false)
        val cancelled = AtomicBoolean(false)
        activePaused = paused
        activeCancelled = cancelled
        isBackgrounded.set(false)

        InstallForegroundService.pauseCallback = {
            paused.set(true)
            OnlineInstaller.disconnectActiveInstallConnections()
        }
        InstallForegroundService.cancelCallback = {
            cancelled.set(true)
            OnlineInstaller.disconnectActiveInstallConnections()
        }
        InstallForegroundService.startSession(
            context = appCtx,
            title = title,
            initialText = initialText,
            initialPermille = null,
            isCancellable = true,
            isResumable = true,
            targetGameId = gameId
        )

        publish(
            InstallState.Installing(
                targetGameId = gameId,
                title = title,
                text = initialText,
                permille = null,
                cancellable = true,
                resumable = true,
                backgrounded = false
            )
        )

        executor.execute {
            try {
                OnlineInstaller.installGame(appCtx, gameId, paused, cancelled) { p ->
                    val permille: Int?
                    val msg: String
                    if (p.phase == "extract") {
                        if (p.extractTotalBytes > 0L || p.extractTotalFiles > 0) {
                            val bytePermille = if (p.extractTotalBytes > 0L) {
                                ((p.extractDoneBytes * 1000L) / p.extractTotalBytes).toInt().coerceIn(0, 1000)
                            } else -1
                            val filePermille = if (p.extractTotalFiles > 0) {
                                ((p.extractDoneFiles.toLong() * 1000L) / p.extractTotalFiles).toInt().coerceIn(0, 1000)
                            } else -1
                            val blended = when {
                                bytePermille >= 0 && filePermille >= 0 -> (bytePermille + filePermille) / 2
                                bytePermille >= 0 -> bytePermille
                                else -> filePermille.coerceAtLeast(0)
                            }
                            permille = blended
                            val pct = blended / 10
                            val doneMb = (p.extractDoneBytes / (1024L * 1024L)).toInt()
                            val totalMb = (p.extractTotalBytes / (1024L * 1024L)).toInt().coerceAtLeast(1)
                            val speedLabel = if (p.speedBps > 0L) {
                                OnlineInstaller.formatSpeed(p.speedBps)
                            } else {
                                GamepadBridge.tr(lctx, "高速解压", "高速展開", "Fast")
                            }
                            msg = lctx.getString(
                                R.string.online_extract_progress,
                                p.extractDoneFiles,
                                p.extractTotalFiles.coerceAtLeast(p.extractDoneFiles),
                                pct,
                                speedLabel,
                                doneMb,
                                totalMb,
                                p.currentFile
                            )
                        } else if (p.extractDoneBytes > 0L || p.extractDoneFiles > 0) {
                            permille = null
                            val doneMb = (p.extractDoneBytes / (1024L * 1024L)).toInt()
                            val base = lctx.getString(R.string.import_extract_progress, doneMb, p.extractDoneFiles)
                            msg = "$base\n${p.currentFile}"
                        } else {
                            permille = null
                            msg = "${GamepadBridge.tr(lctx, "正在准备解压…", "展開を準備中…", "Preparing extraction…")}\n${p.currentFile}"
                        }
                    } else {
                        val dlPermille = if (p.totalBytes > 0L) {
                            ((p.doneBytes * 1000L) / p.totalBytes).toInt().coerceIn(0, 1000)
                        } else 0
                        permille = dlPermille
                        val doneMb = (p.doneBytes / (1024L * 1024L)).toInt()
                        val totalMb = (p.totalBytes / (1024L * 1024L)).toInt().coerceAtLeast(1)
                        val phaseLabel = when (p.phase) {
                            "verify" -> GamepadBridge.tr(lctx, "校验中", "検証中", "Verifying")
                            "skip" -> GamepadBridge.tr(lctx, "已校验", "検証済", "Verified")
                            else -> OnlineInstaller.formatSpeed(p.speedBps)
                        }
                        val pct = dlPermille / 10
                        msg = lctx.getString(
                            R.string.online_base_download_progress,
                            p.fileIndex, p.fileCount, pct, phaseLabel, doneMb, totalMb, p.currentFile
                        )
                    }
                    InstallForegroundService.updateProgress(
                        context = appCtx,
                        text = msg,
                        newPermille = permille,
                        isCancellable = true,
                        isResumable = true
                    )
                    val bg = isBackgrounded.get()
                    publish(
                        InstallState.Installing(
                            targetGameId = gameId,
                            title = title,
                            text = msg,
                            permille = permille,
                            cancellable = true,
                            resumable = true,
                            backgrounded = bg
                        )
                    )
                }
                val wasBackgrounded = isBackgrounded.get()
                InstallForegroundService.finishSessionSucceeded(appCtx, postResultNotification = wasBackgrounded || listeners.isEmpty())
                publish(InstallState.Succeeded(gameId, lctx.getString(R.string.install_done_toast)))
            } catch (_: InstallPausedException) {
                InstallForegroundService.finishSessionCancelled(appCtx)
                publish(InstallState.Cancelled(gameId, paused = true))
            } catch (_: InstallCancelledException) {
                InstallForegroundService.finishSessionCancelled(appCtx)
                publish(InstallState.Cancelled(gameId, paused = false))
            } catch (e: Throwable) {
                val errMsg = e.message ?: e.javaClass.simpleName
                val wasBackgrounded = isBackgrounded.get()
                InstallForegroundService.finishSessionFailed(appCtx, errMsg, postResultNotification = wasBackgrounded || listeners.isEmpty())
                publish(InstallState.Failed(gameId, errMsg))
            } finally {
                isBackgrounded.set(false)
                activePaused = null
                activeCancelled = null
                InstallForegroundService.pauseCallback = null
                InstallForegroundService.cancelCallback = null
                installLock.set(false)
            }
        }
    }

    fun startLocalArchiveImport(context: Context, uri: Uri, targetGameId: String?) {
        if (AppStorage.isMigrationInProgress()) {
            val appCtx = context.applicationContext
            mainHandler.post { AppStorage.notifyMigrationInProgress(appCtx) }
            return
        }
        if (AppStorage.isClearingCache()) {
            val appCtx = context.applicationContext
            mainHandler.post { AppStorage.notifyCacheClearInProgress(appCtx) }
            return
        }
        if (!installLock.compareAndSet(false, true)) return
        val appCtx = context.applicationContext
        if (AppStorage.isMigrationInProgress()) {
            installLock.set(false)
            mainHandler.post { AppStorage.notifyMigrationInProgress(appCtx) }
            return
        }
        if (AppStorage.isClearingCache()) {
            installLock.set(false)
            mainHandler.post { AppStorage.notifyCacheClearInProgress(appCtx) }
            return
        }
        val lctx = AppSettings.wrapThemeContext(appCtx)
        if (!targetGameId.isNullOrBlank() &&
            isTargetGameRunning(appCtx, targetGameId, targetGameId)
        ) {
            installLock.set(false)
            mainHandler.post {
                Toast.makeText(
                    lctx,
                    GamepadBridge.tr(
                        lctx,
                        "该游戏正在后台运行，请先退出游戏后再重新导入",
                        "このゲームは実行中です。再インポート前にゲームを終了してください",
                        "This game is currently running. Please exit the game before re-importing."
                    ),
                    Toast.LENGTH_LONG
                ).show()
            }
            return
        }
        val title = if (!targetGameId.isNullOrBlank()) {
            val entry = ElfRuntimeUtils.entryFor(lctx, targetGameId)
            "${lctx.getString(R.string.notif_title_local_game)} · ${entry.localizedTitle(lctx)}"
        } else {
            lctx.getString(R.string.notif_title_local_game)
        }
        val initialText = lctx.getString(R.string.import_extracting)

        val cancelled = AtomicBoolean(false)
        activePaused = null
        activeCancelled = cancelled
        isBackgrounded.set(false)

        InstallForegroundService.pauseCallback = null
        InstallForegroundService.cancelCallback = { cancelled.set(true) }
        InstallForegroundService.startSession(
            context = appCtx,
            title = title,
            initialText = initialText,
            initialPermille = null,
            isCancellable = true,
            isResumable = false,
            targetGameId = targetGameId
        )

        publish(
            InstallState.Installing(
                targetGameId = targetGameId,
                title = title,
                text = initialText,
                permille = null,
                cancellable = true,
                resumable = false,
                backgrounded = false
            )
        )

        executor.execute {
            val gamesDir = AppStorage.gamesDir(appCtx)
            val staging = File(gamesDir, ".import_${System.currentTimeMillis()}")
            try {
                if (!targetGameId.isNullOrBlank() && !ElfRuntimeUtils.isBuiltInGameId(targetGameId)) {
                    resolveNonBuiltInTarget(lctx, gamesDir, targetGameId)
                }
                staging.mkdirs()
                AppStorage.ensureNoMedia(staging)
                var lastLocalUiReportMs = 0L
                val emitExtractDetailed: (Long, Long, Int, Int) -> Unit = { bytes, totalBytes, files, totalFiles ->
                    val now = SystemClock.elapsedRealtime()
                    val finished = totalFiles > 0 && files >= totalFiles
                    if (finished || now - lastLocalUiReportMs >= PROGRESS_THROTTLE_MS) {
                        lastLocalUiReportMs = now
                        val doneMb = (bytes / (1024L * 1024L)).toInt()
                        val detPermille: Int?
                        val msg: String
                        if (totalBytes > 0L && totalFiles > 0) {
                            val bP = ((bytes * 1000L) / totalBytes).toInt().coerceIn(0, 1000)
                            val fP = ((files.toLong() * 1000L) / totalFiles).toInt().coerceIn(0, 1000)
                            detPermille = (bP + fP) / 2
                            val totalMb = (totalBytes / (1024L * 1024L)).toInt().coerceAtLeast(1)
                            msg = lctx.getString(
                                R.string.import_extract_progress_detailed,
                                doneMb, totalMb, files, totalFiles
                            )
                        } else {
                            detPermille = null
                            msg = lctx.getString(R.string.import_extract_progress, doneMb, files)
                        }
                        InstallForegroundService.updateProgress(
                            context = appCtx,
                            text = msg,
                            newPermille = detPermille,
                            isCancellable = true,
                            isResumable = false
                        )
                        val bg = isBackgrounded.get()
                        publish(
                            InstallState.Installing(
                                targetGameId = targetGameId,
                                title = title,
                                text = msg,
                                permille = detPermille,
                                cancellable = true,
                                resumable = false,
                                backgrounded = bg
                            )
                        )
                    }
                }
                val emitExtractProgress: (Long, Int) -> Unit = { bytes, files ->
                    emitExtractDetailed(bytes, -1L, files, -1)
                }

                val displayName = ArchiveExtractor.querySafDisplayName(appCtx, uri)
                val treatAsDisc = Iso9660Extractor.isDiscImageName(displayName) ||
                    Iso9660Extractor.isIsoOrMdfUri(appCtx, uri)

                var usedDiscExtractor = false
                if (treatAsDisc) {
                    try {
                        Iso9660Extractor.extractUriToDirectory(
                            context = appCtx,
                            uri = uri,
                            outDir = staging,
                            checkCancelled = { if (cancelled.get()) throw InstallCancelledException() },
                            onProgress = emitExtractProgress
                        )
                        usedDiscExtractor = true
                    } catch (e: IOException) {
                        val isBinFallback = displayName?.lowercase(Locale.ROOT)?.endsWith(".bin") == true &&
                            e.message?.contains("Unsupported or invalid ISO9660", ignoreCase = true) == true
                        if (!isBinFallback) throw e
                        runCatching { AppStorage.trashDirectoryAsync(staging) }
                        staging.mkdirs()
                    }
                }
                if (!usedDiscExtractor) {
                    val res = ArchiveExtractor.extractUriToDirectory(
                        context = appCtx,
                        uri = uri,
                        destDir = staging,
                        onProgress = null,
                        isCancelled = { cancelled.get() },
                        onDetailedProgress = emitExtractDetailed
                    )
                    if (cancelled.get()) throw InstallCancelledException()
                    if (res.passwordProtected) {
                        runCatching { AppStorage.trashDirectoryAsync(staging) }
                        InstallForegroundService.finishSessionFailed(appCtx, "Encrypted archive", postResultNotification = false)
                        publish(
                            InstallState.Failed(
                                targetGameId = targetGameId,
                                errorMessage = lctx.getString(R.string.import_encrypted_hint),
                                passwordProtected = true
                            )
                        )
                        return@execute
                    }
                }
                if (cancelled.get()) throw InstallCancelledException()

                // If archive contained nested ISO/MDF/BIN disc image(s) without direct game files, extract all sequentially
                var found = GameList.findElfGameRoot(staging, 3)
                if (found == null) {
                    val nestedDiscs = staging.walkTopDown().maxDepth(3)
                        .filter { f ->
                            f.isFile && Iso9660Extractor.isDiscImageName(f.name) && Iso9660Extractor.isIsoOrMdfFile(f)
                        }
                        .sortedBy { it.name.lowercase(Locale.ROOT) }
                        .toList()
                    if (nestedDiscs.isNotEmpty()) {
                        val discOut = File(staging, "_disc_extracted").apply { mkdirs() }
                        for (nestedDisc in nestedDiscs) {
                            if (cancelled.get()) throw InstallCancelledException()
                            Iso9660Extractor.extractFileToDirectory(
                                isoFile = nestedDisc,
                                outDir = discOut,
                                checkCancelled = { if (cancelled.get()) throw InstallCancelledException() },
                                onProgress = emitExtractProgress
                            )
                            nestedDisc.delete()
                        }
                        found = GameList.findElfGameRoot(discOut, 3)
                    }
                }
                val (gameRoot, detectedEngine) = found
                    ?: throw IOException(
                        if (GameCatalog.containsUnsupportedAvKingGame(staging, 3)) {
                            unsupportedAvKingMessage(lctx)
                        } else {
                            lctx.getString(R.string.directory_no_game)
                        }
                    )

                val hints = buildList {
                    if (gameRoot.canonicalFile != staging.canonicalFile && !gameRoot.name.startsWith(".import_")) {
                        add(gameRoot.name)
                        gameRoot.parentFile
                            ?.takeIf { it.canonicalFile != staging.canonicalFile && !it.name.startsWith(".import_") }
                            ?.let { add(it.name) }
                    }
                    displayName?.let { add(it) }
                }
                val resolved = resolveImportTarget(lctx, gamesDir, gameRoot, detectedEngine, hints, targetGameId)
                if (cancelled.get()) throw InstallCancelledException()
                if (isTargetGameRunning(appCtx, resolved.gameId, resolved.destFolderName)) {
                    throw IOException(
                        GamepadBridge.tr(
                            lctx,
                            "该游戏正在后台运行，请先退出游戏后再重新导入",
                            "このゲームは実行中です。再インポート前にゲームを終了してください",
                            "This game is currently running. Please exit the game before re-importing."
                        )
                    )
                }

                promoteLocalImport(
                    gameRoot, File(gamesDir, resolved.destFolderName), staging,
                    encoding = AppSettings.getGameEncodingOverride(appCtx, resolved.gameId)
                )
                GameList.invalidateScanCache(appCtx)

                val successMsg = buildImportSuccessMessage(lctx, resolved.matchedEntry, targetGameId)
                val wasBackgrounded = isBackgrounded.get()
                InstallForegroundService.finishSessionSucceeded(appCtx, postResultNotification = wasBackgrounded || listeners.isEmpty())
                publish(InstallState.Succeeded(resolved.gameId, successMsg))
            } catch (_: InstallCancelledException) {
                InstallForegroundService.finishSessionCancelled(appCtx)
                publish(InstallState.Cancelled(targetGameId, paused = false))
            } catch (e: GameList.InstallFailureException) {
                val errMsg = lctx.getString(e.messageRes)
                val wasBackgrounded = isBackgrounded.get()
                InstallForegroundService.finishSessionFailed(appCtx, errMsg, postResultNotification = wasBackgrounded || listeners.isEmpty())
                publish(InstallState.Failed(targetGameId, errMsg))
            } catch (e: Throwable) {
                val errMsg = e.message ?: e.javaClass.simpleName
                val wasBackgrounded = isBackgrounded.get()
                InstallForegroundService.finishSessionFailed(appCtx, errMsg, postResultNotification = wasBackgrounded || listeners.isEmpty())
                publish(InstallState.Failed(targetGameId, errMsg))
            } finally {
                if (staging.exists()) {
                    runCatching { AppStorage.trashDirectoryAsync(staging) }
                }
                isBackgrounded.set(false)
                activeCancelled = null
                InstallForegroundService.cancelCallback = null
                installLock.set(false)
            }
        }
    }

    private data class SafDocument(
        val docId: String,
        val uri: Uri,
        val name: String,
        val isDir: Boolean,
        val size: Long
    )

    private data class SafGameRoot(
        val docId: String,
        val folderName: String,
        val children: List<SafDocument>,
        val ancestorNames: List<String> = emptyList()
    )

    private data class SafCopyItem(
        val uri: Uri,
        val relParts: List<String>,
        val displayName: String,
        val size: Long
    )

    internal fun shouldSkipImportEntry(name: String, isDir: Boolean): Boolean {
        if (name.isEmpty() || name == "." || name == ".." || '/' in name || '\\' in name) return true
        val low = name.lowercase(Locale.ROOT)
        if (isDir) return low in SKIP_DIR_NAMES
        return low in SKIP_FILE_NAMES || low.endsWith(".tmp")
    }

    private fun looksLikeElfGameFileSet(fileNames: Collection<String>): Boolean =
        GameCatalog.looksLikeElfFileNames(fileNames)

    private fun isCompatibleTargetId(matchedId: String, targetId: String): Boolean {
        val a = matchedId.trim().lowercase(Locale.ROOT)
        val b = targetId.trim().lowercase(Locale.ROOT)
        if (a == b) return true
        return (a == "words_worth" && b == "words_worth_classic") ||
            (a == "words_worth_classic" && b == "words_worth")
    }

    internal data class ResolvedImportTarget(
        val destFolderName: String,
        val gameId: String,
        val matchedEntry: ElfCatalogEntry?
    )

    internal fun unsupportedAvKingMessage(lctx: Context): String = GamepadBridge.tr(
        lctx,
        "《AV之王 / AVキング》采用 Nude Maker 自研引擎，并非 AI5WIN / AI6WIN 引擎，ElfHub 暂不支持运行",
        "「AVキング」は Nude Maker 独自エンジン採用のため（AI5WIN/AI6WIN 非対応）、ElfHub では起動できません",
        "\"AV King (AVキング)\" uses Nude Maker's custom engine instead of AI5WIN/AI6WIN and is not supported by ElfHub."
    )

    internal fun linkedCustomOverwriteMessage(lctx: Context): String = GamepadBridge.tr(
        lctx,
        "此外部链接游戏无法直接覆盖导入，请使用“直接链接路径”重新链接目录",
        "外部リンクされたゲームは直接上書きインポートできません。「パスを直接リンク」からフォルダを再リンクしてください",
        "Linked external games cannot be overwritten by import. Please use \"Link folder directly\" to re-link the folder."
    )

    private fun missingCustomOverwriteMessage(lctx: Context): String = GamepadBridge.tr(
        lctx,
        "未找到要覆盖的自定义游戏目录，请返回主界面重新导入或重新链接",
        "上書き対象のカスタムゲームフォルダが見つかりません。ホーム画面から再インポートまたは再リンクしてください",
        "Existing custom game directory was not found. Please import it from the home screen or re-link it."
    )

    internal fun isTargetGameRunning(appCtx: Context, gameId: String?, destFolderName: String): Boolean {
        if (!ElfRuntimeUtils.isGameProcessRunning(appCtx)) return false
        val runningId = AppSettings.getRunningGameId(appCtx) ?: return false
        return matchesRunningGameId(runningId, gameId, destFolderName)
    }

    internal fun matchesRunningGameId(runningId: String?, gameId: String?, destFolderName: String): Boolean {
        if (runningId.isNullOrBlank()) return false
        if (runningId == destFolderName) return true
        if (!gameId.isNullOrBlank() && runningId == gameId) return true
        if (destFolderName.isNotBlank()) {
            if (runningId == GameList.buildCustomGameId(destFolderName)) return true
            if (runningId == GameList.buildLegacyCustomGameId(destFolderName)) return true
        }
        return false
    }

    private fun managedGameRoots(lctx: Context, gamesDir: File): List<File> =
        (listOf(gamesDir) + AppStorage.gameRoots(lctx))
            .distinctBy { runCatching { it.canonicalPath }.getOrDefault(it.absolutePath) }

    private fun resolveManagedTopLevelDirName(gamesRoots: List<File>, gameRoot: File): String? {
        val canonRoot = runCatching { gameRoot.canonicalFile }.getOrNull() ?: gameRoot
        for (root in gamesRoots) {
            val canonGames = runCatching { root.canonicalFile }.getOrNull() ?: continue
            var cur: File? = canonRoot
            while (cur != null && cur.parentFile != null && cur.parentFile != canonGames) {
                cur = cur.parentFile
            }
            if (cur != null && cur.parentFile == canonGames && cur.name.isNotBlank() && !cur.name.startsWith(".")) {
                return cur.name
            }
        }
        return null
    }

    private fun resolveNonBuiltInTarget(lctx: Context, gamesDir: File, targetGameId: String): Pair<String, String> {
        val existing = GameList.findInstalledById(lctx, targetGameId)
        val existingRoot = existing?.gameRoot
        if (existing == null || existingRoot == null) {
            throw IOException(missingCustomOverwriteMessage(lctx))
        }
        if (existing.isLinked || LinkedGameStorage.isLinkedPath(lctx, existingRoot)) {
            throw IOException(linkedCustomOverwriteMessage(lctx))
        }
        val topDirName = resolveManagedTopLevelDirName(managedGameRoots(lctx, gamesDir), existingRoot)
            ?: throw IOException(linkedCustomOverwriteMessage(lctx))
        return topDirName to existing.entry.id
    }

    private fun shortSha256Hex(input: String, hexChars: Int = 8): String {
        val digest = MessageDigest.getInstance("SHA-256").digest(input.toByteArray(Charsets.UTF_8))
        val byteCount = (hexChars + 1) / 2
        val sb = StringBuilder(byteCount * 2)
        for (i in 0 until minOf(byteCount, digest.size)) {
            sb.append(String.format(Locale.ROOT, "%02x", digest[i]))
        }
        return sb.substring(0, minOf(hexChars, sb.length))
    }

    internal fun resolveImportTarget(
        lctx: Context,
        gamesDir: File,
        gameRoot: File,
        detectedEngine: ElfEngine?,
        hints: List<String>,
        targetGameId: String?
    ): ResolvedImportTarget {
        var matched = GameCatalog.matchDirectory(gameRoot, hints)
        if (matched == null) {
            for (h in hints) {
                val candidate = GameCatalog.matchHintName(h, detectedEngine)
                if (candidate != null) {
                    matched = candidate
                    break
                }
            }
        }
        if (!targetGameId.isNullOrBlank()) {
            if (ElfRuntimeUtils.isBuiltInGameId(targetGameId)) {
                val hintMatchedIds = hints.mapNotNull { GameCatalog.matchHintName(it, detectedEngine)?.id }
                val exactHintMatches = hintMatchedIds.any { isCompatibleTargetId(it, targetGameId) }
                val dirMatches = matched == null || isCompatibleTargetId(matched.id, targetGameId)
                val binikuGaidenOverride = targetGameId.equals("biniku_gaiden", ignoreCase = true) &&
                    matched?.id == "biniku" && exactHintMatches
                if (!dirMatches && !binikuGaidenOverride) {
                    throw IOException(lctx.getString(R.string.import_wrong_game))
                }
                if (matched == null && hintMatchedIds.isNotEmpty() && !exactHintMatches) {
                    throw IOException(lctx.getString(R.string.import_wrong_game))
                }
                return ResolvedImportTarget(
                    destFolderName = targetGameId,
                    gameId = targetGameId,
                    matchedEntry = GameCatalog.findById(targetGameId) ?: matched
                )
            }
            val (topDirName, resolvedGameId) = resolveNonBuiltInTarget(lctx, gamesDir, targetGameId)
            return ResolvedImportTarget(
                destFolderName = topDirName,
                gameId = resolvedGameId,
                matchedEntry = null
            )
        }
        if (matched != null) {
            return ResolvedImportTarget(
                destFolderName = matched.id,
                gameId = matched.id,
                matchedEntry = matched
            )
        }
        val cleanHints = hints.map { it.trim() }.filter { it.isNotEmpty() }
        val primaryRaw = cleanHints.firstOrNull()
            ?: gameRoot.name.takeIf { it.isNotBlank() && !it.startsWith(".import_") }
            ?: ""
        val fullSourceKey = if (cleanHints.isNotEmpty()) {
            cleanHints.joinToString("\u0000")
        } else {
            primaryRaw
        }
        val baseHint = primaryRaw.substringBeforeLast('.')
            .lowercase(Locale.ROOT)
            .replace(Regex("[^a-z0-9_]"), "_")
            .trim('_')
            .take(28)
        val shortHash = if (fullSourceKey.isNotBlank()) shortSha256Hex(fullSourceKey, 8) else ""
        val baseId = when {
            baseHint.isNotBlank() && !baseHint.startsWith("import_") && shortHash.isNotEmpty() ->
                "imported_${baseHint}_$shortHash"
            baseHint.isNotBlank() && !baseHint.startsWith("import_") ->
                "imported_$baseHint"
            shortHash.isNotEmpty() ->
                "imported_$shortHash"
            else ->
                "imported_${System.currentTimeMillis()}"
        }
        val existingRoots = managedGameRoots(lctx, gamesDir)
        var candidate = baseId
        var suffix = 2
        while (existingRoots.any { File(it, candidate).exists() }) {
            candidate = "${baseId}_$suffix"
            suffix++
        }
        return ResolvedImportTarget(
            destFolderName = candidate,
            gameId = GameList.buildCustomGameId(candidate),
            matchedEntry = null
        )
    }

    private fun buildImportSuccessMessage(
        lctx: Context,
        matchedEntry: ElfCatalogEntry?,
        explicitTargetGameId: String?
    ): String {
        if (explicitTargetGameId.isNullOrBlank() && matchedEntry != null) {
            val title = matchedEntry.localizedTitle(lctx)
            return GamepadBridge.tr(
                lctx,
                "已自动识别并添加到《$title》",
                "「$title」として自動認識・追加しました",
                "Auto-detected and added to \"$title\""
            )
        }
        return lctx.getString(R.string.import_success)
    }

    @JvmOverloads
    internal fun promoteLocalImport(
        gameRoot: File,
        finalDir: File,
        staging: File,
        sourceFolderName: String? = null,
        sourceWrappers: List<String> = emptyList(),
        encoding: String = AppSettings.ENCODING_AUTO
    ) {
        val stage = staging.canonicalFile
        val game = gameRoot.canonicalFile
        val wrapperNames = if (game == stage) {
            sourceWrappers
        } else {
            generateSequence(game.parentFile) { it.parentFile }
                .takeWhile { it != stage }
                .map { it.name }
                .toList() + listOfNotNull(sourceFolderName) + sourceWrappers
        }
        GameCatalog.preserveLocalAi5Edition(
            gameRoot, finalDir.name, sourceFolderName.takeIf { game == stage }, wrapperNames, encoding
        )
        replaceDirectoryAtomically(gameRoot, finalDir)
    }

    private fun replaceDirectoryAtomically(staging: File, finalDir: File) {
        var backupOld: File? = null
        if (finalDir.exists()) {
            val candidate = File(finalDir.parentFile, ".import_old_${System.currentTimeMillis()}_${finalDir.name}")
            if (!finalDir.renameTo(candidate)) {
                throw IOException("Cannot back up existing ${finalDir.name}; existing installation preserved")
            }
            backupOld = candidate
        }
        if (!staging.renameTo(finalDir)) {
            backupOld?.let { old ->
                if (!finalDir.exists()) old.renameTo(finalDir)
            }
            throw IOException("Failed to move imported files to ${finalDir.name}")
        }
        backupOld?.let { runCatching { AppStorage.trashDirectoryAsync(it) } }
    }

    private fun listSafChildren(context: Context, treeUri: Uri, parentDocId: String): List<SafDocument> {
        val childUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, parentDocId)
        val projection = arrayOf(
            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE,
            DocumentsContract.Document.COLUMN_SIZE
        )
        val result = mutableListOf<SafDocument>()
        val cursor = context.contentResolver.query(childUri, projection, null, null, null)
            ?: throw IOException("Cannot read selected directory")
        cursor.use { c ->
            val idIdx = c.getColumnIndex(DocumentsContract.Document.COLUMN_DOCUMENT_ID)
            val nameIdx = c.getColumnIndex(DocumentsContract.Document.COLUMN_DISPLAY_NAME)
            val mimeIdx = c.getColumnIndex(DocumentsContract.Document.COLUMN_MIME_TYPE)
            val sizeIdx = c.getColumnIndex(DocumentsContract.Document.COLUMN_SIZE)
            if (idIdx < 0 || nameIdx < 0) return result
            while (c.moveToNext()) {
                if (c.isNull(idIdx) || c.isNull(nameIdx)) continue
                val docId = c.getString(idIdx)?.takeIf { it.isNotEmpty() } ?: continue
                val name = c.getString(nameIdx)?.takeIf { it.isNotEmpty() } ?: continue
                val mime = if (mimeIdx >= 0 && !c.isNull(mimeIdx)) c.getString(mimeIdx) else null
                val size = if (sizeIdx >= 0 && !c.isNull(sizeIdx)) {
                    runCatching { c.getLong(sizeIdx) }.getOrDefault(-1L)
                } else -1L
                result.add(
                    SafDocument(
                        docId = docId,
                        uri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId),
                        name = name,
                        isDir = mime == DocumentsContract.Document.MIME_TYPE_DIR,
                        size = size
                    )
                )
            }
        }
        return result
    }

    private fun findSafGameRoot(
        context: Context,
        treeUri: Uri,
        rootDocId: String,
        cancelled: AtomicBoolean
    ): SafGameRoot? {
        data class QueueEntry(
            val docId: String,
            val folderName: String,
            val depth: Int,
            val ancestors: List<String>
        )
        data class Candidate(
            val root: SafGameRoot,
            val hasAssets: Boolean,
            val assetBytes: Long,
            val assetCount: Int
        )
        val queue = ArrayDeque<QueueEntry>()
        val visited = HashSet<String>()
        val rootName = rootDocId.substringAfterLast(':').substringAfterLast('/')
        queue.add(QueueEntry(rootDocId, rootName, 0, emptyList()))
        visited.add(rootDocId)

        val assetExts = setOf("arc", "dat", "mes", "awd", "awf", "bin", "vsd", "gpx", "gp8", "gcc", "g24", "akb")
        val candidates = ArrayList<Candidate>()
        var sawUnsupportedAvKing = false
        while (queue.isNotEmpty()) {
            if (cancelled.get()) throw InstallCancelledException()
            val (docId, folderName, depth, ancestors) = queue.removeFirst()
            val children = listSafChildren(context, treeUri, docId)
            val files = children.filterNot { it.isDir }
            val fileNames = files.map { it.name }
            if (GameCatalog.isUnsupportedAvKingFileNames(fileNames)) {
                sawUnsupportedAvKing = true
            }
            if (looksLikeElfGameFileSet(fileNames)) {
                var assetBytes = 0L
                var assetCount = 0
                for (f in files) {
                    val ext = f.name.lowercase(Locale.ROOT).substringAfterLast('.', "")
                    if (ext in assetExts) {
                        assetCount++
                        assetBytes += f.size.coerceAtLeast(0L)
                    }
                }
                candidates += Candidate(
                    root = SafGameRoot(docId, folderName, children, ancestors),
                    hasAssets = assetCount > 0,
                    assetBytes = assetBytes,
                    assetCount = assetCount
                )
            }
            if (depth < MAX_SAF_SEARCH_DEPTH) {
                val childAncestors = if (folderName.isNotBlank()) ancestors + folderName else ancestors
                children
                    .filter {
                        it.isDir && !it.name.startsWith(".") && !shouldSkipImportEntry(it.name, isDir = true)
                    }
                    .sortedBy { it.name }
                    .forEach { child ->
                        if (visited.add(child.docId)) {
                            queue.add(QueueEntry(child.docId, child.name, depth + 1, childAncestors))
                        }
                    }
            }
        }
        val winner = candidates.minWithOrNull(
            compareByDescending<Candidate> { it.hasAssets }
                .thenByDescending { it.assetBytes }
                .thenByDescending { it.assetCount }
                .thenBy { it.root.docId }
        )?.root
        if (winner == null && sawUnsupportedAvKing) {
            throw IOException(unsupportedAvKingMessage(AppSettings.wrapThemeContext(context)))
        }
        return winner
    }

    fun startLocalFolderImport(context: Context, treeUri: Uri, targetGameId: String?) {
        if (AppStorage.isMigrationInProgress()) {
            val appCtx = context.applicationContext
            mainHandler.post { AppStorage.notifyMigrationInProgress(appCtx) }
            return
        }
        if (AppStorage.isClearingCache()) {
            val appCtx = context.applicationContext
            mainHandler.post { AppStorage.notifyCacheClearInProgress(appCtx) }
            return
        }
        if (!installLock.compareAndSet(false, true)) return
        val appCtx = context.applicationContext
        if (AppStorage.isMigrationInProgress()) {
            installLock.set(false)
            mainHandler.post { AppStorage.notifyMigrationInProgress(appCtx) }
            return
        }
        if (AppStorage.isClearingCache()) {
            installLock.set(false)
            mainHandler.post { AppStorage.notifyCacheClearInProgress(appCtx) }
            return
        }
        val lctx = AppSettings.wrapThemeContext(appCtx)
        if (!targetGameId.isNullOrBlank() &&
            isTargetGameRunning(appCtx, targetGameId, targetGameId)
        ) {
            installLock.set(false)
            mainHandler.post {
                Toast.makeText(
                    lctx,
                    GamepadBridge.tr(
                        lctx,
                        "该游戏正在后台运行，请先退出游戏后再重新导入",
                        "このゲームは実行中です。再インポート前にゲームを終了してください",
                        "This game is currently running. Please exit the game before re-importing."
                    ),
                    Toast.LENGTH_LONG
                ).show()
            }
            return
        }
        val sessionTitle = if (!targetGameId.isNullOrBlank()) {
            val entry = ElfRuntimeUtils.entryFor(lctx, targetGameId)
            "${lctx.getString(R.string.notif_title_local_game)} · ${entry.localizedTitle(lctx)}"
        } else {
            lctx.getString(R.string.notif_title_local_game)
        }
        val initialText = lctx.getString(R.string.import_scanning_folder)

        val cancelled = AtomicBoolean(false)
        activePaused = null
        activeCancelled = cancelled
        isBackgrounded.set(false)

        InstallForegroundService.pauseCallback = null
        InstallForegroundService.cancelCallback = { cancelled.set(true) }
        InstallForegroundService.startSession(
            context = appCtx,
            title = sessionTitle,
            initialText = initialText,
            initialPermille = null,
            isCancellable = true,
            isResumable = false,
            targetGameId = targetGameId
        )

        publish(
            InstallState.Installing(
                targetGameId = targetGameId,
                title = sessionTitle,
                text = initialText,
                permille = null,
                cancellable = true,
                resumable = false,
                backgrounded = false
            )
        )

        executor.execute {
            val gamesDir = AppStorage.gamesDir(appCtx)
            var staging: File? = null
            try {
                if (!targetGameId.isNullOrBlank() && !ElfRuntimeUtils.isBuiltInGameId(targetGameId)) {
                    resolveNonBuiltInTarget(lctx, gamesDir, targetGameId)
                }
                val rootDocId = DocumentsContract.getTreeDocumentId(treeUri)
                val gameRoot = findSafGameRoot(appCtx, treeUri, rootDocId, cancelled)
                    ?: throw IOException(lctx.getString(R.string.directory_no_game))

                val items = ArrayList<SafCopyItem>(256)
                var totalBytes = 0L
                val visitedDirs = HashSet<String>().apply { add(gameRoot.docId) }

                fun walkSaf(docs: List<SafDocument>, prefix: List<String>, depth: Int) {
                    if (cancelled.get()) throw InstallCancelledException()
                    for (doc in docs) {
                        if (cancelled.get()) throw InstallCancelledException()
                        if (shouldSkipImportEntry(doc.name, doc.isDir)) continue
                        if (doc.isDir) {
                            if (depth < MAX_SAF_COPY_DEPTH && visitedDirs.add(doc.docId)) {
                                walkSaf(listSafChildren(appCtx, treeUri, doc.docId), prefix + doc.name, depth + 1)
                            }
                        } else {
                            val normalizedSize = if (doc.size > 0L) doc.size else -1L
                            items.add(SafCopyItem(doc.uri, prefix + doc.name, doc.name, normalizedSize))
                            if (normalizedSize > 0L) {
                                totalBytes = ArchiveExtractor.saturatingAddBytes(totalBytes, normalizedSize)
                            }
                        }
                    }
                }
                walkSaf(gameRoot.children, emptyList(), 0)
                if (items.isEmpty()) {
                    throw IOException(lctx.getString(R.string.directory_no_game))
                }

                val availBefore = StatFs(gamesDir.absolutePath).availableBytes
                val requiredBefore = ArchiveExtractor.saturatingAddBytes(totalBytes, IMPORT_SPACE_MARGIN_BYTES)
                if (availBefore < requiredBefore) {
                    throw IOException(lctx.getString(R.string.import_no_space))
                }

                val stageDir = File(gamesDir, ".import_${System.currentTimeMillis()}").canonicalFile
                if (stageDir.parentFile != gamesDir.canonicalFile || !stageDir.mkdirs()) {
                    throw IOException("Cannot create import staging directory")
                }
                staging = stageDir
                AppStorage.ensureNoMedia(stageDir)
                val pathResolver = ArchiveExtractor.CaseInsensitivePathResolver(stageDir)

                val buffer = ByteArray(FOLDER_COPY_BUFFER_BYTES)
                var copied = 0L
                var lastUpdate = 0L
                var lastSpaceCheckCopied = 0L

                fun emitProgress(fileName: String, force: Boolean = false) {
                    val now = SystemClock.elapsedRealtime()
                    if (!force && now - lastUpdate < PROGRESS_THROTTLE_MS) return
                    lastUpdate = now
                    val permille = if (totalBytes > 0L) {
                        ((copied.toDouble() / totalBytes.toDouble()) * 1000.0).toInt().coerceIn(0, 1000)
                    } else null
                    val msg = if (totalBytes > 0L) {
                        val totalMb = (totalBytes / (1024L * 1024L)).toInt().coerceAtLeast(1)
                        val copiedMb = (copied / (1024L * 1024L)).toInt().coerceAtMost(totalMb)
                        lctx.getString(R.string.import_copy_progress, copiedMb, totalMb, fileName)
                    } else {
                        val copiedMb = (copied / (1024L * 1024L)).toInt()
                        lctx.getString(R.string.import_copy_progress_unknown, copiedMb, fileName)
                    }
                    InstallForegroundService.updateProgress(
                        context = appCtx,
                        text = msg,
                        newPermille = permille,
                        isCancellable = true,
                        isResumable = false,
                        forceImmediate = force
                    )
                    val bg = isBackgrounded.get()
                    publish(
                        InstallState.Installing(
                            targetGameId = targetGameId,
                            title = sessionTitle,
                            text = msg,
                            permille = permille,
                            cancellable = true,
                            resumable = false,
                            backgrounded = bg
                        )
                    )
                }

                emitProgress(items.first().displayName, force = true)

                for (item in items) {
                    if (cancelled.get()) throw InstallCancelledException()
                    if (item.size >= 4L * 1024L * 1024L || copied - lastSpaceCheckCopied >= 16L * 1024L * 1024L) {
                        lastSpaceCheckCopied = copied
                        val availNow = StatFs(gamesDir.absolutePath).availableBytes
                        val neededNow = ArchiveExtractor.saturatingAddBytes(
                            item.size.coerceAtLeast(0L),
                            IMPORT_SPACE_MARGIN_BYTES
                        )
                        if (availNow < neededNow) {
                            throw IOException(lctx.getString(R.string.import_no_space))
                        }
                    }

                    for (part in item.relParts) {
                        if (part.isEmpty() || part == "." || part == ".." || '/' in part || '\\' in part || '\u0000' in part) {
                            throw IOException("Invalid path segment: ${item.displayName}")
                        }
                    }
                    val targetFile = pathResolver.resolveFile(
                        item.relParts.joinToString("/"),
                        createParentDirs = true
                    ) ?: throw IOException("Invalid target path: ${item.displayName}")

                    val input = appCtx.contentResolver.openInputStream(item.uri)
                        ?: throw IOException("Cannot open ${item.displayName}")
                    var fileCopied = 0L
                    input.use { src ->
                        BufferedOutputStream(FileOutputStream(targetFile), FOLDER_COPY_BUFFER_BYTES).use { out ->
                            while (true) {
                                if (cancelled.get()) throw InstallCancelledException()
                                val count = src.read(buffer)
                                if (count < 0) break
                                out.write(buffer, 0, count)
                                fileCopied += count
                                copied += count
                                emitProgress(item.displayName)
                            }
                        }
                    }
                    if (item.size > 0L && fileCopied != item.size) {
                        Log.w(
                            "InstallManager",
                            "SAF COLUMN_SIZE mismatch for ${item.displayName}: copied=$fileCopied reported=${item.size} (clean EOF)"
                        )
                    }
                }

                if (cancelled.get()) throw InstallCancelledException()
                val (stagedRoot, detectedEngine) = GameList.findElfGameRoot(stageDir, 3)
                    ?: throw IOException(lctx.getString(R.string.directory_no_game))
                val rootFolderName = rootDocId.substringAfterLast(':').substringAfterLast('/')
                val folderHints = buildList<String> {
                    if (gameRoot.folderName.isNotBlank()) add(gameRoot.folderName)
                    for (anc in gameRoot.ancestorNames.asReversed()) {
                        if (anc.isNotBlank() && none { it.equals(anc, ignoreCase = true) }) add(anc)
                    }
                    if (rootFolderName.isNotBlank() && none { it.equals(rootFolderName, ignoreCase = true) }) {
                        add(rootFolderName)
                    }
                }
                val resolved = resolveImportTarget(lctx, gamesDir, stagedRoot, detectedEngine, folderHints, targetGameId)

                if (isTargetGameRunning(appCtx, resolved.gameId, resolved.destFolderName)) {
                    throw IOException(
                        GamepadBridge.tr(
                            lctx,
                            "该游戏正在后台运行，请先退出游戏后再重新导入",
                            "このゲームは実行中です。再インポート前にゲームを終了してください",
                            "This game is currently running. Please exit the game before re-importing."
                        )
                    )
                }

                promoteLocalImport(
                    stagedRoot, File(gamesDir, resolved.destFolderName), stageDir, gameRoot.folderName, gameRoot.ancestorNames,
                    AppSettings.getGameEncodingOverride(appCtx, resolved.gameId)
                )
                GameList.invalidateScanCache(appCtx)

                val successMsg = buildImportSuccessMessage(lctx, resolved.matchedEntry, targetGameId)
                val wasBackgrounded = isBackgrounded.get()
                InstallForegroundService.finishSessionSucceeded(appCtx, postResultNotification = wasBackgrounded || listeners.isEmpty())
                publish(InstallState.Succeeded(resolved.gameId, successMsg))
            } catch (_: InstallCancelledException) {
                InstallForegroundService.finishSessionCancelled(appCtx)
                publish(InstallState.Cancelled(targetGameId, paused = false))
            } catch (e: GameList.InstallFailureException) {
                val errMsg = lctx.getString(e.messageRes)
                val wasBackgrounded = isBackgrounded.get()
                InstallForegroundService.finishSessionFailed(appCtx, errMsg, postResultNotification = wasBackgrounded || listeners.isEmpty())
                publish(InstallState.Failed(targetGameId, errMsg))
            } catch (e: Throwable) {
                val errMsg = e.message ?: e.javaClass.simpleName
                val wasBackgrounded = isBackgrounded.get()
                InstallForegroundService.finishSessionFailed(appCtx, errMsg, postResultNotification = wasBackgrounded || listeners.isEmpty())
                publish(InstallState.Failed(targetGameId, errMsg))
            } finally {
                staging?.let { dir ->
                    if (dir.exists()) runCatching { AppStorage.trashDirectoryAsync(dir) }
                }
                isBackgrounded.set(false)
                activePaused = null
                activeCancelled = null
                InstallForegroundService.pauseCallback = null
                InstallForegroundService.cancelCallback = null
                installLock.set(false)
            }
        }
    }

    private fun publish(newState: InstallState) {
        state = newState
        mainHandler.post {
            for (l in listeners) {
                try {
                    l(newState)
                } catch (_: Throwable) {
                }
            }
        }
    }

    fun bindProgressDialog(
        activity: Activity,
        existing: Dialog?,
        st: InstallState.Installing,
        accentColor: Int
    ): Dialog {
        val dlg = existing ?: Dialog(activity).apply {
            setContentView(R.layout.progress_dialog)
            setCancelable(false)
            setCanceledOnTouchOutside(false)
        }
        val onColor = UiKit.accentOnSurface(activity, accentColor)
        dlg.setTitle(st.title)
        dlg.findViewById<TextView>(R.id.text)?.text = st.text
        dlg.findViewById<ProgressBar>(R.id.progress_bar)?.apply {
            visibility = View.VISIBLE
            indeterminateTintList = ColorStateList.valueOf(onColor)
            progressTintList = ColorStateList.valueOf(onColor)
            if (st.permille != null) {
                isIndeterminate = false
                max = 1000
                progress = st.permille.coerceIn(0, 1000)
            } else {
                isIndeterminate = true
            }
        }
        dlg.findViewById<Button>(R.id.btn_bg_install)?.apply {
            visibility = View.VISIBLE
            setTextColor(onColor)
            setOnClickListener { moveToBackground(activity) }
        }
        dlg.findViewById<Button>(R.id.btn_pause_install)?.apply {
            visibility = if (st.cancellable && st.resumable) View.VISIBLE else View.GONE
            setTextColor(onColor)
            setOnClickListener { pauseCurrent() }
        }
        dlg.findViewById<Button>(R.id.btn_cancel_install)?.apply {
            visibility = if (st.cancellable) View.VISIBLE else View.GONE
            setOnClickListener { cancelCurrent() }
        }
        if (!dlg.isShowing && !activity.isFinishing && !activity.isDestroyed) {
            dlg.show()
        }
        return dlg
    }

    fun showIndefiniteDialog(
        activity: Activity,
        title: String,
        message: String,
        accentColor: Int
    ): Dialog {
        val onColor = UiKit.accentOnSurface(activity, accentColor)
        val dlg = Dialog(activity).apply {
            setContentView(R.layout.progress_dialog)
            setTitle(title)
            setCancelable(false)
            setCanceledOnTouchOutside(false)
            findViewById<TextView>(R.id.text)?.text = message
            findViewById<ProgressBar>(R.id.progress_bar)?.apply {
                visibility = View.VISIBLE
                isIndeterminate = true
                indeterminateTintList = ColorStateList.valueOf(onColor)
                progressTintList = ColorStateList.valueOf(onColor)
            }
            findViewById<View>(R.id.btn_bg_install)?.visibility = View.GONE
            findViewById<View>(R.id.btn_pause_install)?.visibility = View.GONE
            findViewById<View>(R.id.btn_cancel_install)?.visibility = View.GONE
        }
        if (!activity.isFinishing && !activity.isDestroyed) {
            dlg.show()
        }
        return dlg
    }
}
