package io.github.elfhub

import android.content.ContentResolver
import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import java.io.File
import java.io.IOException
import java.util.Locale

/**
 * Per-game font selection plus the shared font library that lives next to the
 * `games` and `saves` directories (`<storage>/fonts`).
 *
 * The selected file name is all that is persisted; the file itself stays in the
 * library so the same font can be shared by several games.
 */
object GameFontSettings {
    private const val PREFS_NAME = "elfhub_settings"
    private const val KEY_PREFIX = "hub_game_font_"
    private const val IMPORT_TMP_PREFIX = ".font_import_"
    const val FONTS_DIR_NAME = "fonts"

    /** Extensions FreeType can open from a plain file path. */
    private val SUPPORTED_EXTENSIONS = setOf("ttf", "otf", "ttc", "otc")

    /** Key used to store one game's selection. */
    fun gameKey(gameDir: File?): String? = gameDir?.name?.takeIf { it.isNotBlank() }

    /** Non-empty marker persisted for running game checks so relaunch detection distinguishes default from absent. */
    fun runningMarkerValue(fontPath: String?): String =
        fontPath?.trim()?.takeIf { it.isNotEmpty() } ?: "default"

    fun isSupportedFontName(fileName: String?): Boolean {
        val name = fileName?.trim().orEmpty()
        val dot = name.lastIndexOf('.')
        if (dot <= 0 || dot == name.length - 1) return false
        return name.substring(dot + 1).lowercase(Locale.ROOT) in SUPPORTED_EXTENSIONS
    }

    /**
     * Returns a safe library file name for [rawName], or null when the name is not a
     * supported font file. Path separators, control characters and the characters
     * FAT/exFAT rejects are stripped so imported files stay portable.
     */
    fun sanitizeFontFileName(rawName: String?): String? {
        val base = rawName?.trim()
            ?.replace('\\', '/')
            ?.substringAfterLast('/')
            ?.trim()
            .orEmpty()
        if (base.isEmpty()) return null
        val cleaned = base.filter { it.code >= 0x20 && it !in "\\/:*?\"<>|" }.trim()
        if (cleaned.isEmpty() || cleaned.startsWith(".")) return null
        if (!isSupportedFontName(cleaned)) return null
        if (cleaned.length > 120) return null
        return cleaned
    }

    private fun prefs(context: Context) =
        context.applicationContext.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    fun getSelectedFontName(context: Context, gameKey: String?): String? {
        if (gameKey.isNullOrBlank()) return null
        val saved = try {
            prefs(context).getString(KEY_PREFIX + gameKey, null)
        } catch (_: ClassCastException) {
            null
        } ?: return null
        return sanitizeFontFileName(saved)
    }

    fun setSelectedFont(context: Context, gameKey: String?, fileName: String?) {
        if (gameKey.isNullOrBlank()) return
        val clean = fileName?.let { sanitizeFontFileName(it) }
        val editor = prefs(context).edit()
        if (clean == null) {
            editor.remove(KEY_PREFIX + gameKey)
        } else {
            editor.putString(KEY_PREFIX + gameKey, clean)
        }
        editor.apply()
    }

    /**
     * The shared font library directory beside `games`/`saves` under the active storage root.
     */
    fun fontsRoot(context: Context): File = AppStorage.fontsDir(context)

    fun listFonts(context: Context): List<File> {
        val root = fontsRoot(context)
        val files = root.listFiles() ?: return emptyList()
        return files
            .filter { it.isFile && isSupportedFontName(it.name) }
            .sortedWith(compareBy(String.CASE_INSENSITIVE_ORDER) { it.name })
    }

    /** The font file selected for [gameKey], or null when the default font is used. */
    fun resolveFont(context: Context, gameKey: String?): File? {
        val name = getSelectedFontName(context, gameKey) ?: return null
        val file = File(fontsRoot(context), name)
        return file.takeIf { it.isFile && isSupportedFontName(it.name) }
    }

    /** Absolute path of the selected font file for [gameKey], if any. */
    fun resolveFontPath(context: Context, gameKey: String?): String? =
        resolveFont(context, gameKey)?.absolutePath

    /**
     * Copies the font picked through the storage access framework into the library.
     * Returns the imported (or already present) file.
     *
     * @throws IOException when the document cannot be read or written.
     * @throws IllegalArgumentException when the picked file is not a supported font.
     */
    fun importFont(context: Context, uri: Uri): File {
        val displayName = queryDisplayName(context, uri)
        val safeName = sanitizeFontFileName(displayName)
            ?: throw IllegalArgumentException(context.getString(R.string.font_import_unsupported))
        val root = fontsRoot(context)
        if (!root.isDirectory && !root.mkdirs()) {
            throw IOException("Cannot create font directory")
        }
        val temp = File(root, IMPORT_TMP_PREFIX + System.nanoTime() + ".tmp")
        try {
            val stream = context.contentResolver.openInputStream(uri)
                ?: throw IOException("Cannot open the selected font")
            stream.use { input ->
                temp.outputStream().use { output -> input.copyTo(output, 64 * 1024) }
            }
            if (temp.length() <= 0L) {
                throw IOException("The selected font file is empty")
            }
            val existing = File(root, safeName)
            if (existing.isFile && filesHaveSameContent(existing, temp)) {
                return existing
            }
            val target = if (existing.exists()) nextAvailableTarget(root, safeName) else existing
            if (!temp.renameTo(target)) {
                temp.copyTo(target, overwrite = false)
            }
            return target
        } finally {
            if (temp.exists()) {
                temp.delete()
            }
        }
    }

    private fun filesHaveSameContent(first: File, second: File): Boolean {
        if (first.length() != second.length()) return false
        first.inputStream().buffered().use { a ->
            second.inputStream().buffered().use { b ->
                val bufA = ByteArray(64 * 1024)
                val bufB = ByteArray(64 * 1024)
                while (true) {
                    val nA = readChunk(a, bufA)
                    val nB = readChunk(b, bufB)
                    if (nA != nB) return false
                    if (nA == 0) return true
                    for (i in 0 until nA) {
                        if (bufA[i] != bufB[i]) return false
                    }
                }
            }
        }
    }

    private fun readChunk(input: java.io.InputStream, buf: ByteArray): Int {
        var total = 0
        while (total < buf.size) {
            val n = input.read(buf, total, buf.size - total)
            if (n < 0) break
            total += n
        }
        return total
    }

    private fun nextAvailableTarget(root: File, name: String): File {
        val dot = name.lastIndexOf('.')
        val base = if (dot > 0) name.substring(0, dot) else name
        val ext = if (dot > 0) name.substring(dot) else ""
        for (index in 1..999) {
            val candidate = File(root, "$base ($index)$ext")
            if (!candidate.exists()) return candidate
        }
        throw IOException("Too many fonts with the same name")
    }

    /** Deletes a library font. Only files directly inside the font library are accepted. */
    fun deleteFont(context: Context, file: File): Boolean {
        val root = try {
            fontsRoot(context).canonicalFile
        } catch (_: IOException) {
            return false
        }
        val target = try {
            file.canonicalFile
        } catch (_: IOException) {
            return false
        }
        if (target.parentFile != root || !isSupportedFontName(target.name)) return false
        return target.delete()
    }

    private fun queryDisplayName(context: Context, uri: Uri): String? {
        if (uri.scheme == ContentResolver.SCHEME_FILE) {
            return uri.lastPathSegment
        }
        val queried = try {
            context.contentResolver.query(
                uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null
            )?.use { cursor ->
                if (cursor.moveToFirst() && cursor.columnCount > 0) {
                    cursor.getString(0)?.takeIf { it.isNotBlank() }
                } else {
                    null
                }
            }
        } catch (_: Throwable) {
            null
        }
        return queried ?: uri.lastPathSegment?.substringAfterLast(':')?.takeIf { it.isNotBlank() }
    }
}
