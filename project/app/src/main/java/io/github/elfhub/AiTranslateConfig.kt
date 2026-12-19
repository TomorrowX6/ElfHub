package io.github.elfhub

import android.content.Context
import org.json.JSONObject
import java.io.File
import java.util.Locale

/**
 * Cross-process AI machine translation configuration stored in app-private storage
 * (`filesDir/ai_translate_config.json`, mode 0600).
 *
 * File-based atomic storage is used instead of SharedPreferences because the game
 * runs in `:game` while settings are edited in the main UI process.
 */
object AiTranslateConfig {
    private const val CONFIG_FILE_NAME = "ai_translate_config.json"

    const val DEFAULT_BASE_URL = "https://api.deepseek.com/v1"
    const val DEFAULT_MODEL = "deepseek-flash"
    const val DEFAULT_TARGET_LANG = "简体中文"
    const val SOURCE_AUTO = "auto"
    const val MODE_OVERLAY = "overlay"
    const val MODE_INJECT = "inject"
    const val DEFAULT_CONTEXT_TURNS = 4
    const val MIN_CONTEXT_TURNS = 0
    const val MAX_CONTEXT_TURNS = 10
    const val DEFAULT_PREFETCH_COUNT = 16
    const val MIN_PREFETCH_COUNT = 0
    const val MAX_PREFETCH_COUNT = 32
    const val DEFAULT_TIMEOUT_SECONDS = 20
    const val MIN_TIMEOUT_SECONDS = 5
    const val MAX_TIMEOUT_SECONDS = 60
    const val DEFAULT_TEMPERATURE = 0.2
    const val DEFAULT_FONT_SIZE_SP = 15
    const val MIN_FONT_SIZE_SP = 11
    const val MAX_FONT_SIZE_SP = 24
    const val DEFAULT_ALPHA_PERCENT = 78
    const val MIN_ALPHA_PERCENT = 35
    const val MAX_ALPHA_PERCENT = 100
    const val UNSET_OVERLAY_POS = -10f
    const val MIN_OVERLAY_POS_FRACTION = -0.95f
    const val MAX_OVERLAY_POS_FRACTION = 1.50f

    data class ProviderPreset(
        val id: String,
        val label: String,
        val baseUrl: String,
        val defaultModel: String,
        val requiresApiKey: Boolean = true
    )

    val PROVIDER_PRESETS: List<ProviderPreset> = listOf(
        ProviderPreset(
            id = "deepseek",
            label = "DeepSeek",
            baseUrl = "https://api.deepseek.com/v1",
            defaultModel = "deepseek-flash"
        ),
        ProviderPreset(
            id = "gemini",
            label = "Gemini",
            baseUrl = "https://generativelanguage.googleapis.com/v1beta/openai",
            defaultModel = "gemini-3.8-flash"
        ),
        ProviderPreset(
            id = "openai",
            label = "OpenAI",
            baseUrl = "https://api.openai.com/v1",
            defaultModel = "gpt-6-luna"
        ),
        ProviderPreset(
            id = "claude",
            label = "Claude",
            baseUrl = "https://api.anthropic.com/v1",
            defaultModel = "claude-haiku-5-5"
        ),
        ProviderPreset(
            id = "qwen",
            label = "通义千问",
            baseUrl = "https://dashscope.aliyuncs.com/compatible-mode/v1",
            defaultModel = "qwen3.8-flash"
        ),
        ProviderPreset(
            id = "zhipu",
            label = "智谱 GLM",
            baseUrl = "https://open.bigmodel.cn/api/paas/v4",
            defaultModel = "glm-5.3-flash"
        ),
        ProviderPreset(
            id = "kimi",
            label = "Kimi",
            baseUrl = "https://api.moonshot.cn/v1",
            defaultModel = "kimi-k3.1-pro-highspeed"
        ),
        ProviderPreset(
            id = "doubao",
            label = "火山方舟",
            baseUrl = "https://ark.cn-beijing.volces.com/api/v3",
            defaultModel = "doubao-seed-2-1-lite-260915"
        ),
        ProviderPreset(
            id = "minimax",
            label = "MiniMax",
            baseUrl = "https://api.minimaxi.com/v1",
            defaultModel = "MiniMax-M3.1-Flash"
        ),
        ProviderPreset(
            id = "siliconflow",
            label = "硅基流动",
            baseUrl = "https://api.siliconflow.cn/v1",
            defaultModel = "Qwen/Qwen3.8-27B"
        ),
        ProviderPreset(
            id = "openrouter",
            label = "OpenRouter",
            baseUrl = "https://openrouter.ai/api/v1",
            defaultModel = "google/gemini-3.8-flash"
        ),
        ProviderPreset(
            id = "groq",
            label = "Groq",
            baseUrl = "https://api.groq.com/openai/v1",
            defaultModel = "qwen/qwen3.8-27b"
        ),
        ProviderPreset(
            id = "xai",
            label = "xAI Grok",
            baseUrl = "https://api.x.ai/v1",
            defaultModel = "grok-4.7"
        ),
        ProviderPreset(
            id = "sakura",
            label = "SakuraLLM",
            baseUrl = "http://127.0.0.1:8080/v1",
            defaultModel = "sakura",
            requiresApiKey = false
        ),
        ProviderPreset(
            id = "ollama",
            label = "Ollama",
            baseUrl = "http://127.0.0.1:11434/v1",
            defaultModel = "qwen3.5:9b",
            requiresApiKey = false
        )
    )

    /**
     * Default translation target derived from the app's current effective language setting:
     * zh-Hant/TW/HK/MO -> 繁體中文, zh -> 简体中文, ja -> 日本語, everything else -> English
     * (matching Android's default res/values/strings.xml).
     */
    fun defaultTargetLanguageForLocale(locale: Locale): String =
        when (locale.language.lowercase(Locale.ROOT)) {
            "zh" -> if (locale.country.uppercase(Locale.ROOT) in setOf("TW", "HK", "MO") ||
                locale.script.equals("Hant", ignoreCase = true)
            ) "繁體中文" else "简体中文"
            "ja" -> "日本語"
            else -> "English"
        }

    fun defaultTargetLanguage(context: Context): String =
        defaultTargetLanguageForLocale(AppSettings.resolveLocale(context))

    fun effectiveTargetLanguage(context: Context, rawTargetLanguage: String?): String =
        rawTargetLanguage?.trim()?.takeIf { it.isNotEmpty() } ?: defaultTargetLanguage(context)

    @JvmOverloads
    fun effectiveTargetLanguage(context: Context, config: GlobalConfig, gameKey: String? = null): String {
        val game = config.forGame(gameKey)
        return game.targetLanguageOverride.trim()
            .ifEmpty { config.targetLanguage.trim() }
            .ifEmpty { defaultTargetLanguage(context) }
    }

    fun effectiveTargetLanguage(context: Context): String =
        effectiveTargetLanguage(context, load(context))

    val TARGET_LANGUAGE_OPTIONS: List<String> = listOf(
        "简体中文",
        "繁體中文",
        "English",
        "日本語",
        "한국어"
    )

    val SOURCE_LANGUAGE_OPTIONS: List<String> = listOf(
        SOURCE_AUTO,
        "日本語",
        "English",
        "简体中文",
        "繁體中文"
    )

    data class GameSettings(
        val enabled: Boolean = false,
        val displayMode: String = MODE_INJECT,
        val sourceLanguage: String = SOURCE_AUTO,
        val targetLanguageOverride: String = "",
        val glossary: String = "",
        val customPrompt: String = ""
    )

    data class GlobalConfig @JvmOverloads constructor(
        val revision: Long = 0L,
        val apiBaseUrl: String = DEFAULT_BASE_URL,
        val apiKey: String = "",
        val model: String = DEFAULT_MODEL,
        val targetLanguage: String = "",
        val contextTurns: Int = DEFAULT_CONTEXT_TURNS,
        val timeoutSeconds: Int = DEFAULT_TIMEOUT_SECONDS,
        val temperature: Double = DEFAULT_TEMPERATURE,
        val showOriginalText: Boolean = true,
        val overlayTransparent: Boolean = false,
        val overlayFontSizeSp: Int = DEFAULT_FONT_SIZE_SP,
        val overlayAlphaPercent: Int = DEFAULT_ALPHA_PERCENT,
        val overlayPosXFraction: Float = UNSET_OVERLAY_POS,
        val overlayPosYFraction: Float = UNSET_OVERLAY_POS,
        val games: Map<String, GameSettings> = emptyMap(),
        val prefetchCount: Int = DEFAULT_PREFETCH_COUNT,
        val overlayLocked: Boolean = false
    ) {
        fun forGame(gameKey: String?): GameSettings {
            val norm = normalizeGameKey(gameKey) ?: return GameSettings()
            return games[norm] ?: GameSettings()
        }

        @JvmOverloads
        fun effectiveTargetLanguage(context: Context, gameKey: String? = null): String =
            AiTranslateConfig.effectiveTargetLanguage(context, this, gameKey)

        fun effectiveForGame(context: Context, gameKey: String?): EffectiveConfig =
            effectiveForGame(gameKey, defaultTargetLanguage(context))

        @JvmOverloads
        fun effectiveForGame(
            gameKey: String?,
            fallbackTargetLanguage: String = DEFAULT_TARGET_LANG
        ): EffectiveConfig {
            val game = forGame(gameKey)
            val fallback = fallbackTargetLanguage.trim().ifEmpty { DEFAULT_TARGET_LANG }
            return EffectiveConfig(
                revision = revision,
                gameKey = normalizeGameKey(gameKey).orEmpty(),
                enabled = game.enabled,
                displayMode = normalizeDisplayMode(game.displayMode),
                apiBaseUrl = apiBaseUrl.trim(),
                apiKey = apiKey.trim(),
                model = model.trim(),
                sourceLanguage = game.sourceLanguage.trim().ifEmpty { SOURCE_AUTO },
                targetLanguage = game.targetLanguageOverride.trim()
                    .ifEmpty { targetLanguage.trim().ifEmpty { fallback } },
                glossary = game.glossary.trim(),
                customPrompt = game.customPrompt.trim(),
                contextTurns = contextTurns.coerceIn(MIN_CONTEXT_TURNS, MAX_CONTEXT_TURNS),
                timeoutSeconds = timeoutSeconds.coerceIn(MIN_TIMEOUT_SECONDS, MAX_TIMEOUT_SECONDS),
                temperature = temperature.coerceIn(0.0, 1.5),
                showOriginalText = showOriginalText,
                overlayTransparent = overlayTransparent,
                overlayFontSizeSp = overlayFontSizeSp.coerceIn(MIN_FONT_SIZE_SP, MAX_FONT_SIZE_SP),
                overlayAlphaPercent = overlayAlphaPercent.coerceIn(MIN_ALPHA_PERCENT, MAX_ALPHA_PERCENT),
                overlayPosXFraction = overlayPosXFraction,
                overlayPosYFraction = overlayPosYFraction,
                prefetchCount = prefetchCount.coerceIn(MIN_PREFETCH_COUNT, MAX_PREFETCH_COUNT),
                overlayLocked = overlayLocked
            )
        }
    }

    data class EffectiveConfig @JvmOverloads constructor(
        val revision: Long,
        val gameKey: String,
        val enabled: Boolean,
        val displayMode: String = MODE_INJECT,
        val apiBaseUrl: String,
        val apiKey: String,
        val model: String,
        val sourceLanguage: String,
        val targetLanguage: String,
        val glossary: String,
        val customPrompt: String,
        val contextTurns: Int,
        val timeoutSeconds: Int,
        val temperature: Double,
        val showOriginalText: Boolean,
        val overlayTransparent: Boolean = false,
        val overlayFontSizeSp: Int,
        val overlayAlphaPercent: Int,
        val overlayPosXFraction: Float,
        val overlayPosYFraction: Float,
        val prefetchCount: Int = DEFAULT_PREFETCH_COUNT,
        val overlayLocked: Boolean = false
    ) {
        fun isEndpointConfigured(): Boolean =
            apiBaseUrl.isNotBlank() && model.isNotBlank()

        fun isLikelyLocalEndpoint(): Boolean {
            val trimmed = apiBaseUrl.trim()
            if (trimmed.isEmpty()) return false
            val host = try {
                java.net.URI(trimmed).host
            } catch (_: Throwable) {
                null
            }
            if (!host.isNullOrBlank()) {
                return isLocalOrLanHost(host)
            }
            val lower = trimmed.lowercase(Locale.ROOT)
            return lower.startsWith("http://127.0.0.1") ||
                lower.startsWith("http://localhost") ||
                lower.startsWith("http://10.") ||
                lower.startsWith("http://192.168.") ||
                lower.startsWith("http://[::1]")
        }

        fun isReadyToTranslate(): Boolean =
            isEndpointConfigured() && (apiKey.isNotBlank() || isLikelyLocalEndpoint())

        val isInjectMode: Boolean
            get() = normalizeDisplayMode(displayMode) == MODE_INJECT
    }

    private val fileLock = Any()

    fun normalizeDisplayMode(raw: String?): String =
        if (raw?.trim().equals(MODE_OVERLAY, ignoreCase = true)) MODE_OVERLAY else MODE_INJECT

    private fun parseIpv4Octets(host: String): IntArray? {
        val parts = host.split('.')
        if (parts.size != 4) return null
        val octets = IntArray(4)
        for (i in 0 until 4) {
            val p = parts[i]
            if (p.isEmpty() || p.length > 3 || !p.all { it in '0'..'9' }) return null
            val v = p.toIntOrNull() ?: return null
            if (v !in 0..255) return null
            octets[i] = v
        }
        return octets
    }

    private fun isValidIpv6Literal(host: String): Boolean {
        if (!host.contains(':')) return false
        if (host.startsWith(":") && !host.startsWith("::")) return false
        if (host.endsWith(":") && !host.endsWith("::")) return false
        val doubleColonIdx = host.indexOf("::")
        if (doubleColonIdx >= 0 && host.indexOf("::", doubleColonIdx + 2) >= 0) return false
        if (host.contains(":::")) return false

        val halves = if (doubleColonIdx >= 0) {
            listOf(host.substring(0, doubleColonIdx), host.substring(doubleColonIdx + 2))
        } else {
            listOf(host)
        }
        var groupCount = 0
        for ((halfIdx, half) in halves.withIndex()) {
            if (half.isEmpty()) continue
            val groups = half.split(':')
            for ((gIdx, g) in groups.withIndex()) {
                val isLastOverall = halfIdx == halves.lastIndex && gIdx == groups.lastIndex
                if (isLastOverall && g.contains('.')) {
                    if (parseIpv4Octets(g) == null) return false
                    groupCount += 2
                } else {
                    if (g.isEmpty() || g.length > 4 || !g.all { it in '0'..'9' || it in 'a'..'f' }) return false
                    groupCount += 1
                }
            }
        }
        return if (doubleColonIdx >= 0) groupCount < 8 else groupCount == 8
    }

    fun isLocalOrLanHost(rawHost: String): Boolean {
        val trimmed = rawHost.trim().lowercase(Locale.ROOT)
        val h = if (trimmed.startsWith('[') && trimmed.endsWith(']')) {
            trimmed.substring(1, trimmed.length - 1)
        } else {
            trimmed
        }
        if (h.isEmpty()) return false
        if (h == "localhost" || h == "::1") return true
        if (h.endsWith(".local") || h.endsWith(".lan") || h.endsWith(".localhost")) return true
        val ipv4 = parseIpv4Octets(h)
        if (ipv4 != null) {
            if (ipv4[0] == 127 || ipv4[0] == 10) return true
            if (ipv4[0] == 192 && ipv4[1] == 168) return true
            if (ipv4[0] == 172 && ipv4[1] in 16..31) return true
            return false
        }
        if (h.contains(':') && isValidIpv6Literal(h)) {
            val firstGroup = h.substringBefore(':')
            if (firstGroup.length == 4) {
                val value = firstGroup.toIntOrNull(16)
                if (value != null && ((value and 0xFE00) == 0xFC00 || (value and 0xFFC0) == 0xFE80)) {
                    return true
                }
            }
        }
        return false
    }

    fun normalizeGameKey(raw: String?): String? =
        raw?.trim()?.takeIf { it.isNotEmpty() }

    fun parseGlossaryEntries(glossary: String): List<Pair<String, String>> {
        if (glossary.isBlank()) return emptyList()
        val result = ArrayList<Pair<String, String>>()
        for (rawLine in glossary.lineSequence()) {
            val line = rawLine.trim()
            if (line.isEmpty() || line.startsWith("#") || line.startsWith("//")) continue
            val sep = when {
                line.contains('=') -> '='
                line.contains("->") -> null
                line.contains('：') -> '：'
                line.contains(':') -> ':'
                else -> null
            }
            val pair = if (sep != null) {
                val idx = line.indexOf(sep)
                line.substring(0, idx).trim() to line.substring(idx + 1).trim()
            } else if (line.contains("->")) {
                val idx = line.indexOf("->")
                line.substring(0, idx).trim() to line.substring(idx + 2).trim()
            } else {
                continue
            }
            if (pair.first.isNotEmpty() && pair.second.isNotEmpty()) {
                result.add(pair)
            }
        }
        return result
    }

    private fun configFile(context: Context): File =
        File(context.applicationContext.filesDir, CONFIG_FILE_NAME)

    fun load(context: Context): GlobalConfig = synchronized(fileLock) {
        val file = configFile(context)
        if (!file.isFile) return GlobalConfig()
        return try {
            fromJson(JSONObject(file.readText(Charsets.UTF_8)))
        } catch (_: Throwable) {
            GlobalConfig()
        }
    }

    fun isEnabledForGame(context: Context, gameKey: String?): Boolean {
        val norm = normalizeGameKey(gameKey) ?: return false
        return load(context).forGame(norm).enabled
    }

    fun updateEnabledForGame(context: Context, gameKey: String?, enabled: Boolean): GlobalConfig = synchronized(fileLock) {
        val norm = normalizeGameKey(gameKey) ?: return load(context)
        val current = load(context)
        val oldGame = current.forGame(norm)
        if (oldGame.enabled == enabled) {
            current
        } else {
            val updatedGames = LinkedHashMap(current.games)
            updatedGames[norm] = oldGame.copy(enabled = enabled)
            save(context, current.copy(games = updatedGames))
        }
    }

    fun updateDisplayModeForGame(context: Context, gameKey: String?, mode: String): GlobalConfig = synchronized(fileLock) {
        val norm = normalizeGameKey(gameKey) ?: return load(context)
        val current = load(context)
        val normalizedMode = normalizeDisplayMode(mode)
        val oldGame = current.forGame(norm)
        if (oldGame.displayMode == normalizedMode) {
            current
        } else {
            val updatedGames = LinkedHashMap(current.games)
            updatedGames[norm] = oldGame.copy(displayMode = normalizedMode)
            save(context, current.copy(games = updatedGames))
        }
    }

    fun save(context: Context, config: GlobalConfig): GlobalConfig = synchronized(fileLock) {
        val existingRev = try {
            val f = configFile(context)
            if (f.isFile) JSONObject(f.readText(Charsets.UTF_8)).optLong("revision", 0L) else 0L
        } catch (_: Throwable) {
            0L
        }
        val next = config.copy(
            revision = maxOf(existingRev, config.revision) + 1L,
            apiBaseUrl = config.apiBaseUrl.trim(),
            apiKey = config.apiKey.trim(),
            model = config.model.trim(),
            targetLanguage = config.targetLanguage.trim(),
            contextTurns = config.contextTurns.coerceIn(MIN_CONTEXT_TURNS, MAX_CONTEXT_TURNS),
            prefetchCount = config.prefetchCount.coerceIn(MIN_PREFETCH_COUNT, MAX_PREFETCH_COUNT),
            timeoutSeconds = config.timeoutSeconds.coerceIn(MIN_TIMEOUT_SECONDS, MAX_TIMEOUT_SECONDS),
            temperature = config.temperature.coerceIn(0.0, 1.5),
            overlayFontSizeSp = config.overlayFontSizeSp.coerceIn(MIN_FONT_SIZE_SP, MAX_FONT_SIZE_SP),
            overlayAlphaPercent = config.overlayAlphaPercent.coerceIn(MIN_ALPHA_PERCENT, MAX_ALPHA_PERCENT)
        )
        writeAtomically(configFile(context), toJson(next).toString(2))
        next
    }

    fun hasCustomOverlayPosition(xFraction: Float, yFraction: Float): Boolean {
        if (xFraction <= -5f || yFraction <= -5f) return false
        // Backward compatibility with legacy unset sentinel (-1f, -1f).
        if (kotlin.math.abs(xFraction + 1f) < 0.001f && kotlin.math.abs(yFraction + 1f) < 0.001f) {
            return false
        }
        return xFraction in MIN_OVERLAY_POS_FRACTION..MAX_OVERLAY_POS_FRACTION &&
            yFraction in MIN_OVERLAY_POS_FRACTION..MAX_OVERLAY_POS_FRACTION
    }

    fun updateOverlayPosition(context: Context, xFraction: Float, yFraction: Float) {
        synchronized(fileLock) {
            val current = load(context)
            val clampedX = xFraction.coerceIn(MIN_OVERLAY_POS_FRACTION, MAX_OVERLAY_POS_FRACTION)
            val clampedY = yFraction.coerceIn(MIN_OVERLAY_POS_FRACTION, MAX_OVERLAY_POS_FRACTION)
            if (kotlin.math.abs(current.overlayPosXFraction - clampedX) < 0.003f &&
                kotlin.math.abs(current.overlayPosYFraction - clampedY) < 0.003f
            ) {
                return
            }
            save(context, current.copy(overlayPosXFraction = clampedX, overlayPosYFraction = clampedY))
        }
    }

    fun updateShowOriginalText(context: Context, showOriginal: Boolean): GlobalConfig = synchronized(fileLock) {
        val current = load(context)
        if (current.showOriginalText == showOriginal) {
            current
        } else {
            save(context, current.copy(showOriginalText = showOriginal))
        }
    }

    fun updateOverlayTransparent(context: Context, transparent: Boolean): GlobalConfig = synchronized(fileLock) {
        val current = load(context)
        if (current.overlayTransparent == transparent) {
            current
        } else {
            save(context, current.copy(overlayTransparent = transparent))
        }
    }

    fun updateOverlayLocked(context: Context, locked: Boolean): GlobalConfig = synchronized(fileLock) {
        val current = load(context)
        if (current.overlayLocked == locked) {
            current
        } else {
            save(context, current.copy(overlayLocked = locked))
        }
    }

    fun toJson(config: GlobalConfig): JSONObject {
        val root = JSONObject()
        root.put("revision", config.revision)
        root.put("apiBaseUrl", config.apiBaseUrl)
        root.put("apiKey", config.apiKey)
        root.put("model", config.model)
        root.put("targetLanguage", config.targetLanguage)
        root.put("contextTurns", config.contextTurns)
        root.put("prefetchCount", config.prefetchCount)
        root.put("timeoutSeconds", config.timeoutSeconds)
        root.put("temperature", config.temperature)
        root.put("showOriginalText", config.showOriginalText)
        root.put("overlayTransparent", config.overlayTransparent)
        root.put("overlayLocked", config.overlayLocked)
        root.put("overlayFontSizeSp", config.overlayFontSizeSp)
        root.put("overlayAlphaPercent", config.overlayAlphaPercent)
        root.put("overlayPosXFraction", config.overlayPosXFraction.toDouble())
        root.put("overlayPosYFraction", config.overlayPosYFraction.toDouble())
        val gamesObj = JSONObject()
        for ((key, gs) in config.games) {
            val norm = normalizeGameKey(key) ?: continue
            val g = JSONObject()
            g.put("enabled", gs.enabled)
            g.put("displayMode", normalizeDisplayMode(gs.displayMode))
            g.put("sourceLanguage", gs.sourceLanguage)
            g.put("targetLanguageOverride", gs.targetLanguageOverride)
            g.put("glossary", gs.glossary)
            g.put("customPrompt", gs.customPrompt)
            gamesObj.put(norm, g)
        }
        root.put("games", gamesObj)
        return root
    }

    fun fromJson(root: JSONObject): GlobalConfig {
        val games = LinkedHashMap<String, GameSettings>()
        val gamesObj = root.optJSONObject("games")
        if (gamesObj != null) {
            val keys = gamesObj.keys()
            while (keys.hasNext()) {
                val key = keys.next()
                val norm = normalizeGameKey(key) ?: continue
                val g = gamesObj.optJSONObject(key) ?: continue
                games[norm] = GameSettings(
                    enabled = g.optBoolean("enabled", false),
                    displayMode = normalizeDisplayMode(g.optString("displayMode", MODE_INJECT)),
                    sourceLanguage = g.optString("sourceLanguage", SOURCE_AUTO).ifBlank { SOURCE_AUTO },
                    targetLanguageOverride = g.optString("targetLanguageOverride", ""),
                    glossary = g.optString("glossary", ""),
                    customPrompt = g.optString("customPrompt", "")
                )
            }
        }
        return GlobalConfig(
            revision = root.optLong("revision", 0L),
            apiBaseUrl = root.optString("apiBaseUrl", DEFAULT_BASE_URL),
            apiKey = root.optString("apiKey", ""),
            model = root.optString("model", DEFAULT_MODEL),
            targetLanguage = root.optString("targetLanguage", "").trim(),
            contextTurns = root.optInt("contextTurns", DEFAULT_CONTEXT_TURNS)
                .coerceIn(MIN_CONTEXT_TURNS, MAX_CONTEXT_TURNS),
            timeoutSeconds = root.optInt("timeoutSeconds", DEFAULT_TIMEOUT_SECONDS)
                .coerceIn(MIN_TIMEOUT_SECONDS, MAX_TIMEOUT_SECONDS),
            temperature = root.optDouble("temperature", DEFAULT_TEMPERATURE).coerceIn(0.0, 1.5),
            showOriginalText = root.optBoolean("showOriginalText", true),
            overlayTransparent = root.optBoolean("overlayTransparent", false),
            overlayFontSizeSp = root.optInt("overlayFontSizeSp", DEFAULT_FONT_SIZE_SP)
                .coerceIn(MIN_FONT_SIZE_SP, MAX_FONT_SIZE_SP),
            overlayAlphaPercent = root.optInt("overlayAlphaPercent", DEFAULT_ALPHA_PERCENT)
                .coerceIn(MIN_ALPHA_PERCENT, MAX_ALPHA_PERCENT),
            overlayPosXFraction = root.optDouble("overlayPosXFraction", UNSET_OVERLAY_POS.toDouble()).toFloat(),
            overlayPosYFraction = root.optDouble("overlayPosYFraction", UNSET_OVERLAY_POS.toDouble()).toFloat(),
            games = games,
            prefetchCount = root.optInt("prefetchCount", DEFAULT_PREFETCH_COUNT)
                .coerceIn(MIN_PREFETCH_COUNT, MAX_PREFETCH_COUNT),
            overlayLocked = root.optBoolean("overlayLocked", false)
        )
    }

    private fun writeAtomically(target: File, content: String) {
        val parent = target.parentFile ?: return
        if (!parent.isDirectory) {
            parent.mkdirs()
        }
        val tmp = File(parent, "${target.name}.${System.nanoTime()}.tmp")
        try {
            tmp.writeText(content, Charsets.UTF_8)
            applyPrivatePermissions(tmp)
            if (!tmp.renameTo(target)) {
                target.writeText(content, Charsets.UTF_8)
                applyPrivatePermissions(target)
            }
        } finally {
            if (tmp.exists()) {
                tmp.delete()
            }
        }
    }

    private fun applyPrivatePermissions(file: File) {
        try {
            file.setReadable(false, false)
            file.setReadable(true, true)
            file.setWritable(false, false)
            file.setWritable(true, true)
        } catch (_: Throwable) {
        }
    }
}
