package io.github.elfhub

import android.app.Activity
import android.app.AlertDialog
import android.content.ActivityNotFoundException
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.text.InputType
import android.view.View
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import java.io.File

/**
 * Shared UI flows for linking external game folders and library directories (including TF/SD cards)
 * across [LauncherActivity], [GameHubActivity], and [SettingsActivity].
 */
object LinkedPathUi {
    fun showLinkPathChooser(
        activity: Activity,
        treePickerReqCode: Int,
        accentColor: Int = UiKit.primaryColor(activity),
        onPermissionRequested: () -> Unit,
        onManualPathSelected: (File) -> Unit,
        onTrackDialog: (AlertDialog) -> Unit = {}
    ) {
        if (!AppStorage.hasPermission(activity)) {
            val dlg = AlertDialog.Builder(activity)
                .setTitle(R.string.link_path_permission_title)
                .setMessage(R.string.link_path_permission_message)
                .setPositiveButton(R.string.link_path_grant_permission) { _, _ ->
                    if (activity.requestSharedStorageAccess()) {
                        onPermissionRequested()
                    }
                }
                .setNegativeButton(R.string.cancel, null)
                .show()
            UiKit.tintAlertDialog(dlg, accentColor)
            onTrackDialog(dlg)
            return
        }

        val options = arrayOf(
            activity.getString(R.string.link_path_opt_pick_folder),
            activity.getString(R.string.link_path_opt_manual_input)
        )
        val dlg = AlertDialog.Builder(activity)
            .setTitle(R.string.link_path_choose_method_title)
            .setItems(options) { _, which ->
                when (which) {
                    0 -> launchTreePickerOrFallback(
                        activity = activity,
                        treePickerReqCode = treePickerReqCode,
                        accentColor = accentColor,
                        onManualPathSelected = onManualPathSelected,
                        onTrackDialog = onTrackDialog
                    )
                    1 -> showManualPathInputDialog(
                        activity = activity,
                        initialPath = null,
                        accentColor = accentColor,
                        onPathConfirmed = onManualPathSelected,
                        onTrackDialog = onTrackDialog
                    )
                }
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
        UiKit.tintAlertDialog(dlg, accentColor)
        onTrackDialog(dlg)
    }

    private fun launchTreePickerOrFallback(
        activity: Activity,
        treePickerReqCode: Int,
        accentColor: Int,
        onManualPathSelected: (File) -> Unit,
        onTrackDialog: (AlertDialog) -> Unit
    ) {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).apply {
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            addFlags(Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION)
            addFlags(Intent.FLAG_GRANT_PREFIX_URI_PERMISSION)
        }
        try {
            @Suppress("DEPRECATION")
            activity.startActivityForResult(intent, treePickerReqCode)
        } catch (_: ActivityNotFoundException) {
            showManualPathInputDialog(
                activity = activity,
                initialPath = null,
                accentColor = accentColor,
                onPathConfirmed = onManualPathSelected,
                onTrackDialog = onTrackDialog
            )
        }
    }

    fun showManualPathInputDialog(
        activity: Activity,
        initialPath: String? = null,
        accentColor: Int = UiKit.primaryColor(activity),
        onPathConfirmed: (File) -> Unit,
        onTrackDialog: (AlertDialog) -> Unit = {},
        titleRes: Int = R.string.link_path_manual_title,
        hintRes: Int = R.string.link_path_manual_hint,
        placeholderRes: Int = R.string.link_path_manual_placeholder,
        invalidMessageRes: Int = R.string.link_path_manual_invalid,
        appendElfHubButton: Boolean = false,
        readClipboardButton: Boolean = false
    ) {
        val roots = LinkedGameStorage.listMountedStorageRoots(activity)
        val defaultPrefill = initialPath?.takeIf { it.isNotBlank() }
            ?: roots.firstOrNull { it.isRemovable }?.root?.absolutePath?.let { "$it/" }
            ?: roots.firstOrNull()?.root?.absolutePath?.let { "$it/" }
            ?: "/storage/"

        val padH = UiKit.dpInt(activity, 20)
        val padV = UiKit.dpInt(activity, 12)
        val gap = UiKit.dpInt(activity, 10)

        val container = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(padH, padV, padH, UiKit.dpInt(activity, 6))
        }

        val hintView = TextView(activity).apply {
            setText(hintRes)
            setTextColor(activity.getColor(R.color.ui_text_secondary))
            textSize = 13f
        }
        container.addView(hintView)

        val input = EditText(activity).apply {
            setText(defaultPrefill)
            setHint(placeholderRes)
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            isSingleLine = true
            setSelection(text.length)
        }

        val errorView = TextView(activity).apply {
            setTextColor(activity.getColor(R.color.tone_danger_fg))
            textSize = 12f
            visibility = View.GONE
        }

        val chipColumn = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
        }
        fun addChip(button: Button) {
            val lp = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply {
                if (chipColumn.childCount > 0) topMargin = UiKit.dpInt(activity, 8)
            }
            chipColumn.addView(button, lp)
        }
        for (r in roots) {
            val btn = Button(activity).apply {
                text = activity.getString(R.string.manual_path_prefill_root, r.root.absolutePath)
                isAllCaps = false
                textSize = 12f
                setPadding(
                    UiKit.dpInt(activity, 10),
                    UiKit.dpInt(activity, 6),
                    UiKit.dpInt(activity, 10),
                    UiKit.dpInt(activity, 6)
                )
                setOnClickListener {
                    val next = r.root.absolutePath.trimEnd('/') + "/"
                    input.setText(next)
                    input.setSelection(next.length)
                    errorView.visibility = View.GONE
                }
            }
            addChip(btn)
        }
        if (appendElfHubButton) {
            val appendButton = Button(activity).apply {
                text = activity.getString(R.string.public_storage_directory_append_elfhub)
                isAllCaps = false
                textSize = 12f
                setPadding(
                    UiKit.dpInt(activity, 10),
                    UiKit.dpInt(activity, 6),
                    UiKit.dpInt(activity, 10),
                    UiKit.dpInt(activity, 6)
                )
                setOnClickListener {
                    val current = input.text?.toString().orEmpty().trimEnd('/')
                    val next = if (current.isEmpty()) "/ElfHub" else "$current/ElfHub"
                    input.setText(next)
                    input.setSelection(next.length)
                    errorView.visibility = View.GONE
                }
            }
            addChip(appendButton)
        }
        if (readClipboardButton) {
            val clipboardButton = Button(activity).apply {
                text = activity.getString(R.string.manual_path_read_clipboard)
                isAllCaps = false
                textSize = 12f
                setPadding(
                    UiKit.dpInt(activity, 10),
                    UiKit.dpInt(activity, 6),
                    UiKit.dpInt(activity, 10),
                    UiKit.dpInt(activity, 6)
                )
                setOnClickListener {
                    val clipboard = activity.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
                    val content = try {
                        val clip = clipboard?.primaryClip
                        if (clip == null || clip.itemCount == 0) null
                        else clip.getItemAt(0)?.coerceToText(activity)?.toString()?.trim()
                    } catch (_: Throwable) {
                        null
                    }
                    if (content.isNullOrEmpty()) {
                        errorView.setText(R.string.manual_path_clipboard_empty)
                        errorView.visibility = View.VISIBLE
                        return@setOnClickListener
                    }
                    input.setText(content)
                    input.setSelection(input.text.length)
                    errorView.visibility = View.GONE
                }
            }
            addChip(clipboardButton)
        }
        if (chipColumn.childCount > 0) {
            chipColumn.setPadding(0, gap, 0, gap)
            container.addView(chipColumn)
        }
        container.addView(input)
        container.addView(errorView)

        val scrollContainer = ScrollView(activity).apply {
            addView(container)
        }
        val dlg = AlertDialog.Builder(activity)
            .setTitle(titleRes)
            .setView(scrollContainer)
            .setPositiveButton(R.string.ok, null)
            .setNegativeButton(R.string.cancel, null)
            .create()
        dlg.setOnShowListener {
            UiKit.tintAlertDialog(dlg, accentColor)
            dlg.getButton(AlertDialog.BUTTON_POSITIVE)?.setOnClickListener {
                val resolved = LinkedGameStorage.resolveManualPath(input.text?.toString().orEmpty())
                if (resolved == null) {
                    errorView.setText(invalidMessageRes)
                    errorView.visibility = View.VISIBLE
                    return@setOnClickListener
                }
                dlg.dismiss()
                onPathConfirmed(resolved)
            }
        }
        dlg.show()
        onTrackDialog(dlg)
    }

    fun handlePickedTreeUri(
        activity: Activity,
        uri: Uri,
        accentColor: Int = UiKit.primaryColor(activity),
        onResolvedDir: (File) -> Unit,
        onTrackDialog: (AlertDialog) -> Unit = {}
    ) {
        val resolved = LinkedGameStorage.resolveTreeUriToFile(activity, uri)
        if (resolved != null) {
            onResolvedDir(resolved)
            return
        }
        val dlg = AlertDialog.Builder(activity)
            .setTitle(R.string.link_path_choose_method_title)
            .setMessage(R.string.link_path_uri_unresolvable)
            .setPositiveButton(R.string.link_path_opt_manual_input) { _, _ ->
                showManualPathInputDialog(
                    activity = activity,
                    initialPath = null,
                    accentColor = accentColor,
                    onPathConfirmed = onResolvedDir,
                    onTrackDialog = onTrackDialog
                )
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
        UiKit.tintAlertDialog(dlg, accentColor)
        onTrackDialog(dlg)
    }

    fun showLinkResultFeedback(
        activity: Activity,
        result: LinkApplyResult,
        accentColor: Int = UiKit.primaryColor(activity),
        onPermissionRequested: () -> Unit = {},
        onTrackDialog: (AlertDialog) -> Unit = {}
    ) {
        val err = result.error
        if (err != null) {
            val msgRes = when (err) {
                LinkError.NOT_FOUND -> R.string.link_error_not_found
                LinkError.NOT_READABLE -> R.string.link_error_not_readable
                LinkError.ALREADY_MANAGED -> R.string.link_error_already_managed
                LinkError.WRONG_GAME -> R.string.import_wrong_game
                LinkError.NO_GAME_FOUND -> R.string.link_error_no_game_found
            }
            val builder = AlertDialog.Builder(activity)
                .setTitle(R.string.error)
                .setMessage(msgRes)
            if (err == LinkError.NOT_READABLE && !AppStorage.hasPermission(activity)) {
                builder.setPositiveButton(R.string.link_path_grant_permission) { _, _ ->
                    if (activity.requestSharedStorageAccess()) {
                        onPermissionRequested()
                    }
                }
                builder.setNegativeButton(R.string.cancel, null)
            } else {
                builder.setPositiveButton(R.string.ok, null)
            }
            val dlg = builder.show()
            UiKit.tintAlertDialog(dlg, accentColor)
            onTrackDialog(dlg)
            return
        }

        val toastText = when {
            result.alreadyLinked -> activity.getString(R.string.link_game_already_linked)
            result.libraryAdded || result.addedGames.size > 1 ->
                activity.getString(R.string.link_library_added_toast, result.addedGames.size)
            result.addedGames.size == 1 ->
                activity.getString(R.string.link_game_added_single, result.addedGames[0].name)
            else -> activity.getString(R.string.link_game_already_linked)
        }
        Toast.makeText(activity, toastText, Toast.LENGTH_SHORT).show()
    }

    fun showLinkedPathDetailDialog(
        activity: Activity,
        path: String,
        accentColor: Int = UiKit.primaryColor(activity),
        onTrackDialog: (AlertDialog) -> Unit = {}
    ) {
        val dlg = AlertDialog.Builder(activity)
            .setTitle(R.string.linked_path_detail_title)
            .setMessage(path)
            .setPositiveButton(R.string.linked_path_copy_btn) { _, _ ->
                try {
                    val cm = activity.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
                    cm?.setPrimaryClip(ClipData.newPlainText("path", path))
                    Toast.makeText(activity, R.string.linked_path_copied_toast, Toast.LENGTH_SHORT).show()
                } catch (_: Throwable) {
                }
            }
            .setNegativeButton(R.string.ok, null)
            .show()
        UiKit.tintAlertDialog(dlg, accentColor)
        onTrackDialog(dlg)
    }
}
