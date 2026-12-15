package io.github.elfhub

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.text.format.Formatter
import android.view.LayoutInflater
import android.view.MenuItem
import android.view.View
import android.view.ViewGroup
import android.widget.BaseAdapter
import android.widget.Button
import android.widget.ListView
import android.widget.TextView
import android.widget.Toast
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.atomic.AtomicInteger
import kotlin.concurrent.thread

/**
 * Lets the player pick the font used by one game. The list shows the shared font
 * library (`<storage>/fonts`) plus a "System default" entry; fonts can be imported
 * via SAF and deleted with a long press.
 */
class FontSettingsActivity : ThemedActivity(), GameAccentHost {
    companion object {
        const val EXTRA_GAME_KEY = "EXTRA_FONT_GAME_KEY"
        const val EXTRA_GAME_ID = "EXTRA_FONT_GAME_ID"
        const val EXTRA_GAME_TITLE = "EXTRA_FONT_GAME_TITLE"
        private const val STATE_GAME_KEY = "STATE_FONT_GAME_KEY"
        private const val REQ_IMPORT_FONTS = 61
    }

    private data class FontEntry(
        val file: File?,
        val title: String,
        val meta: String,
        val inUse: Boolean
    )

    private class FontAdapter(
        private val activity: Activity,
        private var entries: List<FontEntry>
    ) : BaseAdapter() {
        private class ViewHolder(
            val title: TextView,
            val chip1: TextView?,
            val meta: TextView
        )

        private val inflater: LayoutInflater = LayoutInflater.from(activity)
        var accentColor: Int? = null

        override fun getCount(): Int = entries.size
        override fun getItem(position: Int): FontEntry = entries[position]
        override fun getItemId(position: Int): Long = position.toLong()

        fun update(newEntries: List<FontEntry>) {
            entries = newEntries
            notifyDataSetChanged()
        }

        override fun getView(position: Int, convertView: View?, parent: ViewGroup?): View {
            val view: View
            val holder: ViewHolder
            if (convertView != null && convertView.tag is ViewHolder) {
                view = convertView
                holder = view.tag as ViewHolder
            } else {
                view = inflater.inflate(R.layout.list_item_entry, parent, false)
                holder = ViewHolder(
                    title = view.findViewById(R.id.title),
                    chip1 = view.findViewById(R.id.chip1),
                    meta = view.findViewById(R.id.meta)
                )
                view.tag = holder
            }
            val entry = entries[position]
            holder.title.text = entry.title
            UiKit.bindChips(
                view,
                if (entry.inUse) {
                    listOf(UiKit.Chip(activity.getString(R.string.font_settings_in_use), UiKit.Tone.PRIMARY))
                } else {
                    emptyList()
                }
            )
            val customAccent = accentColor
            if (entry.inUse && customAccent != null) {
                holder.chip1?.let { UiKit.styleAccentChip(it, customAccent) }
            }
            holder.meta.text = entry.meta
            return view
        }
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private val refreshGen = AtomicInteger(0)
    private var refreshJob: Job? = null
    private var skipInitialResumeRefresh = false
    private var gameKey: String? = null
    private var accentColor: Int? = null
    private lateinit var adapter: FontAdapter
    private lateinit var headerView: View
    private var entries: List<FontEntry> = emptyList()
    private var importInProgress = false
    private val dateFormat = SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.getDefault())

    override fun activeGameAccentColor(): Int? = accentColor

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_font_settings)
        actionBar?.setDisplayHomeAsUpEnabled(true)

        val gameId = intent.getStringExtra(EXTRA_GAME_ID)?.takeIf { it.isNotBlank() }
        gameKey = intent.getStringExtra(EXTRA_GAME_KEY)?.takeIf { it.isNotBlank() }
            ?: savedInstanceState?.getString(STATE_GAME_KEY)
            ?: gameId
        val resolvedEntry = (gameId ?: gameKey)?.let { ElfRuntimeUtils.entryFor(this, it) }
        val gameTitle = intent.getStringExtra(EXTRA_GAME_TITLE)?.takeIf { it.isNotBlank() }
            ?: resolvedEntry?.localizedTitle(this)
            ?: gameKey
        title = if (gameTitle.isNullOrBlank()) {
            getString(R.string.action_font_settings)
        } else {
            "$gameTitle · ${getString(R.string.action_font_settings)}"
        }
        accentColor = resolvedEntry?.accentColor

        adapter = FontAdapter(this, emptyList())
        val listView = findViewById<ListView>(R.id.font_file_list)
        val header = layoutInflater.inflate(R.layout.font_settings_header, listView, false)
        headerView = header
        listView.addHeaderView(header, null, false)
        listView.adapter = adapter

        listView.setOnItemClickListener { _, _, position, _ ->
            val index = position - listView.headerViewsCount
            if (!importInProgress && index in entries.indices) {
                applyFont(entries[index].file)
            }
        }
        listView.setOnItemLongClickListener { _, _, position, _ ->
            val index = position - listView.headerViewsCount
            val file = entries.getOrNull(index)?.file
            if (!importInProgress && file != null) {
                confirmDeleteFont(file)
                true
            } else {
                false
            }
        }
        header.findViewById<View>(R.id.btn_import_font).setOnClickListener { startImportFonts() }
        header.findViewById<View>(R.id.btn_reset_font).setOnClickListener { applyFont(null) }
        applyAccent()
        refreshList()
        skipInitialResumeRefresh = true
    }

    override fun onResume() {
        super.onResume()
        if (skipInitialResumeRefresh) {
            skipInitialResumeRefresh = false
        } else {
            refreshList()
        }
    }

    override fun onDestroy() {
        refreshJob?.cancel()
        scope.cancel()
        super.onDestroy()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putString(STATE_GAME_KEY, gameKey)
    }

    override fun onOptionsItemSelected(item: MenuItem): Boolean {
        if (item.itemId == android.R.id.home) {
            finish()
            return true
        }
        return super.onOptionsItemSelected(item)
    }

    private fun refreshList() {
        val gen = refreshGen.incrementAndGet()
        val appCtx = applicationContext
        val currentGameKey = gameKey
        refreshJob?.cancel()
        refreshJob = scope.launch {
            val (selectedName, fonts, library) = withContext(Dispatchers.IO) {
                val sel = GameFontSettings.getSelectedFontName(appCtx, currentGameKey)
                val list = GameFontSettings.listFonts(appCtx)
                val root = GameFontSettings.fontsRoot(appCtx)
                Triple(sel, list, root)
            }
            if (isFinishing || isDestroyed || refreshGen.get() != gen) return@launch
            entries = buildList {
                add(
                    FontEntry(
                        file = null,
                        title = getString(R.string.font_settings_default),
                        meta = getString(R.string.font_settings_default_desc),
                        inUse = selectedName == null
                    )
                )
                for (file in fonts) {
                    val size = Formatter.formatShortFileSize(this@FontSettingsActivity, file.length())
                    add(
                        FontEntry(
                            file = file,
                            title = file.name,
                            meta = getString(
                                R.string.font_file_meta, size, dateFormat.format(Date(file.lastModified()))
                            ),
                            inUse = selectedName == file.name
                        )
                    )
                }
            }
            adapter.update(entries)
            headerView.findViewById<TextView>(R.id.font_current_summary).text = getString(
                R.string.font_settings_summary,
                selectedName ?: getString(R.string.font_settings_default),
                library.absolutePath
            )
            setActionsEnabled(!importInProgress)
        }
    }

    private fun applyFont(file: File?) {
        GameFontSettings.setSelectedFont(this, gameKey, file?.name)
        refreshList()
        val message = if (file == null) {
            getString(R.string.font_settings_reset_done)
        } else {
            getString(R.string.font_settings_applied, file.name)
        }
        Toast.makeText(this, message, Toast.LENGTH_SHORT).show()
        if (isCurrentGameRunning()) {
            Toast.makeText(this, R.string.font_settings_restart_hint, Toast.LENGTH_LONG).show()
        }
    }

    private fun isCurrentGameRunning(): Boolean {
        if (!ElfRuntimeUtils.isGameProcessRunning(this)) return false
        val runningId = AppSettings.getRunningGameId(this) ?: return true
        val key = gameKey ?: return true
        return runningId.equals(key, ignoreCase = true)
    }

    private fun applyAccent() {
        val accent = accentColor ?: return
        adapter.accentColor = accent
        headerView.findViewById<View>(R.id.font_header_card)?.background =
            UiKit.accentCard(this, accent, R.dimen.ui_radius_card, clickable = false)
        listOf(R.id.btn_import_font, R.id.btn_reset_font).forEach { id ->
            headerView.findViewById<Button>(id)?.let { UiKit.styleTonalAccentButton(it, accent) }
        }
    }

    private fun startImportFonts() {
        if (importInProgress) return
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
            putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        try {
            @Suppress("DEPRECATION")
            startActivityForResult(intent, REQ_IMPORT_FONTS)
        } catch (_: Throwable) {
            Toast.makeText(
                this, getString(R.string.font_settings_import_failed, getString(R.string.font_import_unsupported)),
                Toast.LENGTH_LONG
            ).show()
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != REQ_IMPORT_FONTS || resultCode != RESULT_OK || data == null) return
        val uris = mutableListOf<Uri>()
        val clipData = data.clipData
        if (clipData != null) {
            for (index in 0 until clipData.itemCount) {
                clipData.getItemAt(index)?.uri?.let { uris.add(it) }
            }
        } else {
            data.data?.let { uris.add(it) }
        }
        if (uris.isNotEmpty()) {
            importFonts(uris)
        }
    }

    private fun importFonts(uris: List<Uri>) {
        if (importInProgress) return
        importInProgress = true
        setActionsEnabled(false)
        val appContext = applicationContext
        thread(name = "font-import") {
            val imported = mutableListOf<File>()
            var error: String? = null
            for (uri in uris) {
                try {
                    imported.add(GameFontSettings.importFont(appContext, uri))
                } catch (e: IllegalArgumentException) {
                    error = e.message ?: getString(R.string.font_import_unsupported)
                } catch (e: Throwable) {
                    error = e.message ?: e.javaClass.simpleName
                }
            }
            runOnUiThread {
                importInProgress = false
                if (isFinishing || isDestroyed) return@runOnUiThread
                if (imported.isNotEmpty()) {
                    val chosen = imported.last()
                    GameFontSettings.setSelectedFont(this, gameKey, chosen.name)
                    refreshList()
                    Toast.makeText(
                        this,
                        getString(R.string.font_settings_import_done, chosen.name),
                        Toast.LENGTH_SHORT
                    ).show()
                    if (isCurrentGameRunning()) {
                        Toast.makeText(this, R.string.font_settings_restart_hint, Toast.LENGTH_LONG).show()
                    }
                } else {
                    refreshList()
                }
                error?.let {
                    Toast.makeText(
                        this, getString(R.string.font_settings_import_failed, it), Toast.LENGTH_LONG
                    ).show()
                }
            }
        }
    }

    private fun confirmDeleteFont(file: File) {
        val dialog = AlertDialog.Builder(this)
            .setTitle(R.string.font_delete_title)
            .setMessage(getString(R.string.font_delete_message, file.name))
            .setPositiveButton(R.string.ok) { _, _ -> deleteFont(file) }
            .setNegativeButton(R.string.cancel, null)
            .show()
        accentColor?.let { UiKit.tintAlertDialog(dialog, it) }
    }

    private fun deleteFont(file: File) {
        val currentGameKey = gameKey
        val appCtx = applicationContext
        setActionsEnabled(false)
        scope.launch {
            val (deleted, wasSelected) = withContext(Dispatchers.IO) {
                val selectedBefore = GameFontSettings.getSelectedFontName(appCtx, currentGameKey) == file.name
                val ok = GameFontSettings.deleteFont(appCtx, file)
                ok to selectedBefore
            }
            if (isFinishing || isDestroyed) return@launch
            if (!deleted) {
                setActionsEnabled(!importInProgress)
                Toast.makeText(this@FontSettingsActivity, R.string.font_delete_failed, Toast.LENGTH_SHORT).show()
                return@launch
            }
            if (wasSelected) {
                GameFontSettings.setSelectedFont(this@FontSettingsActivity, currentGameKey, null)
                Toast.makeText(this@FontSettingsActivity, R.string.font_delete_in_use, Toast.LENGTH_SHORT).show()
                if (isCurrentGameRunning()) {
                    Toast.makeText(this@FontSettingsActivity, R.string.font_settings_restart_hint, Toast.LENGTH_LONG).show()
                }
            }
            refreshList()
        }
    }

    private fun setActionsEnabled(enabled: Boolean) {
        headerView.findViewById<View>(R.id.btn_import_font).isEnabled = enabled
        headerView.findViewById<View>(R.id.btn_reset_font).isEnabled = enabled
    }
}
