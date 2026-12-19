package io.github.elfhub

import android.app.Activity
import android.app.AlertDialog
import android.net.Uri
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.style.ForegroundColorSpan
import android.widget.Toast
import java.io.File
import java.nio.file.Files
import java.nio.file.Path
import java.util.Locale

/**
 * Shared public-storage-directory editor used by both onboarding and Settings.
 * The caller owns permission/busy-state checks and the post-apply refresh action.
 */
internal object PublicStorageDirectoryUi {
    const val REQUEST_CODE = 42

    private val PROTECTED_TOP_LEVEL_DIRS = setOf(
        "android",
        "dcim",
        "pictures",
        "movies",
        "music",
        "download",
        "downloads",
        "documents",
        "alarms",
        "notifications",
        "ringtones",
        "podcasts",
        "audiobooks",
        "recordings"
    )

    private data class ValidatedCandidate(
        val file: File,
        val path: Path,
        val isDefault: Boolean
    )

    fun showOptions(
        activity: Activity,
        onTrackDialog: (AlertDialog) -> Unit,
        onApplied: () -> Unit
    ) {
        if (activity.isFinishing || activity.isDestroyed) return
        val options = mutableListOf(
            activity.getString(R.string.link_path_opt_pick_folder),
            activity.getString(R.string.link_path_opt_manual_input)
        )
        if (!AppStorage.isUsingDefaultSharedStorageDirectory(activity)) {
            options.add(activity.getString(R.string.public_storage_directory_restore_default))
        }
        val dlg = AlertDialog.Builder(activity)
            .setTitle(R.string.settings_public_storage_directory)
            .setItems(options.toTypedArray()) { _, which ->
                when (which) {
                    0 -> launchFolderPicker(activity, onTrackDialog, onApplied)
                    1 -> showManualPathInput(activity, onTrackDialog, onApplied)
                    else -> applyDirectory(activity, AppStorage.defaultSharedStorageDirectory(), onApplied)
                }
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
        UiKit.tintAlertDialog(dlg, UiKit.primaryColor(activity))
        onTrackDialog(dlg)
    }

    private fun launchFolderPicker(
        activity: Activity,
        onTrackDialog: (AlertDialog) -> Unit,
        onApplied: () -> Unit
    ) {
        if (!FolderPickerLauncher.launch(activity, REQUEST_CODE)) {
            showManualPathInput(activity, onTrackDialog, onApplied)
        }
    }

    private fun showManualPathInput(
        activity: Activity,
        onTrackDialog: (AlertDialog) -> Unit,
        onApplied: () -> Unit
    ) {
        LinkedPathUi.showManualPathInputDialog(
            activity = activity,
            initialPath = AppStorage.sharedStoragePath(activity),
            onPathConfirmed = { directory ->
                confirmManualPath(activity, directory, onTrackDialog, onApplied)
            },
            onTrackDialog = onTrackDialog,
            titleRes = R.string.public_storage_directory_manual_title,
            hintRes = R.string.public_storage_directory_manual_hint,
            placeholderRes = R.string.public_storage_directory_manual_placeholder,
            invalidMessageRes = R.string.public_storage_directory_manual_invalid,
            appendElfHubButton = true,
            readClipboardButton = true
        )
    }

    private fun confirmManualPath(
        activity: Activity,
        directory: File,
        onTrackDialog: (AlertDialog) -> Unit,
        onApplied: () -> Unit
    ) {
        if (validateDirectoryCandidate(activity, directory) == null) {
            invalidDirectory(activity)
            return
        }
        val checkDirectory = manualPathCheckDirectory(directory)
        val missing = checkDirectory?.let(::firstMissingFolder)
        if (missing != null) {
            val dlg = AlertDialog.Builder(activity)
                .setTitle(R.string.settings_public_storage_directory)
                .setMessage(missingFolderMessage(activity, missing.first, missing.second))
                .setPositiveButton(R.string.public_storage_directory_continue) { _, _ ->
                    applyDirectory(activity, directory, onApplied)
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
            UiKit.tintAlertDialog(dlg, UiKit.primaryColor(activity))
            onTrackDialog(dlg)
            return
        }
        applyDirectory(activity, directory, onApplied)
    }

    fun manualPathCheckDirectory(directory: File): File? {
        val path = directory.toPath().normalize()
        val endsWithElfHub = path.fileName?.toString()?.equals("ElfHub", ignoreCase = true) == true
        return if (endsWithElfHub) path.parent?.toFile() else path.toFile()
    }

    private fun firstMissingFolder(directory: File): Pair<String, File>? {
        val target = directory.toPath().normalize().toFile()
        var existing = target
        while (!existing.exists()) {
            val parent = existing.parentFile ?: return null
            if (parent == existing) return null
            existing = parent
        }
        if (existing.toPath().normalize() == target.toPath().normalize()) return null
        val relative = existing.toPath().normalize().relativize(target.toPath().normalize())
        val missingName = relative.getName(0)?.toString() ?: return null
        return missingName to existing
    }

    private fun missingFolderMessage(
        activity: Activity,
        missingName: String,
        existingParent: File
    ): CharSequence {
        val existingPath = existingParent.absolutePath
        val missingToken = "\u0001"
        val parentToken = "\u0002"
        val template = activity.getString(
            R.string.public_storage_directory_missing_folder,
            missingToken,
            parentToken
        )
        val builder = SpannableStringBuilder(template)
        val accent = UiKit.primaryColor(activity)
        val missingIdx = builder.indexOf(missingToken)
        if (missingIdx >= 0) {
            builder.replace(missingIdx, missingIdx + missingToken.length, missingName)
            builder.setSpan(
                ForegroundColorSpan(accent),
                missingIdx,
                missingIdx + missingName.length,
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE
            )
        }
        val parentIdx = builder.indexOf(parentToken)
        if (parentIdx >= 0) {
            builder.replace(parentIdx, parentIdx + parentToken.length, existingPath)
            builder.setSpan(
                ForegroundColorSpan(accent),
                parentIdx,
                parentIdx + existingPath.length,
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE
            )
        }
        return builder
    }

    fun handlePickedTreeUri(
        activity: Activity,
        uri: Uri,
        onTrackDialog: (AlertDialog) -> Unit,
        onApplied: () -> Unit
    ) {
        val dir = LinkedGameStorage.resolveTreeUriToFile(activity, uri)
        if (dir == null) {
            val dlg = AlertDialog.Builder(activity)
                .setTitle(R.string.settings_public_storage_directory)
                .setMessage(R.string.public_storage_directory_uri_unresolvable)
                .setPositiveButton(R.string.link_path_opt_manual_input) { _, _ ->
                    showManualPathInput(activity, onTrackDialog, onApplied)
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
            UiKit.tintAlertDialog(dlg, UiKit.primaryColor(activity))
            onTrackDialog(dlg)
            return
        }
        showModeDialog(activity, dir, onTrackDialog, onApplied)
    }

    private fun showModeDialog(
        activity: Activity,
        selectedDir: File,
        onTrackDialog: (AlertDialog) -> Unit,
        onApplied: () -> Unit
    ) {
        val options = arrayOf(
            activity.getString(R.string.public_storage_directory_use_selected),
            activity.getString(R.string.public_storage_directory_use_child)
        )
        val dlg = AlertDialog.Builder(activity)
            .setTitle(R.string.public_storage_directory_mode_title)
            .setItems(options) { _, which ->
                val candidate = if (which == 0) selectedDir else File(selectedDir, "ElfHub")
                applyDirectory(activity, candidate, onApplied)
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
        UiKit.tintAlertDialog(dlg, UiKit.primaryColor(activity))
        onTrackDialog(dlg)
    }

    private fun hasSymlinkUnderRoot(candidate: Path, mountedRoot: Path): Boolean {
        var cursor: Path? = candidate
        while (cursor != null && cursor != mountedRoot && cursor.startsWith(mountedRoot)) {
            if (Files.isSymbolicLink(cursor)) return true
            cursor = cursor.parent
        }
        return false
    }

    private fun isProtectedOrPrivateDirectory(
        activity: Activity,
        canonicalCandidate: Path,
        canonicalRoot: Path
    ): Boolean {
        val privateRoots = buildList {
            activity.filesDir?.let { add(AppStorage.resolveCanonicalOrNormalizedPath(it)) }
            activity.cacheDir?.let { add(AppStorage.resolveCanonicalOrNormalizedPath(it)) }
            activity.getExternalFilesDirs(null)?.filterNotNull()?.forEach {
                add(AppStorage.resolveCanonicalOrNormalizedPath(it))
            }
            activity.externalCacheDirs?.filterNotNull()?.forEach {
                add(AppStorage.resolveCanonicalOrNormalizedPath(it))
            }
        }
        if (privateRoots.any { canonicalCandidate == it || canonicalCandidate.startsWith(it) }) {
            return true
        }
        val relative = runCatching { canonicalRoot.relativize(canonicalCandidate) }.getOrNull() ?: return true
        val firstSegment = relative.getName(0)?.toString()?.lowercase(Locale.ROOT) ?: return true
        if (firstSegment == "android") return true
        if (relative.nameCount == 1 && firstSegment in PROTECTED_TOP_LEVEL_DIRS) return true
        return false
    }

    private fun validateDirectoryCandidate(activity: Activity, directory: File): ValidatedCandidate? {
        val candidatePath = directory.toPath().toAbsolutePath().normalize()
        val candidate = candidatePath.toFile()
        val defaultDir = AppStorage.defaultSharedStorageDirectory().toPath().toAbsolutePath().normalize()
        val isDefault = candidatePath == defaultDir
        if (Files.isSymbolicLink(candidatePath)) return null
        if (!isDefault) {
            if (candidatePath.nameCount <= 1) return null
            val rawMountedRoots = LinkedGameStorage.listMountedStorageRoots(activity)
            val mountedPairs = rawMountedRoots.map {
                it.root.toPath().toAbsolutePath().normalize() to
                    AppStorage.resolveCanonicalOrNormalizedPath(it.root)
            }
            val canonicalCandidate = AppStorage.resolveCanonicalOrNormalizedPath(candidate)
            val matched = mountedPairs.firstOrNull { (_, canonicalRoot) ->
                canonicalCandidate != canonicalRoot && canonicalCandidate.startsWith(canonicalRoot)
            } ?: return null
            if (hasSymlinkUnderRoot(candidatePath, matched.first)) return null
            if (isProtectedOrPrivateDirectory(activity, canonicalCandidate, matched.second)) return null
        }
        var existingAncestor: File? = candidate
        while (existingAncestor != null && !existingAncestor.exists()) {
            val parent = existingAncestor.parentFile
            if (parent == existingAncestor) break
            existingAncestor = parent
        }
        if (existingAncestor != null && existingAncestor.exists() && !existingAncestor.isDirectory) {
            return null
        }
        return ValidatedCandidate(candidate, candidatePath, isDefault)
    }

    private fun isBusy(activity: Activity): Boolean =
        AppStorage.isMigrationInProgress() ||
            AppStorage.isClearingCache() ||
            InstallManager.isInstalling() ||
            SaveManagerActivity.isTransactionInProgress() ||
            ModManagerActivity.isTransactionInProgress() ||
            AppUpdater.isDownloadActive() ||
            ElfRuntimeUtils.isGameProcessRunning(activity)

    private fun applyDirectory(activity: Activity, directory: File, onApplied: () -> Unit) {
        if (activity.isFinishing || activity.isDestroyed) return
        if (!AppStorage.hasPermission(activity)) {
            Toast.makeText(activity, R.string.public_storage_directory_enable_first, Toast.LENGTH_SHORT).show()
            return
        }
        val validated = validateDirectoryCandidate(activity, directory)
        if (validated == null) {
            invalidDirectory(activity)
            return
        }
        val candidate = validated.file
        val current = AppStorage.sharedStorageDirectory(activity).toPath().toAbsolutePath().normalize()
        if (AppSettings.prefersPublicStorage(activity) && validated.path == current) {
            Toast.makeText(activity, R.string.public_storage_directory_unchanged, Toast.LENGTH_SHORT).show()
            return
        }
        if (isBusy(activity)) {
            Toast.makeText(activity, R.string.public_storage_directory_busy, Toast.LENGTH_SHORT).show()
            return
        }
        val existedBefore = candidate.exists()
        if (!existedBefore && !candidate.mkdirs()) {
            invalidDirectory(activity)
            return
        }
        if (!candidate.isDirectory || !AppStorage.isSharedStorageMounted(candidate) ||
            !LinkedGameStorage.isDirectoryWritable(candidate)
        ) {
            if (!existedBefore) runCatching { candidate.delete() }
            invalidDirectory(activity)
            return
        }
        AppSettings.setPublicStorageDirectory(activity, if (validated.isDefault) null else candidate.absolutePath)
        onApplied()
    }

    private fun invalidDirectory(activity: Activity) {
        Toast.makeText(
            activity,
            R.string.public_storage_directory_invalid_directory,
            Toast.LENGTH_SHORT
        ).show()
    }
}
