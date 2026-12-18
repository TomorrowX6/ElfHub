package io.github.elfhub

import android.content.Context
import org.json.JSONObject
import java.io.File
import java.security.MessageDigest

/**
 * Per-game persistent LRU translation cache stored in app-private storage
 * (`filesDir/ai_translate_cache/<hash>.json`).
 *
 * Repeated lines (save/load, re-reading, repeated combat/system prompts) resolve
 * immediately without spending API calls or tokens.
 */
class AiTranslateCache private constructor(
    private val cacheFile: File,
    private val clearGenFile: File
) {
    companion object {
        private const val CACHE_DIR_NAME = "ai_translate_cache"
        private const val MAX_ENTRIES = 5000

        fun open(context: Context, gameKey: String): AiTranslateCache {
            val file = cacheFileFor(context, gameKey)
            val genFile = clearGenFileFor(context, gameKey)
            return AiTranslateCache(file, genFile).apply { loadFromDisk() }
        }

        fun count(context: Context, gameKey: String?): Int {
            val norm = AiTranslateConfig.normalizeGameKey(gameKey) ?: return 0
            val file = cacheFileFor(context, norm)
            if (!file.isFile) return 0
            return try {
                val root = JSONObject(file.readText(Charsets.UTF_8))
                root.optJSONObject("entries")?.length() ?: 0
            } catch (_: Throwable) {
                0
            }
        }

        fun clear(context: Context, gameKey: String?): Boolean {
            val norm = AiTranslateConfig.normalizeGameKey(gameKey) ?: return false
            val file = cacheFileFor(context, norm)
            val deleted = !file.exists() || file.delete()
            bumpClearGen(clearGenFileFor(context, norm))
            return deleted
        }

        @JvmOverloads
        fun buildKey(
            sourceText: String,
            targetLanguage: String,
            glossary: String,
            customPrompt: String = "",
            sourceLanguage: String = AiTranslateConfig.SOURCE_AUTO,
            model: String = ""
        ): String {
            val normalizedSource = normalizeSource(sourceText)
            val normGlossary = glossary.trim()
            val normPrompt = customPrompt.trim()
            val normSourceLang = sourceLanguage.trim().ifEmpty { AiTranslateConfig.SOURCE_AUTO }
            val normModel = model.trim()
            val payload = "${targetLanguage.trim()}\u0000$normSourceLang\u0000$normModel\u0000$normGlossary\u0000$normPrompt\u0000$normalizedSource"
            return sha256Hex(payload)
        }

        /**
         * Legacy v1 cache key format used prior to adding sourceLanguage/model/customPrompt
         * scoping. Kept for transparent read fallback so existing user caches remain warm.
         */
        fun buildLegacyKey(
            sourceText: String,
            targetLanguage: String,
            glossary: String
        ): String {
            val normalizedSource = normalizeSource(sourceText)
            val normGlossary = glossary.trim()
            val payload = "${targetLanguage.trim()}\u0000$normGlossary\u0000$normalizedSource"
            return sha256Hex(payload)
        }

        fun normalizeSource(sourceText: String): String =
            sourceText.replace("\r\n", "\n").replace('\r', '\n').trim()

        internal fun cacheFileFor(context: Context, gameKey: String): File {
            val dir = File(context.applicationContext.filesDir, CACHE_DIR_NAME)
            val safeId = sha256Hex(gameKey.trim().lowercase()).take(24)
            return File(dir, "cache_$safeId.json")
        }

        internal fun clearGenFileFor(context: Context, gameKey: String): File {
            val dir = File(context.applicationContext.filesDir, CACHE_DIR_NAME)
            val safeId = sha256Hex(gameKey.trim().lowercase()).take(24)
            return File(dir, "cache_$safeId.gen")
        }

        private fun readClearGen(file: File): String = try {
            if (file.isFile) file.readText(Charsets.UTF_8).trim() else ""
        } catch (_: Throwable) {
            ""
        }

        private fun bumpClearGen(file: File) {
            try {
                val parent = file.parentFile
                if (parent != null && !parent.isDirectory) {
                    parent.mkdirs()
                }
                file.writeText("${System.currentTimeMillis()}:${System.nanoTime()}", Charsets.UTF_8)
            } catch (_: Throwable) {
            }
        }

        private val HEX_CHARS = "0123456789abcdef".toCharArray()
        private val SHA256_DIGEST = object : ThreadLocal<MessageDigest>() {
            override fun initialValue(): MessageDigest = MessageDigest.getInstance("SHA-256")
        }

        private fun sha256Hex(input: String): String {
            val md = SHA256_DIGEST.get() ?: MessageDigest.getInstance("SHA-256")
            md.reset()
            val digest = md.digest(input.toByteArray(Charsets.UTF_8))
            val chars = CharArray(digest.size * 2)
            for (i in digest.indices) {
                val v = digest[i].toInt() and 0xFF
                chars[i * 2] = HEX_CHARS[v ushr 4]
                chars[i * 2 + 1] = HEX_CHARS[v and 0x0F]
            }
            return String(chars)
        }
    }

    private val lock = Any()
    private val diskFlushLock = Any()
    private val entries = object : LinkedHashMap<String, String>(128, 0.75f, true) {
        override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, String>?): Boolean {
            if (size > MAX_ENTRIES) {
                eldest?.key?.let { sanitizedKeys.remove(it) }
                return true
            }
            return false
        }
    }
    private val sanitizedKeys = HashSet<String>(256)
    private var dirty = false
    @Volatile
    private var loadedClearGen: String = ""

    fun wasClearedExternally(): Boolean = readClearGen(clearGenFile) != loadedClearGen

    fun getByKey(key: String, legacyKey: String? = null): String? = synchronized(lock) {
        entries[key]?.let { return@synchronized it }
        if (legacyKey != null) {
            entries[legacyKey]?.let { hit ->
                entries[key] = hit
                return@synchronized hit
            }
        }
        null
    }

    fun isKeySanitized(key: String): Boolean = synchronized(lock) {
        sanitizedKeys.contains(key)
    }

    fun markKeySanitized(key: String) = synchronized(lock) {
        if (entries.containsKey(key)) {
            sanitizedKeys.add(key)
        }
    }

    @JvmOverloads
    fun putByKey(key: String, translated: String, sanitized: Boolean = true) = synchronized(lock) {
        val clean = translated.trim()
        if (clean.isEmpty()) return
        entries[key] = clean
        if (sanitized) {
            sanitizedKeys.add(key)
        } else {
            sanitizedKeys.remove(key)
        }
        dirty = true
    }

    fun removeByKey(key: String, legacyKey: String? = null): Boolean = synchronized(lock) {
        var removed = entries.remove(key) != null
        sanitizedKeys.remove(key)
        if (legacyKey != null && entries.remove(legacyKey) != null) {
            sanitizedKeys.remove(legacyKey)
            removed = true
        }
        if (removed) {
            dirty = true
        }
        removed
    }

    @JvmOverloads
    fun get(
        sourceText: String,
        targetLanguage: String,
        glossary: String,
        customPrompt: String = "",
        sourceLanguage: String = AiTranslateConfig.SOURCE_AUTO,
        model: String = ""
    ): String? {
        val key = buildKey(sourceText, targetLanguage, glossary, customPrompt, sourceLanguage, model)
        val normSource = sourceLanguage.trim().ifEmpty { AiTranslateConfig.SOURCE_AUTO }
        val legacyKey = if (customPrompt.isBlank() && normSource == AiTranslateConfig.SOURCE_AUTO) {
            buildLegacyKey(sourceText, targetLanguage, glossary)
        } else {
            null
        }
        return getByKey(key, legacyKey)
    }

    @JvmOverloads
    fun put(
        sourceText: String,
        targetLanguage: String,
        glossary: String,
        translated: String,
        customPrompt: String = "",
        sourceLanguage: String = AiTranslateConfig.SOURCE_AUTO,
        model: String = ""
    ) {
        putByKey(buildKey(sourceText, targetLanguage, glossary, customPrompt, sourceLanguage, model), translated)
    }

    fun size(): Int = synchronized(lock) { entries.size }

    fun clearAll() = synchronized(lock) {
        entries.clear()
        sanitizedKeys.clear()
        dirty = false
        if (cacheFile.exists()) {
            cacheFile.delete()
        }
        bumpClearGen(clearGenFile)
        loadedClearGen = readClearGen(clearGenFile)
    }

    fun flushToDisk() = synchronized(diskFlushLock) {
        val snapshot: LinkedHashMap<String, String>
        synchronized(lock) {
            val diskGen = readClearGen(clearGenFile)
            if (diskGen != loadedClearGen) {
                // Another process cleared this cache; drop in-memory entries instead of resurrecting them.
                entries.clear()
                dirty = false
                loadedClearGen = diskGen
                return
            }
            if (!dirty) return
            snapshot = LinkedHashMap(entries)
            dirty = false
        }
        val parent = cacheFile.parentFile ?: return
        if (!parent.isDirectory) {
            parent.mkdirs()
        }
        val obj = JSONObject()
        val mapObj = JSONObject()
        for ((k, v) in snapshot) {
            mapObj.put(k, v)
        }
        obj.put("version", 1)
        obj.put("entries", mapObj)
        val tmp = File(parent, "${cacheFile.name}.${System.nanoTime()}.tmp")
        try {
            tmp.writeText(obj.toString(), Charsets.UTF_8)
            try {
                tmp.setReadable(false, false)
                tmp.setReadable(true, true)
                tmp.setWritable(false, false)
                tmp.setWritable(true, true)
            } catch (_: Throwable) {
            }
            if (!tmp.renameTo(cacheFile)) {
                cacheFile.writeText(obj.toString(), Charsets.UTF_8)
            }
        } catch (_: Throwable) {
            synchronized(lock) { dirty = true }
        } finally {
            if (tmp.exists()) {
                tmp.delete()
            }
        }
    }

    private fun loadFromDisk() = synchronized(lock) {
        entries.clear()
        dirty = false
        loadedClearGen = readClearGen(clearGenFile)
        if (!cacheFile.isFile) return
        try {
            val root = JSONObject(cacheFile.readText(Charsets.UTF_8))
            val mapObj = root.optJSONObject("entries") ?: return
            val keys = mapObj.keys()
            while (keys.hasNext()) {
                val k = keys.next()
                val v = mapObj.optString(k, "")
                if (v.isNotEmpty()) {
                    entries[k] = v
                }
            }
        } catch (_: Throwable) {
            entries.clear()
        }
    }
}
