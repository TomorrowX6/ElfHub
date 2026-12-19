package io.github.elfhub

import android.content.Context
import org.json.JSONObject
import java.io.File
import java.util.Locale

/**
 * Cross-process developer settings stored in app-private storage
 * (`filesDir/developer_settings.json`, mode 0600).
 *
 * File-based atomic storage is used instead of SharedPreferences because the game
 * engines run in `:game` while Developer Settings are edited in the main UI process.
 */
object DeveloperConfig {
    private const val CONFIG_FILE_NAME = "developer_settings.json"

    const val VSYNC_AUTO = "auto"
    const val VSYNC_ON = "on"
    const val VSYNC_OFF = "off"

    const val AUDIO_AUTO = "auto"
    const val AUDIO_AAUDIO = "aaudio"
    const val AUDIO_OPENSLES = "openslES"
    const val AUDIO_ANDROID = "android"
    const val AUDIO_DUMMY = "dummy"

    val VSYNC_OPTIONS = listOf(VSYNC_AUTO, VSYNC_ON, VSYNC_OFF)
    val AUDIO_DRIVER_OPTIONS = listOf(AUDIO_AUTO, AUDIO_AAUDIO, AUDIO_OPENSLES, AUDIO_ANDROID, AUDIO_DUMMY)

    data class Config @JvmOverloads constructor(
        val fullLogEnabled: Boolean = false,
        val sdlVerboseLog: Boolean = false,
        val showPerfHud: Boolean = false,
        val showTouchDebug: Boolean = false,
        val vsyncOverride: String = VSYNC_AUTO,
        val audioDriverOverride: String = AUDIO_AUTO,
        val extraEngineArgs: String = "",
        /** Keep the display awake while a game is running (ordinary user setting). */
        val keepScreenOn: Boolean = true
    ) {
        fun hasAnyNonDefaultOption(): Boolean = this != Config(keepScreenOn = keepScreenOn)

        fun activeOverrideTags(): List<String> {
            val tags = ArrayList<String>()
            if (fullLogEnabled) tags.add("FULL_LOG")
            if (sdlVerboseLog) tags.add("SDL_VERBOSE")
            if (showPerfHud) tags.add("PERF_HUD")
            if (showTouchDebug) tags.add("TOUCH_DEBUG")
            if (vsyncOverride != VSYNC_AUTO) tags.add("VSYNC=$vsyncOverride")
            if (audioDriverOverride != AUDIO_AUTO) tags.add("AUDIO=$audioDriverOverride")
            if (extraEngineArgs.isNotBlank()) tags.add("EXTRA_ARGS")
            return tags
        }
    }

    private val fileLock = Any()

    private fun configFile(context: Context): File =
        File((context.applicationContext ?: context).filesDir, CONFIG_FILE_NAME)

    fun normalizeVsync(raw: String?): String = when (raw?.trim()?.lowercase(Locale.ROOT)) {
        VSYNC_ON, "1", "true" -> VSYNC_ON
        VSYNC_OFF, "0", "false" -> VSYNC_OFF
        else -> VSYNC_AUTO
    }

    fun normalizeAudioDriver(raw: String?): String = when (raw?.trim()?.lowercase(Locale.ROOT)) {
        AUDIO_AAUDIO -> AUDIO_AAUDIO
        "opensles" -> AUDIO_OPENSLES
        AUDIO_ANDROID -> AUDIO_ANDROID
        AUDIO_DUMMY -> AUDIO_DUMMY
        else -> AUDIO_AUTO
    }

    /**
     * Splits a command-line argument string into tokens, respecting single/double quotes
     * and backslash escapes inside double quotes.
     */
    fun parseExtraArgs(raw: String?): List<String> {
        if (raw.isNullOrBlank()) return emptyList()
        val out = ArrayList<String>()
        val cur = StringBuilder()
        var quote: Char = '\u0000'
        var escaping = false
        var hasToken = false
        for (ch in raw) {
            if (escaping) {
                cur.append(ch)
                escaping = false
                hasToken = true
                continue
            }
            if (ch == '\\' && quote != '\'') {
                escaping = true
                hasToken = true
                continue
            }
            if (quote != '\u0000') {
                if (ch == quote) {
                    quote = '\u0000'
                } else {
                    cur.append(ch)
                }
                hasToken = true
                continue
            }
            when {
                ch == '"' || ch == '\'' -> {
                    quote = ch
                    hasToken = true
                }
                ch.isWhitespace() -> {
                    if (hasToken) {
                        out.add(cur.toString())
                        cur.setLength(0)
                        hasToken = false
                    }
                }
                else -> {
                    cur.append(ch)
                    hasToken = true
                }
            }
        }
        if (escaping) {
            cur.append('\\')
        }
        if (hasToken) {
            out.add(cur.toString())
        }
        return out
    }

    fun load(context: Context): Config = synchronized(fileLock) {
        val file = configFile(context)
        if (!file.isFile) return Config()
        return try {
            fromJson(JSONObject(file.readText(Charsets.UTF_8)))
        } catch (_: Throwable) {
            Config()
        }
    }

    fun save(context: Context, config: Config): Config = synchronized(fileLock) {
        val normalized = config.copy(
            vsyncOverride = normalizeVsync(config.vsyncOverride),
            audioDriverOverride = normalizeAudioDriver(config.audioDriverOverride),
            extraEngineArgs = config.extraEngineArgs.trim()
        )
        val file = configFile(context)
        val tmp = File(file.parentFile, "$CONFIG_FILE_NAME.tmp")
        try {
            file.parentFile?.mkdirs()
            tmp.writeText(toJson(normalized).toString(2), Charsets.UTF_8)
            tmp.setReadable(false, false)
            tmp.setReadable(true, true)
            tmp.setWritable(false, false)
            tmp.setWritable(true, true)
            if (!tmp.renameTo(file)) {
                file.writeText(toJson(normalized).toString(2), Charsets.UTF_8)
                tmp.delete()
            }
        } catch (_: Throwable) {
            try {
                tmp.delete()
            } catch (_: Throwable) {
            }
        }
        normalized
    }

    fun update(context: Context, transform: (Config) -> Config): Config = synchronized(fileLock) {
        save(context, transform(load(context)))
    }

    // Keep ordinary display settings (keep-screen-on) intact when resetting developer options.
    fun reset(context: Context): Config = update(context) { Config(keepScreenOn = it.keepScreenOn) }

    internal fun toJson(config: Config): JSONObject = JSONObject().apply {
        put("full_log_enabled", config.fullLogEnabled)
        put("sdl_verbose_log", config.sdlVerboseLog)
        put("show_perf_hud", config.showPerfHud)
        put("show_touch_debug", config.showTouchDebug)
        put("vsync_override", config.vsyncOverride)
        put("audio_driver_override", config.audioDriverOverride)
        put("extra_engine_args", config.extraEngineArgs)
        put("keep_screen_on", config.keepScreenOn)
    }

    internal fun fromJson(root: JSONObject): Config = Config(
        fullLogEnabled = root.optBoolean("full_log_enabled", false),
        sdlVerboseLog = root.optBoolean("sdl_verbose_log", false),
        showPerfHud = root.optBoolean("show_perf_hud", false),
        showTouchDebug = root.optBoolean("show_touch_debug", false),
        vsyncOverride = normalizeVsync(root.optString("vsync_override", VSYNC_AUTO)),
        audioDriverOverride = normalizeAudioDriver(root.optString("audio_driver_override", AUDIO_AUTO)),
        extraEngineArgs = root.optString("extra_engine_args", "").trim(),
        keepScreenOn = root.optBoolean("keep_screen_on", true)
    )
}
