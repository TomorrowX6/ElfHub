package io.github.elfhub

import android.app.Activity
import android.app.AlertDialog
import android.app.Application
import android.app.Dialog
import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.content.pm.Signature
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.StatFs
import android.provider.Settings
import android.text.method.LinkMovementMethod
import android.util.Log
import android.util.TypedValue
import android.view.Gravity
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import java.io.BufferedOutputStream
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.lang.ref.WeakReference
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest
import java.util.Locale
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

object AppUpdater {
    private const val TAG = "AppUpdater"
    private const val CONNECT_TIMEOUT_MS = 15_000
    private const val READ_TIMEOUT_MS = 30_000
    private const val MAX_REDIRECTS = 6
    private const val APK_SPACE_MARGIN_BYTES = 32L * 1024L * 1024L

    @Volatile
    private var cachedRelease: UpdateCheck.ReleaseInfo? = null

    @Volatile
    private var pendingInstallApk: File? = null

    @Volatile
    private var pendingInstallNeedsPrompt: Boolean = false

    @Volatile
    private var activePermissionDialog: WeakReference<AlertDialog>? = null

    private val downloadActive = AtomicBoolean(false)
    private val resumeVerifyInFlight = AtomicBoolean(false)
    private val lifecycleRegistered = AtomicBoolean(false)
    private val SHA256_HEX_REGEX = Regex("^[0-9a-fA-F]{64}$")
    private val SAFE_APK_NAME_REGEX = Regex("""[^A-Za-z0-9._\-]""")
    private val trackedDialogs = mutableListOf<Pair<WeakReference<Activity>, WeakReference<Dialog>>>()

    fun isDownloadActive(): Boolean = downloadActive.get()

    fun hasPendingInstall(): Boolean {
        val pending = pendingInstallApk ?: return false
        if (!pending.isFile) {
            clearPendingInstall(deleteApk = false)
            return false
        }
        return true
    }

    fun clearPendingForTest() {
        cachedRelease = null
        pendingInstallApk = null
        pendingInstallNeedsPrompt = false
        activePermissionDialog = null
        downloadActive.set(false)
        resumeVerifyInFlight.set(false)
        synchronized(trackedDialogs) { trackedDialogs.clear() }
    }

    private fun clearPendingInstall(deleteApk: Boolean = false) {
        val prev = pendingInstallApk
        pendingInstallApk = null
        pendingInstallNeedsPrompt = false
        if (deleteApk && prev != null) {
            runCatching { if (prev.isFile) prev.delete() }
        }
    }

    fun getAvailableRelease(): UpdateCheck.ReleaseInfo? = cachedRelease

    fun setAvailableRelease(release: UpdateCheck.ReleaseInfo?) {
        cachedRelease = release
    }

    private fun ensureLifecycleCallback(activity: Activity) {
        if (!lifecycleRegistered.compareAndSet(false, true)) return
        val app = activity.application ?: run {
            lifecycleRegistered.set(false)
            return
        }
        app.registerActivityLifecycleCallbacks(object : Application.ActivityLifecycleCallbacks {
            override fun onActivityCreated(a: Activity, savedInstanceState: Bundle?) = Unit
            override fun onActivityStarted(a: Activity) = Unit
            override fun onActivityResumed(a: Activity) = Unit
            override fun onActivityPaused(a: Activity) = Unit
            override fun onActivityStopped(a: Activity) = Unit
            override fun onActivitySaveInstanceState(a: Activity, outState: Bundle) = Unit
            override fun onActivityDestroyed(a: Activity) {
                dismissDialogsFor(a)
            }
        })
    }

    private fun trackDialog(activity: Activity, dlg: Dialog) {
        ensureLifecycleCallback(activity)
        synchronized(trackedDialogs) {
            trackedDialogs.removeAll { it.first.get() == null || it.second.get() == null || it.second.get()?.isShowing != true }
            trackedDialogs.add(WeakReference(activity) to WeakReference(dlg))
        }
    }

    private fun dismissDialogsFor(activity: Activity) {
        val toDismiss = synchronized(trackedDialogs) {
            val matches = mutableListOf<Dialog>()
            val it = trackedDialogs.iterator()
            while (it.hasNext()) {
                val pair = it.next()
                val owner = pair.first.get()
                val dlg = pair.second.get()
                if (owner == null || dlg == null || owner === activity) {
                    if (owner === activity && dlg != null) {
                        matches.add(dlg)
                    }
                    it.remove()
                }
            }
            matches
        }
        for (dlg in toDismiss) {
            try {
                if (dlg.isShowing) dlg.dismiss()
            } catch (_: Throwable) {
            }
        }
    }

    private fun styleDialog(activity: Activity, dlg: Dialog) {
        trackDialog(activity, dlg)
        HighRefreshRate.apply(dlg)
        if (CustomPalette.activeTokens(activity) != null) {
            CustomPalette.applyToDialog(dlg)
        } else if (dlg is AlertDialog) {
            UiKit.tintAlertDialog(dlg, UiKit.primaryColor(activity))
        }
    }

    fun checkInBackground(
        activity: Activity,
        onUpdateFound: (UpdateCheck.ReleaseInfo) -> Unit
    ) {
        if (activity.isFinishing || activity.isDestroyed) return
        val lang = AppSettings.resolveLocale(activity).language
        Thread({
            val result = UpdateCheck.checkForUpdate(
                currentCommit = BuildConfig.GIT_COMMIT,
                currentVersion = BuildConfig.VERSION_NAME,
                currentVersionCode = BuildConfig.VERSION_CODE,
                lang = lang
            )
            if (result is UpdateCheck.CheckResult.UpdateAvailable) {
                cachedRelease = result.release
                activity.runOnUiThread {
                    if (!activity.isFinishing && !activity.isDestroyed && AppSettings.isUpdateCheckEnabled(activity)) {
                        onUpdateFound(result.release)
                    }
                }
            }
        }, "ElfHub update check").apply { isDaemon = true }.start()
    }

    fun checkManually(
        activity: Activity,
        onFinished: (() -> Unit)? = null,
        onUpdateFound: ((UpdateCheck.ReleaseInfo) -> Unit)? = null
    ) {
        if (activity.isFinishing || activity.isDestroyed) return
        val cancelled = AtomicBoolean(false)
        val checkingDlg = buildIndeterminateDialog(
            activity = activity,
            message = activity.getString(R.string.update_checking_message),
            onCancel = { cancelled.set(true) }
        )
        checkingDlg.show()
        styleDialog(activity, checkingDlg)

        val appCtx = activity.applicationContext
        val lang = AppSettings.resolveLocale(activity).language
        Thread({
            val result = UpdateCheck.checkForUpdate(
                currentCommit = BuildConfig.GIT_COMMIT,
                currentVersion = BuildConfig.VERSION_NAME,
                currentVersionCode = BuildConfig.VERSION_CODE,
                lang = lang
            )
            activity.runOnUiThread {
                if (checkingDlg.isShowing) {
                    try {
                        checkingDlg.dismiss()
                    } catch (_: Throwable) {
                    }
                }
                if (cancelled.get() || activity.isFinishing || activity.isDestroyed) return@runOnUiThread
                when (result) {
                    is UpdateCheck.CheckResult.UpdateAvailable -> {
                        cachedRelease = result.release
                        onUpdateFound?.invoke(result.release)
                        onFinished?.invoke()
                        showUpdateDialog(activity, result.release)
                    }
                    is UpdateCheck.CheckResult.UpToDate -> {
                        cachedRelease = null
                        onFinished?.invoke()
                        Toast.makeText(
                            appCtx,
                            activity.getString(R.string.update_already_latest, BuildConfig.VERSION_NAME),
                            Toast.LENGTH_SHORT
                        ).show()
                    }
                    is UpdateCheck.CheckResult.Failed -> {
                        onFinished?.invoke()
                        showCheckFailedDialog(activity, onFinished, onUpdateFound)
                    }
                }
            }
        }, "ElfHub manual update check").apply { isDaemon = true }.start()
    }

    private fun showCheckFailedDialog(
        activity: Activity,
        onFinished: (() -> Unit)?,
        onUpdateFound: ((UpdateCheck.ReleaseInfo) -> Unit)?
    ) {
        if (activity.isFinishing || activity.isDestroyed) return
        val dlg = AlertDialog.Builder(activity)
            .setTitle(R.string.update_check_failed_title)
            .setMessage(R.string.update_check_failed_message)
            .setPositiveButton(R.string.update_action_retry) { _, _ ->
                checkManually(activity, onFinished, onUpdateFound)
            }
            .setNeutralButton(R.string.update_action_release_page) { _, _ ->
                openUrl(activity, UpdateCheck.latestReleasesWebUrl())
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
        styleDialog(activity, dlg)
    }

    fun showUpdateDialog(activity: Activity, release: UpdateCheck.ReleaseInfo): AlertDialog? {
        if (activity.isFinishing || activity.isDestroyed) return null
        val density = activity.resources.displayMetrics.density
        fun dp(v: Int): Int = (v * density + 0.5f).toInt()

        val container = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(24), dp(8), dp(24), dp(4))
        }

        val versionSummary = buildString {
            append(activity.getString(R.string.update_dialog_version_line, BuildConfig.VERSION_NAME, release.tag))
            if (release.apkSize > 0L) {
                append(" · ")
                append(formatSize(release.apkSize))
            }
        }
        val versionTv = TextView(activity).apply {
            text = versionSummary
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f)
            setTextColor(UiKit.primaryColor(activity))
            setPadding(0, 0, 0, dp(10))
        }
        container.addView(versionTv)

        val notesScroll = ScrollView(activity).apply {
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
            addView(
                TextView(activity).apply {
                    id = R.id.update_release_notes
                    text = ReleaseNotesMarkdown.render(activity, release.notes)
                    setLinkTextColor(UiKit.primaryColor(activity))
                    movementMethod = LinkMovementMethod.getInstance()
                    setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f)
                    setTextColor(activity.getColor(R.color.ui_text_secondary))
                    setLineSpacing(dp(2).toFloat(), 1f)
                }
            )
        }
        container.addView(notesScroll)

        val builder = AlertDialog.Builder(activity)
            .setTitle(activity.getString(R.string.update_dialog_title, release.tag))
            .setView(container)
            .setNeutralButton(R.string.update_action_release_page) { _, _ ->
                openUrl(activity, release.releaseUrl)
            }
            .setNegativeButton(R.string.update_action_later, null)

        if (release.downloadUrls.isNotEmpty()) {
            builder.setPositiveButton(R.string.update_action_now) { _, _ ->
                startDownloadAndInstall(activity, release)
            }
        } else {
            builder.setPositiveButton(R.string.update_action_release_page) { _, _ ->
                openUrl(activity, release.releaseUrl)
            }
        }

        val dlg = builder.show()
        styleDialog(activity, dlg)
        return dlg
    }

    fun startDownloadAndInstall(activity: Activity, release: UpdateCheck.ReleaseInfo) {
        if (activity.isFinishing || activity.isDestroyed) return
        if (release.downloadUrls.isEmpty()) {
            openUrl(activity, release.releaseUrl)
            return
        }
        if (AppStorage.isClearingCache()) {
            AppStorage.notifyCacheClearInProgress(activity)
            return
        }
        if (!downloadActive.compareAndSet(false, true)) {
            Toast.makeText(activity, R.string.update_download_in_progress, Toast.LENGTH_SHORT).show()
            return
        }
        if (AppStorage.isClearingCache()) {
            downloadActive.set(false)
            AppStorage.notifyCacheClearInProgress(activity)
            return
        }
        clearPendingInstall(deleteApk = false)

        val dir = UpdateApkProvider.updatesDir(activity)
        val safeName = sanitizeApkFileName(release.apkName, release.tag)
        val targetApk = File(dir, safeName)

        val cancelled = AtomicBoolean(false)
        val activeConnRef = AtomicReference<HttpURLConnection?>(null)
        val density = activity.resources.displayMetrics.density
        fun dp(v: Int): Int = (v * density + 0.5f).toInt()

        val statusTv = TextView(activity).apply {
            text = activity.getString(R.string.update_downloading_preparing)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
            setTextColor(activity.getColor(R.color.ui_text_primary))
        }
        val progressBar = ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal).apply {
            isIndeterminate = true
            max = 1000
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = dp(12)
                bottomMargin = dp(8)
            }
        }
        val detailTv = TextView(activity).apply {
            text = if (release.apkSize > 0L) {
                "0.0 MB / ${formatSize(release.apkSize)}"
            } else {
                ""
            }
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
            setTextColor(activity.getColor(R.color.ui_text_secondary))
        }
        val content = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(24), dp(14), dp(24), dp(8))
            addView(statusTv)
            addView(progressBar)
            addView(detailTv)
        }

        val progressDlg = AlertDialog.Builder(activity)
            .setTitle(activity.getString(R.string.update_downloading_title, release.tag))
            .setView(content)
            .setCancelable(false)
            .setNegativeButton(R.string.cancel) { _, _ ->
                cancelled.set(true)
                activeConnRef.getAndSet(null)?.let { conn ->
                    Thread({ runCatching { conn.disconnect() } }, "ElfHubUpdateCancel").apply { isDaemon = true }.start()
                }
            }
            .show()
        styleDialog(activity, progressDlg)

        val appCtx = activity.applicationContext
        val application = appCtx as? Application
        val mainHandler = Handler(Looper.getMainLooper())
        val lifecycleUnregistered = AtomicBoolean(false)
        var downloadLifecycleCb: Application.ActivityLifecycleCallbacks? = null
        var resumedActivityRef: WeakReference<Activity>? =
            if (activity is LauncherActivity || activity is SettingsActivity) WeakReference(activity) else null
        fun unregisterDownloadLifecycle() {
            val cb = downloadLifecycleCb ?: return
            if (lifecycleUnregistered.compareAndSet(false, true)) {
                application?.unregisterActivityLifecycleCallbacks(cb)
            }
        }
        if (application != null) {
            val cb = object : Application.ActivityLifecycleCallbacks {
                override fun onActivityCreated(a: Activity, savedInstanceState: Bundle?) = Unit
                override fun onActivityStarted(a: Activity) = Unit
                override fun onActivityResumed(a: Activity) {
                    if (a is LauncherActivity || a is SettingsActivity) {
                        resumedActivityRef = WeakReference(a)
                    }
                }
                override fun onActivityPaused(a: Activity) {
                    if (resumedActivityRef?.get() === a) {
                        resumedActivityRef = null
                    }
                }
                override fun onActivityStopped(a: Activity) = Unit
                override fun onActivitySaveInstanceState(a: Activity, outState: Bundle) = Unit
                override fun onActivityDestroyed(a: Activity) {
                    if (resumedActivityRef?.get() === a) {
                        resumedActivityRef = null
                    }
                    if (a === activity && progressDlg.isShowing) {
                        try {
                            progressDlg.dismiss()
                        } catch (_: Throwable) {
                        }
                    }
                }
            }
            downloadLifecycleCb = cb
            application.registerActivityLifecycleCallbacks(cb)
        }

        Thread({
            var partFile: File? = null
            var errorMessage: String? = null
            var succeeded = false
            try {
                if (!dir.exists()) dir.mkdirs()

                val effectiveSha256 = release.sha256?.takeIf { it.isNotBlank() }
                    ?: UpdateCheck.fetchSha256ForAsset(
                        tag = release.tag,
                        apkName = release.apkName,
                        timeoutMs = 5_000
                    )

                // Verify cached APK off the UI thread before hitting the network.
                if (targetApk.isFile) {
                    activity.runOnUiThread {
                        if (progressDlg.isShowing && !activity.isFinishing && !activity.isDestroyed) {
                            progressBar.isIndeterminate = true
                            statusTv.text = activity.getString(R.string.update_verifying_package)
                        }
                    }
                    if (verifyApkIntegrity(targetApk, release.apkSize, effectiveSha256) &&
                        verifyApkPackage(appCtx, targetApk)
                    ) {
                        succeeded = true
                    }
                }
                if (!succeeded && !cancelled.get()) {
                    cleanStaleUpdateFiles(dir, keepName = safeName)
                    checkFreeSpaceForApk(dir, release.apkSize)
                    partFile = File(dir, "$safeName.part")
                    if (partFile.exists()) partFile.delete()

                    var lastError: Exception? = null
                    for (url in release.downloadUrls) {
                        if (cancelled.get()) break
                        try {
                            if (partFile.exists()) partFile.delete()
                            val dl = downloadWithRedirects(
                                urlStr = url,
                                destFile = partFile,
                                expectedSize = release.apkSize,
                                cancelled = cancelled,
                                activeConnRef = activeConnRef
                            ) { downloaded, total ->
                                activity.runOnUiThread {
                                    if (!progressDlg.isShowing || activity.isFinishing || activity.isDestroyed) return@runOnUiThread
                                    if (total > 0L) {
                                        val permille = ((downloaded * 1000L) / total).toInt().coerceIn(0, 1000)
                                        val pct = (permille / 10).coerceIn(0, 100)
                                        progressBar.isIndeterminate = false
                                        progressBar.progress = permille
                                        statusTv.text = activity.getString(R.string.update_downloading_percent, pct)
                                        detailTv.text = "${formatSize(downloaded)} / ${formatSize(total)}"
                                    } else {
                                        progressBar.isIndeterminate = true
                                        statusTv.text = activity.getString(R.string.update_downloading_preparing)
                                        detailTv.text = formatSize(downloaded)
                                    }
                                }
                            }
                            if (cancelled.get()) break

                            activity.runOnUiThread {
                                if (progressDlg.isShowing && !activity.isFinishing && !activity.isDestroyed) {
                                    progressBar.isIndeterminate = true
                                    statusTv.text = activity.getString(R.string.update_verifying_package)
                                }
                            }

                            if (!verifyApkIntegrity(partFile, release.apkSize, effectiveSha256, precomputedSha256 = dl.sha256Hex)) {
                                throw IOException("Downloaded APK failed integrity verification")
                            }
                            if (!verifyApkPackage(appCtx, partFile)) {
                                throw IOException("Downloaded APK package or signing certificate mismatch")
                            }
                            if (targetApk.exists() && !targetApk.delete()) {
                                throw IOException("Could not replace existing cached APK")
                            }
                            if (!partFile.renameTo(targetApk)) {
                                throw IOException("Could not finalize downloaded APK")
                            }
                            succeeded = true
                            break
                        } catch (e: Exception) {
                            Log.w(TAG, "Update download failed for $url", e)
                            lastError = e
                        }
                    }

                    if (!succeeded && !cancelled.get()) {
                        errorMessage = lastError?.message
                    }
                }
            } catch (e: Exception) {
                Log.w(TAG, "Unexpected update error", e)
                errorMessage = e.message
            } finally {
                if (succeeded && !cancelled.get()) {
                    // Record before releasing downloadActive so rotation/destroy or cache cleanup never loses the verified APK.
                    pendingInstallApk = targetApk
                } else {
                    try {
                        partFile?.delete()
                    } catch (_: Throwable) {
                    }
                }
                downloadActive.set(false)
            }

            mainHandler.post {
                unregisterDownloadLifecycle()
                if (progressDlg.isShowing) {
                    try {
                        progressDlg.dismiss()
                    } catch (_: Throwable) {
                    }
                }
                val deliveryActivity = if (!activity.isFinishing && !activity.isDestroyed) {
                    activity
                } else {
                    resumedActivityRef?.get()?.takeIf { !it.isFinishing && !it.isDestroyed }
                }
                if (deliveryActivity == null) {
                    if (succeeded && !cancelled.get()) {
                        pendingInstallApk = targetApk
                        pendingInstallNeedsPrompt = true
                    }
                    return@post
                }
                when {
                    cancelled.get() -> {
                        if (pendingInstallApk == targetApk) clearPendingInstall(deleteApk = false)
                        Toast.makeText(appCtx, R.string.install_cancelled_toast, Toast.LENGTH_SHORT).show()
                    }
                    succeeded -> {
                        installApk(deliveryActivity, targetApk, alreadyVerified = true)
                    }
                    else -> {
                        val dlg = AlertDialog.Builder(deliveryActivity)
                            .setTitle(R.string.update_download_failed_title)
                            .setMessage(
                                if (!errorMessage.isNullOrBlank()) {
                                    deliveryActivity.getString(R.string.update_download_failed_detail, errorMessage)
                                } else {
                                    deliveryActivity.getString(R.string.update_download_failed_message)
                                }
                            )
                            .setPositiveButton(R.string.update_action_retry) { _, _ ->
                                startDownloadAndInstall(deliveryActivity, release)
                            }
                            .setNeutralButton(R.string.update_action_release_page) { _, _ ->
                                openUrl(deliveryActivity, release.releaseUrl)
                            }
                            .setNegativeButton(R.string.cancel, null)
                            .show()
                        styleDialog(deliveryActivity, dlg)
                    }
                }
            }
        }, "ElfHub APK updater").apply { isDaemon = true }.start()
    }

    fun installApk(activity: Activity, apkFile: File, alreadyVerified: Boolean = false): Boolean {
        if (activity.isFinishing || activity.isDestroyed) return false
        pendingInstallNeedsPrompt = false
        if (!alreadyVerified) {
            if (!apkFile.isFile) {
                if (pendingInstallApk == apkFile) clearPendingInstall(deleteApk = false)
                return false
            }
            if (!verifyApkPackage(activity.applicationContext, apkFile)) {
                if (pendingInstallApk == apkFile) {
                    clearPendingInstall(deleteApk = true)
                } else {
                    runCatching { apkFile.delete() }
                }
                Toast.makeText(activity, R.string.update_install_launch_failed, Toast.LENGTH_LONG).show()
                return false
            }
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && !activity.packageManager.canRequestPackageInstalls()) {
            pendingInstallApk = apkFile
            if (activePermissionDialog?.get()?.isShowing == true) {
                return false
            }
            val dlg = AlertDialog.Builder(activity)
                .setTitle(R.string.update_install_permission_title)
                .setMessage(R.string.update_install_permission_message)
                .setPositiveButton(R.string.update_install_permission_grant) { _, _ ->
                    try {
                        val intent = Intent(
                            Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                            Uri.parse("package:${activity.packageName}")
                        )
                        activity.startActivity(intent)
                    } catch (_: ActivityNotFoundException) {
                        clearPendingInstall(deleteApk = false)
                        Toast.makeText(activity, R.string.update_install_launch_failed, Toast.LENGTH_LONG).show()
                    }
                }
                .setNegativeButton(R.string.cancel) { _, _ ->
                    clearPendingInstall(deleteApk = true)
                }
                .setOnCancelListener {
                    clearPendingInstall(deleteApk = true)
                }
                .create()
            dlg.setOnDismissListener {
                if (activePermissionDialog?.get() === dlg) {
                    activePermissionDialog = null
                }
            }
            dlg.show()
            activePermissionDialog = WeakReference(dlg)
            styleDialog(activity, dlg)
            return false
        }

        clearPendingInstall(deleteApk = false)
        val uri = UpdateApkProvider.uriFor(activity, apkFile)
        val intent = Intent(Intent.ACTION_VIEW).apply {
            setDataAndType(uri, UpdateApkProvider.APK_MIME_TYPE)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        return try {
            activity.startActivity(intent)
            true
        } catch (e: ActivityNotFoundException) {
            Log.w(TAG, "Failed to launch APK installer", e)
            Toast.makeText(activity, R.string.update_install_launch_failed, Toast.LENGTH_LONG).show()
            false
        }
    }

    fun resumePendingInstall(activity: Activity): Boolean {
        val pending = pendingInstallApk ?: return false
        if (activity.isFinishing || activity.isDestroyed) return false
        if (activePermissionDialog?.get()?.isShowing == true) {
            return false
        }
        val needsPrompt = pendingInstallNeedsPrompt
        if (!needsPrompt && Build.VERSION.SDK_INT >= Build.VERSION_CODES.O &&
            !activity.packageManager.canRequestPackageInstalls()
        ) {
            return false
        }
        if (!resumeVerifyInFlight.compareAndSet(false, true)) {
            return false
        }
        pendingInstallNeedsPrompt = false
        val appCtx = activity.applicationContext
        val actRef = WeakReference(activity)
        // Re-runs verification off the UI thread and either launches the installer (when permission
        // is granted) or prompts for unknown-app-sources permission once when returning from background.
        Thread({
            var fileExists = false
            val valid = try {
                fileExists = pending.isFile
                fileExists && verifyApkPackage(appCtx, pending)
            } catch (_: Throwable) {
                false
            } finally {
                resumeVerifyInFlight.set(false)
            }
            val target = actRef.get()
            if (target != null && !target.isFinishing && !target.isDestroyed) {
                target.runOnUiThread {
                    if (target.isFinishing || target.isDestroyed) return@runOnUiThread
                    if (pendingInstallApk != pending) return@runOnUiThread
                    if (activePermissionDialog?.get()?.isShowing == true) return@runOnUiThread
                    if (!fileExists) {
                        clearPendingInstall(deleteApk = false)
                        return@runOnUiThread
                    }
                    if (!valid) {
                        clearPendingInstall(deleteApk = true)
                        Toast.makeText(target, R.string.update_install_launch_failed, Toast.LENGTH_LONG).show()
                        return@runOnUiThread
                    }
                    installApk(target, pending, alreadyVerified = true)
                }
            } else if (!fileExists && pendingInstallApk == pending) {
                clearPendingInstall(deleteApk = false)
            }
        }, "ElfHub APK resume verify").apply { isDaemon = true }.start()
        return true
    }

    @JvmStatic
    fun sanitizeApkFileName(rawName: String, tag: String): String {
        val base = rawName.substringAfterLast('/').substringAfterLast('\\').trim()
        val safe = base.replace(SAFE_APK_NAME_REGEX, "_")
        if (safe.isNotEmpty() && !safe.contains("..") && safe.endsWith(".apk", ignoreCase = true)) {
            return safe
        }
        val cleanTag = tag.replace(SAFE_APK_NAME_REGEX, "_").ifEmpty { "latest" }
        return "ElfHub-$cleanTag.apk"
    }

    @JvmStatic
    fun verifyApkIntegrity(
        file: File,
        expectedSize: Long,
        expectedSha256: String?,
        precomputedSha256: String? = null
    ): Boolean {
        if (!file.isFile || file.length() < 4L) return false
        if (expectedSize > 0L && file.length() != expectedSize) return false
        val magic = ByteArray(4)
        FileInputStream(file).use { fis ->
            if (fis.read(magic) != 4) return false
        }
        if (magic[0] != 0x50.toByte() || magic[1] != 0x4B.toByte() ||
            magic[2] != 0x03.toByte() || magic[3] != 0x04.toByte()
        ) {
            return false
        }
        if (!expectedSha256.isNullOrBlank()) {
            val expected = expectedSha256.trim()
            if (!SHA256_HEX_REGEX.matches(expected)) return false
            val actual = precomputedSha256 ?: computeSha256(file)
            if (!actual.equals(expected, ignoreCase = true)) return false
        }
        return true
    }

    @Suppress("DEPRECATION")
    private fun extractSigningCertDigests(info: PackageInfo?): Set<String> {
        if (info == null) return emptySet()
        val sigs: Array<Signature>? = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            val si = info.signingInfo
            when {
                si == null -> info.signatures
                si.hasMultipleSigners() -> si.apkContentsSigners
                else -> si.apkContentsSigners ?: si.signingCertificateHistory
            }
        } else {
            info.signatures
        }
        if (sigs.isNullOrEmpty()) return emptySet()
        val md = MessageDigest.getInstance("SHA-256")
        return sigs.mapTo(HashSet()) { sig ->
            md.reset()
            md.digest(sig.toByteArray()).joinToString("") { "%02x".format(Locale.ROOT, it) }
        }
    }

    @Suppress("DEPRECATION")
    private fun verifyApkPackage(context: Context, file: File): Boolean {
        return try {
            val pm = context.packageManager
            val flags = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                PackageManager.GET_SIGNING_CERTIFICATES or PackageManager.GET_SIGNATURES
            } else {
                PackageManager.GET_SIGNATURES
            }
            val archiveInfo = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                pm.getPackageArchiveInfo(
                    file.absolutePath,
                    PackageManager.PackageInfoFlags.of(flags.toLong())
                )
            } else {
                pm.getPackageArchiveInfo(file.absolutePath, flags)
            }
            if (archiveInfo == null || archiveInfo.packageName != context.packageName) {
                return false
            }
            val installedInfo = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                pm.getPackageInfo(
                    context.packageName,
                    PackageManager.PackageInfoFlags.of(flags.toLong())
                )
            } else {
                pm.getPackageInfo(context.packageName, flags)
            }
            val archiveDigests = extractSigningCertDigests(archiveInfo)
            val installedDigests = extractSigningCertDigests(installedInfo)
            archiveDigests.isNotEmpty() && installedDigests.isNotEmpty() && archiveDigests == installedDigests
        } catch (t: Throwable) {
            Log.w(TAG, "APK package/signature verification failed", t)
            false
        }
    }

    @JvmStatic
    fun computeSha256(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        val buf = ByteArray(128 * 1024)
        FileInputStream(file).use { input ->
            while (true) {
                val n = input.read(buf)
                if (n < 0) break
                if (n > 0) digest.update(buf, 0, n)
            }
        }
        return digest.digest().joinToString("") { "%02x".format(Locale.ROOT, it) }
    }

    private data class DownloadResult(val bytesWritten: Long, val sha256Hex: String)

    private fun normalizeHost(rawHost: String?): String =
        rawHost?.trim()?.lowercase(Locale.ROOT)?.trimEnd('.').orEmpty()

    @JvmStatic
    fun isAllowedUpdateHost(host: String?): Boolean {
        val h = normalizeHost(host)
        if (h.isEmpty() || h.contains('@') || h.contains('/') || h.any { it.isWhitespace() }) {
            return false
        }
        return h == "elf.000.moe" ||
            h == "github.com" ||
            h.endsWith(".github.com") ||
            h == "githubusercontent.com" ||
            h.endsWith(".githubusercontent.com")
    }

    @JvmStatic
    @JvmOverloads
    fun isAllowedUpdateUrl(url: URL, initialHost: String? = null): Boolean {
        if (!url.protocol.equals("https", ignoreCase = true)) return false
        if (!url.userInfo.isNullOrEmpty()) return false
        val host = normalizeHost(url.host)
        if (host.isEmpty()) return false
        if (isAllowedUpdateHost(host)) return true
        val normInitial = normalizeHost(initialHost)
        return normInitial.isNotEmpty() && isAllowedUpdateHost(normInitial) && host == normInitial
    }

    private fun checkFreeSpaceForApk(dir: File, apkBytes: Long) {
        val targetDir = if (dir.exists()) dir else (dir.parentFile ?: dir)
        val needed = ArchiveExtractor.saturatingAddBytes(apkBytes.coerceAtLeast(0L), APK_SPACE_MARGIN_BYTES)
        val avail = try {
            StatFs(targetDir.absolutePath).availableBytes
        } catch (_: Throwable) {
            Long.MAX_VALUE
        }
        if (avail < needed) {
            throw IOException("Insufficient storage space (need ${formatSize(needed)}, available ${formatSize(avail)})")
        }
    }

    private fun downloadWithRedirects(
        urlStr: String,
        destFile: File,
        expectedSize: Long,
        cancelled: AtomicBoolean,
        activeConnRef: AtomicReference<HttpURLConnection?>? = null,
        onProgress: (downloaded: Long, total: Long) -> Unit
    ): DownloadResult {
        var currentUrl = URL(urlStr)
        if (!currentUrl.protocol.equals("https", ignoreCase = true)) {
            throw IOException("Refusing non-HTTPS update URL")
        }
        if (!isAllowedUpdateUrl(currentUrl)) {
            throw IOException("Refusing untrusted update URL: ${currentUrl.host}")
        }
        val initialHost = normalizeHost(currentUrl.host)
        var hops = 0
        while (hops <= MAX_REDIRECTS) {
            if (cancelled.get()) throw IOException("Cancelled")
            if (!currentUrl.protocol.equals("https", ignoreCase = true)) {
                throw IOException("Refusing non-HTTPS update URL")
            }
            if (!isAllowedUpdateUrl(currentUrl, initialHost)) {
                throw IOException("Refusing update redirect to untrusted URL: ${currentUrl.host}")
            }
            val conn = currentUrl.openConnection() as HttpURLConnection
            conn.instanceFollowRedirects = false
            conn.connectTimeout = CONNECT_TIMEOUT_MS
            conn.readTimeout = READ_TIMEOUT_MS
            conn.setRequestProperty("User-Agent", "ElfHub/${BuildConfig.VERSION_NAME}")
            activeConnRef?.set(conn)
            try {
                if (cancelled.get()) throw IOException("Cancelled")
                val code = conn.responseCode
                if (code == HttpURLConnection.HTTP_MOVED_PERM ||
                    code == HttpURLConnection.HTTP_MOVED_TEMP ||
                    code == HttpURLConnection.HTTP_SEE_OTHER ||
                    code == 307 ||
                    code == 308
                ) {
                    val location = conn.getHeaderField("Location")
                        ?: throw IOException("Redirect without Location header")
                    currentUrl = URL(currentUrl, location)
                    hops++
                    continue
                }
                if (code != HttpURLConnection.HTTP_OK) {
                    throw IOException("HTTP $code")
                }

                val headerLen = conn.contentLengthLong
                val totalBytes = when {
                    headerLen > 0L -> headerLen
                    expectedSize > 0L -> expectedSize
                    else -> -1L
                }
                destFile.parentFile?.let { checkFreeSpaceForApk(it, totalBytes) }
                val digest = MessageDigest.getInstance("SHA-256")
                val buf = ByteArray(64 * 1024)
                var written = 0L
                var lastReportMs = 0L
                conn.inputStream.use { input ->
                    BufferedOutputStream(FileOutputStream(destFile), 256 * 1024).use { output ->
                        while (true) {
                            if (cancelled.get()) throw IOException("Cancelled")
                            val read = input.read(buf)
                            if (read < 0) break
                            if (read == 0) continue
                            output.write(buf, 0, read)
                            digest.update(buf, 0, read)
                            written += read
                            val now = System.currentTimeMillis()
                            if (now - lastReportMs >= 100L) {
                                lastReportMs = now
                                onProgress(written, totalBytes)
                            }
                        }
                        output.flush()
                    }
                }
                onProgress(written, totalBytes)
                val sha = digest.digest().joinToString("") { "%02x".format(Locale.ROOT, it) }
                return DownloadResult(written, sha)
            } finally {
                activeConnRef?.compareAndSet(conn, null)
                runCatching { conn.disconnect() }
            }
        }
        throw IOException("Too many redirects")
    }

    private fun cleanStaleUpdateFiles(dir: File, keepName: String) {
        dir.listFiles()?.forEach { child ->
            if (child.name != keepName) {
                try {
                    child.delete()
                } catch (_: Throwable) {
                }
            }
        }
    }

    private fun formatSize(bytes: Long): String {
        if (bytes < 1024L * 1024L) {
            return String.format(Locale.ROOT, "%.0f KB", bytes / 1024.0)
        }
        return String.format(Locale.ROOT, "%.1f MB", bytes / (1024.0 * 1024.0))
    }

    private fun openUrl(activity: Activity, url: String) {
        try {
            activity.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
        } catch (_: ActivityNotFoundException) {
            Toast.makeText(activity, url, Toast.LENGTH_LONG).show()
        }
    }

    private fun buildIndeterminateDialog(
        activity: Activity,
        message: String,
        onCancel: () -> Unit
    ): Dialog {
        val density = activity.resources.displayMetrics.density
        fun dp(v: Int): Int = (v * density + 0.5f).toInt()
        val row = LinearLayout(activity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(24), dp(20), dp(24), dp(20))
            addView(
                ProgressBar(activity),
                LinearLayout.LayoutParams(dp(28), dp(28))
            )
            addView(
                TextView(activity).apply {
                    text = message
                    setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
                    setTextColor(activity.getColor(R.color.ui_text_primary))
                    setPadding(dp(16), 0, 0, 0)
                },
                LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            )
        }
        return AlertDialog.Builder(activity)
            .setView(row)
            .setCancelable(true)
            .setOnCancelListener { onCancel() }
            .create()
    }
}
