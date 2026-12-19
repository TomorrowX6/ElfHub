package io.github.elfhub

import android.Manifest
import android.app.Activity
import android.app.Application
import android.app.Dialog
import android.app.UiModeManager
import android.content.Context
import android.content.Intent
import android.content.SharedPreferences
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.content.res.Resources
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.os.StatFs
import android.view.ContextThemeWrapper
import android.widget.Toast
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.nio.file.Files
import java.nio.file.Path
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CopyOnWriteArraySet
import java.util.concurrent.Executors
import java.util.concurrent.Future
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

enum class GameSortMode(val key: String) {
    CATALOG("catalog"),
    NAME("name"),
    RELEASE_DATE("release_date");

    companion object {
        fun fromKey(raw: String?): GameSortMode =
            values().firstOrNull { it.key == raw } ?: CATALOG
    }
}

object AppSettings {
    private const val PREFS_NAME = "elfhub_settings"
    private const val KEY_THEME_MODE = "theme_mode"
    private const val KEY_COLOR_PALETTE = "color_palette"
    private const val KEY_CUSTOM_PALETTE_COLOR = "custom_palette_color"
    private const val KEY_LANGUAGE = "app_language"
    private const val KEY_GAME_SORT = "game_sort"
    private const val KEY_FAVORITE_GAME_IDS = "favorite_game_ids"
    private const val KEY_ONBOARDING_COMPLETE = "onboarding_complete"
    private const val KEY_PUBLIC_STORAGE = "public_storage"
    private const val KEY_PUBLIC_STORAGE_DIRECTORY = "public_storage_directory"
    private const val KEY_ONLINE_INSTALL = "online_install_enabled"
    private const val KEY_UPDATE_CHECK_ENABLED = "update_check_enabled"
    private const val KEY_DOWNLOAD_CONCURRENCY = "download_concurrency"
    private const val KEY_BASE_SIZE_PREFIX = "base_size_"
    private const val KEY_ONLINE_CATALOG_JSON = "online_catalog_json"
    private const val KEY_ONLINE_CATALOG_TS = "online_catalog_ts"
    private const val KEY_DEFAULT_ENCODING = "default_encoding"
    private const val KEY_GAME_ENCODING_PREFIX = "game_encoding_"
    private const val KEY_GAME_ENGINE_PREFIX = "game_engine_"
    private const val KEY_ENGINE_OVERRIDE_MIGRATION_V1 = "engine_override_migration_v1"
    private const val ENGINE_OVERRIDE_MIGRATION_V1_FILE_NAME = ".engine_override_migrated_v1"
    private const val KEY_FLOATING_MENU = "floating_menu_enabled"
    private const val KEY_SPEED_MULT_PREFIX = "game_speed_mult_"
    private const val KEY_RUNNING_GAME_ID = "running_game_id"
    private const val LANG_FILE_NAME = ".app_lang"
    private const val THEME_FILE_NAME = ".app_theme"
    private const val PALETTE_FILE_NAME = ".app_palette"
    private const val CUSTOM_PALETTE_COLOR_FILE_NAME = ".app_palette_color"
    private const val FLOATING_MENU_FILE_NAME = ".floating_menu_enabled"
    private const val PUBLIC_STORAGE_FILE_NAME = ".public_storage"
    private const val PUBLIC_STORAGE_DIR_FILE_NAME = ".public_storage_dir"
    private const val RUNNING_GAME_FILE_NAME = ".running_game_id"
    private const val GAME_PREFS_DIR_NAME = ".game_prefs"

    const val THEME_AUTO = 0
    const val THEME_LIGHT = 1
    const val THEME_DARK = 2

    const val PALETTE_MONET = "monet"
    const val PALETTE_INDIGO = "indigo"
    const val PALETTE_SAKURA = "sakura"
    const val PALETTE_OCEAN = "ocean"
    const val PALETTE_FOREST = "forest"
    const val PALETTE_AMBER = "amber"
    const val PALETTE_VIOLET = "violet"
    const val PALETTE_CUSTOM = "custom"
    const val DEFAULT_CUSTOM_PALETTE_COLOR = 0xFFC2385B.toInt()

    const val LANG_AUTO = ""
    const val LANG_ZH = "zh"
    const val LANG_JA = "ja"
    const val LANG_EN = "en"

    const val ENCODING_AUTO = "auto"
    const val ENCODING_CP932 = "cp932"
    const val ENCODING_CP936 = "cp936"
    const val ENCODING_UTF8 = "utf8"

    const val ENGINE_AUTO = "auto"
    const val ENGINE_AI6WIN = "ai6win"
    const val ENGINE_AI5WIN = "ai5win"

    const val DEFAULT_SPEED_MULT = 1
    const val MIN_SPEED_MULT = 1
    const val MAX_SPEED_MULT = 4

    const val MIN_DOWNLOAD_CONCURRENCY = 1
    const val DEFAULT_DOWNLOAD_CONCURRENCY = 8
    const val MAX_DOWNLOAD_CONCURRENCY = 16

    private val initialSystemLocale: Locale = try {
        Resources.getSystem()?.configuration?.locales?.takeIf { !it.isEmpty }?.get(0)
            ?: Locale.getDefault()
    } catch (_: Throwable) {
        Locale.getDefault()
    }

    private fun prefs(context: Context): SharedPreferences =
        context.applicationContext.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    private val SAFE_PREF_REGEX = Regex("[^A-Za-z0-9._-]")
    private const val MISSING_PREF_SENTINEL = "\u0000__MISSING__"

    @Volatile private var cachedThemeMode: Int? = null
    @Volatile private var cachedThemeStamp: Long = Long.MIN_VALUE
    @Volatile private var cachedColorPalette: String? = null
    @Volatile private var cachedPaletteStamp: Long = Long.MIN_VALUE
    @Volatile private var cachedCustomPaletteColor: Int? = null
    @Volatile private var cachedCustomColorStamp: Long = Long.MIN_VALUE
    @Volatile private var cachedLanguageMode: String? = null
    @Volatile private var cachedLangStamp: Long = Long.MIN_VALUE
    @Volatile private var cachedPrefersPublicStorage: Boolean? = null
    @Volatile private var cachedPublicStorageStamp: Long = Long.MIN_VALUE
    @Volatile private var cachedPublicStorageDir: String? = null
    @Volatile private var cachedPublicStorageDirStamp: Long = Long.MIN_VALUE
    @Volatile private var cachedFloatingMenu: Boolean? = null
    @Volatile private var cachedFloatingMenuStamp: Long = Long.MIN_VALUE
    private val gamePrefCache = ConcurrentHashMap<String, String>()

    fun refreshFromDisk(@Suppress("UNUSED_PARAMETER") context: Context? = null) {
        cachedThemeMode = null
        cachedThemeStamp = Long.MIN_VALUE
        cachedColorPalette = null
        cachedPaletteStamp = Long.MIN_VALUE
        cachedCustomPaletteColor = null
        cachedCustomColorStamp = Long.MIN_VALUE
        cachedLanguageMode = null
        cachedLangStamp = Long.MIN_VALUE
        cachedPrefersPublicStorage = null
        cachedPublicStorageStamp = Long.MIN_VALUE
        cachedPublicStorageDir = null
        cachedPublicStorageDirStamp = Long.MIN_VALUE
        cachedFloatingMenu = null
        cachedFloatingMenuStamp = Long.MIN_VALUE
        gamePrefCache.clear()
    }

    private fun appFilesDir(context: Context): File =
        (context.applicationContext ?: context).filesDir

    @Volatile
    private var cachedIsGameProcess: Boolean? = null

    internal fun isGameProcess(): Boolean {
        cachedIsGameProcess?.let { return it }
        val procName = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            runCatching { Application.getProcessName() }.getOrNull()
        } else {
            null
        } ?: runCatching {
            File("/proc/self/cmdline").readText(Charsets.US_ASCII).substringBefore('\u0000')
        }.getOrNull()
        val result = procName != null && procName.endsWith(":game")
        cachedIsGameProcess = result
        return result
    }

    private fun fileStamp(f: File): Long {
        if (!f.isFile) return -1L
        return (f.lastModified() * 31L) xor f.length()
    }

    // --- Theme (Day / Night / Auto) ---

    fun getThemeMode(context: Context): Int {
        val cached = cachedThemeMode
        if (cached != null && !isGameProcess()) return cached
        val f = File(appFilesDir(context), THEME_FILE_NAME)
        val stamp = fileStamp(f)
        if (cached != null && stamp == cachedThemeStamp) return cached
        val resolved = try {
            if (f.isFile) {
                f.readText(Charsets.UTF_8).trim().toIntOrNull()?.coerceIn(THEME_AUTO, THEME_DARK)
            } else null
        } catch (_: Throwable) {
            null
        } ?: prefs(context).getInt(KEY_THEME_MODE, THEME_AUTO).coerceIn(THEME_AUTO, THEME_DARK)
        cachedThemeMode = resolved
        cachedThemeStamp = fileStamp(f)
        return resolved
    }

    fun setThemeMode(context: Context, mode: Int) {
        val valid = mode.coerceIn(THEME_AUTO, THEME_DARK)
        cachedThemeMode = valid
        prefs(context).edit().putInt(KEY_THEME_MODE, valid).apply()
        val f = File(appFilesDir(context), THEME_FILE_NAME)
        try {
            writeFileAtomically(f, valid.toString())
        } catch (_: Throwable) {
        }
        cachedThemeStamp = fileStamp(f)
        applyPlatformNightMode(context, valid)
    }

    fun applyPlatformNightMode(context: Context, mode: Int = getThemeMode(context)) {
        if (Build.VERSION.SDK_INT >= 31) {
            try {
                val mgr = context.getSystemService(Context.UI_MODE_SERVICE) as? UiModeManager
                val nightMode = when (mode) {
                    THEME_LIGHT -> UiModeManager.MODE_NIGHT_NO
                    THEME_DARK -> UiModeManager.MODE_NIGHT_YES
                    else -> UiModeManager.MODE_NIGHT_AUTO
                }
                mgr?.setApplicationNightMode(nightMode)
            } catch (_: Throwable) {
            }
        }
    }

    fun systemNightBits(): Int =
        Resources.getSystem().configuration.uiMode and Configuration.UI_MODE_NIGHT_MASK

    fun effectiveNightBits(mode: Int): Int = when (mode) {
        THEME_LIGHT -> Configuration.UI_MODE_NIGHT_NO
        THEME_DARK -> Configuration.UI_MODE_NIGHT_YES
        else -> systemNightBits()
    }

    fun effectiveNightBits(context: Context): Int = effectiveNightBits(getThemeMode(context))

    // --- Color Palette (Material You Monet + 6 curated palettes + custom) ---

    fun isMonetSupported(): Boolean = Build.VERSION.SDK_INT >= 31

    fun defaultColorPalette(): String = if (isMonetSupported()) PALETTE_MONET else PALETTE_INDIGO

    fun availableColorPalettes(): List<String> = buildList {
        if (isMonetSupported()) add(PALETTE_MONET)
        add(PALETTE_INDIGO)
        add(PALETTE_SAKURA)
        add(PALETTE_OCEAN)
        add(PALETTE_FOREST)
        add(PALETTE_AMBER)
        add(PALETTE_VIOLET)
        add(PALETTE_CUSTOM)
    }

    private fun normalizeColorPalette(raw: String?): String = when (raw?.trim()?.lowercase(Locale.ROOT)) {
        PALETTE_MONET -> if (isMonetSupported()) PALETTE_MONET else PALETTE_INDIGO
        PALETTE_INDIGO -> PALETTE_INDIGO
        PALETTE_SAKURA -> PALETTE_SAKURA
        PALETTE_OCEAN -> PALETTE_OCEAN
        PALETTE_FOREST -> PALETTE_FOREST
        PALETTE_AMBER -> PALETTE_AMBER
        PALETTE_VIOLET -> PALETTE_VIOLET
        PALETTE_CUSTOM -> PALETTE_CUSTOM
        else -> defaultColorPalette()
    }

    fun getCustomPaletteColor(context: Context): Int {
        val cached = cachedCustomPaletteColor
        if (cached != null && !isGameProcess()) return cached
        val f = File(appFilesDir(context), CUSTOM_PALETTE_COLOR_FILE_NAME)
        val stamp = fileStamp(f)
        if (cached != null && stamp == cachedCustomColorStamp) return cached
        val resolved = try {
            val fromFile = if (f.isFile) CustomPalette.parseHex(f.readText(Charsets.UTF_8)) else null
            fromFile ?: CustomPalette.sanitizeSeed(
                prefs(context).getInt(KEY_CUSTOM_PALETTE_COLOR, DEFAULT_CUSTOM_PALETTE_COLOR)
            )
        } catch (_: Throwable) {
            CustomPalette.sanitizeSeed(
                prefs(context).getInt(KEY_CUSTOM_PALETTE_COLOR, DEFAULT_CUSTOM_PALETTE_COLOR)
            )
        }
        cachedCustomPaletteColor = resolved
        cachedCustomColorStamp = fileStamp(f)
        return resolved
    }

    fun setCustomPaletteColor(context: Context, color: Int) {
        val valid = CustomPalette.sanitizeSeed(color)
        cachedCustomPaletteColor = valid
        prefs(context).edit().putInt(KEY_CUSTOM_PALETTE_COLOR, valid).apply()
        val f = File(appFilesDir(context), CUSTOM_PALETTE_COLOR_FILE_NAME)
        try {
            writeFileAtomically(f, CustomPalette.formatHex(valid))
        } catch (_: Throwable) {
        }
        cachedCustomColorStamp = fileStamp(f)
    }

    fun getColorPalette(context: Context): String {
        val cached = cachedColorPalette
        if (cached != null && !isGameProcess()) return cached
        val f = File(appFilesDir(context), PALETTE_FILE_NAME)
        val stamp = fileStamp(f)
        if (cached != null && stamp == cachedPaletteStamp) return cached
        val resolved = try {
            if (f.isFile) {
                normalizeColorPalette(f.readText(Charsets.UTF_8))
            } else null
        } catch (_: Throwable) {
            null
        } ?: normalizeColorPalette(prefs(context).getString(KEY_COLOR_PALETTE, null))
        cachedColorPalette = resolved
        cachedPaletteStamp = fileStamp(f)
        return resolved
    }

    fun setColorPalette(context: Context, palette: String) {
        val valid = normalizeColorPalette(palette)
        cachedColorPalette = valid
        prefs(context).edit().putString(KEY_COLOR_PALETTE, valid).apply()
        val f = File(appFilesDir(context), PALETTE_FILE_NAME)
        try {
            writeFileAtomically(f, valid)
        } catch (_: Throwable) {
        }
        cachedPaletteStamp = fileStamp(f)
    }

    fun resolveThemeRes(context: Context, palette: String = getColorPalette(context)): Int =
        when (normalizeColorPalette(palette)) {
            PALETTE_MONET -> R.style.Theme_Launcher_Palette_Monet
            PALETTE_SAKURA -> R.style.Theme_Launcher_Palette_Sakura
            PALETTE_OCEAN -> R.style.Theme_Launcher_Palette_Ocean
            PALETTE_FOREST -> R.style.Theme_Launcher_Palette_Forest
            PALETTE_AMBER -> R.style.Theme_Launcher_Palette_Amber
            PALETTE_VIOLET -> R.style.Theme_Launcher_Palette_Violet
            else -> R.style.Theme_Launcher
        }

    // --- Language ---

    private fun normalizeLang(raw: String?): String = when (raw?.trim()?.lowercase(Locale.ROOT)) {
        LANG_ZH -> LANG_ZH
        LANG_JA -> LANG_JA
        LANG_EN -> LANG_EN
        else -> LANG_AUTO
    }

    fun getLanguageMode(context: Context): String {
        val cached = cachedLanguageMode
        if (cached != null && !isGameProcess()) return cached
        val f = File(appFilesDir(context), LANG_FILE_NAME)
        val stamp = fileStamp(f)
        if (cached != null && stamp == cachedLangStamp) return cached
        val resolved = try {
            if (f.isFile) normalizeLang(f.readText(Charsets.UTF_8)) else null
        } catch (_: Throwable) {
            null
        } ?: normalizeLang(prefs(context).getString(KEY_LANGUAGE, LANG_AUTO))
        cachedLanguageMode = resolved
        cachedLangStamp = fileStamp(f)
        return resolved
    }

    fun setLanguageMode(context: Context, lang: String) {
        val valid = normalizeLang(lang)
        cachedLanguageMode = valid
        prefs(context).edit().putString(KEY_LANGUAGE, valid).apply()
        val f = File(appFilesDir(context), LANG_FILE_NAME)
        try {
            writeFileAtomically(f, valid)
        } catch (_: Throwable) {
        }
        cachedLangStamp = fileStamp(f)
        Locale.setDefault(resolveLocaleForMode(valid))
    }

    fun systemLocale(): Locale =
        Resources.getSystem().configuration.locales.takeIf { !it.isEmpty }?.get(0)
            ?: initialSystemLocale

    private fun resolveLocaleForMode(mode: String): Locale = when (mode) {
        LANG_ZH -> Locale.SIMPLIFIED_CHINESE
        LANG_JA -> Locale.JAPANESE
        LANG_EN -> Locale.ENGLISH
        else -> systemLocale()
    }

    fun resolveLocale(context: Context): Locale =
        resolveLocaleForMode(getLanguageMode(context))

    fun effectiveLocale(context: Context): Locale = resolveLocale(context)

    private fun buildThemeOverrideConfiguration(base: Context): Configuration? {
        val mode = getThemeMode(base)
        val desiredNightBits = when (mode) {
            THEME_LIGHT -> Configuration.UI_MODE_NIGHT_NO
            THEME_DARK -> Configuration.UI_MODE_NIGHT_YES
            else -> systemNightBits()
        }
        val desiredLocale = resolveLocale(base)
        Locale.setDefault(desiredLocale)

        val currentCfg = base.resources.configuration
        val currentBits = currentCfg.uiMode and Configuration.UI_MODE_NIGHT_MASK
        val currentLocale = currentCfg.locales.takeIf { !it.isEmpty }?.get(0) ?: Locale.getDefault()

        val nightMatches = desiredNightBits == Configuration.UI_MODE_NIGHT_UNDEFINED || currentBits == desiredNightBits
        val localeMatches = currentLocale.language == desiredLocale.language &&
            (desiredLocale.country.isEmpty() || currentLocale.country == desiredLocale.country)
        val forceExplicitNightContext = mode != THEME_AUTO && desiredNightBits != Configuration.UI_MODE_NIGHT_UNDEFINED

        if (nightMatches && localeMatches && !forceExplicitNightContext) return null

        val overrideCfg = Configuration(currentCfg)
        if (!nightMatches || forceExplicitNightContext) {
            overrideCfg.uiMode = (overrideCfg.uiMode and Configuration.UI_MODE_NIGHT_MASK.inv()) or desiredNightBits
        }
        if (!localeMatches) {
            overrideCfg.setLocale(desiredLocale)
            overrideCfg.setLayoutDirection(desiredLocale)
        }
        return overrideCfg
    }

    fun wrapThemeContext(base: Context): Context {
        val overrideCfg = buildThemeOverrideConfiguration(base) ?: return base
        return base.createConfigurationContext(overrideCfg)
    }

    fun wrapDialogContext(base: Context, themeRes: Int = resolveThemeRes(base)): Context {
        val overrideCfg = buildThemeOverrideConfiguration(base)
        return ContextThemeWrapper(base, themeRes).apply {
            if (overrideCfg != null) {
                applyOverrideConfiguration(overrideCfg)
            }
        }
    }

    // --- Sorting, Favorites, Onboarding, Storage ---

    fun getGameSortMode(context: Context): GameSortMode =
        GameSortMode.fromKey(prefs(context).getString(KEY_GAME_SORT, null))

    fun setGameSortMode(context: Context, mode: GameSortMode) {
        prefs(context).edit().putString(KEY_GAME_SORT, mode.key).apply()
    }

    fun getFavoriteGameIds(context: Context): Set<String> {
        val raw = try {
            prefs(context).getStringSet(KEY_FAVORITE_GAME_IDS, null)
        } catch (_: ClassCastException) {
            null
        } ?: return emptySet()
        return raw.asSequence()
            .filter { it.isNotBlank() }
            .toSet()
    }

    fun isGameFavorite(context: Context, gameId: String): Boolean {
        if (gameId.isBlank()) return false
        return gameId in getFavoriteGameIds(context)
    }

    fun toggleFavoriteGame(context: Context, gameId: String): Boolean {
        if (gameId.isBlank()) return false
        val next = HashSet(getFavoriteGameIds(context))
        val nowFavorite = if (next.contains(gameId)) {
            next.remove(gameId)
            false
        } else {
            next.add(gameId)
            true
        }
        prefs(context).edit().putStringSet(KEY_FAVORITE_GAME_IDS, next).apply()
        return nowFavorite
    }

    fun isOnboardingComplete(context: Context): Boolean =
        prefs(context).getBoolean(KEY_ONBOARDING_COMPLETE, false)

    fun completeOnboarding(context: Context, onlineInstallEnabled: Boolean = false) {
        prefs(context).edit()
            .putBoolean(KEY_ONLINE_INSTALL, onlineInstallEnabled)
            .putBoolean(KEY_ONBOARDING_COMPLETE, true)
            .apply()
    }

    fun prefersPublicStorage(context: Context): Boolean {
        val cached = cachedPrefersPublicStorage
        if (cached != null && !isGameProcess()) return cached
        val f = File(appFilesDir(context), PUBLIC_STORAGE_FILE_NAME)
        val stamp = fileStamp(f)
        if (cached != null && stamp == cachedPublicStorageStamp) return cached
        val fromFile = try {
            if (f.isFile) f.readText(Charsets.UTF_8).trim() else null
        } catch (_: Throwable) {
            null
        }
        val resolved = when (fromFile) {
            "true" -> true
            "false" -> false
            else -> prefs(context).getBoolean(KEY_PUBLIC_STORAGE, true)
        }
        cachedPrefersPublicStorage = resolved
        cachedPublicStorageStamp = fileStamp(f)
        return resolved
    }

    fun setPublicStorage(context: Context, enabled: Boolean) {
        cachedPrefersPublicStorage = enabled
        val f = File(appFilesDir(context), PUBLIC_STORAGE_FILE_NAME)
        try {
            writeFileAtomically(f, enabled.toString())
        } catch (_: Throwable) {
        }
        cachedPublicStorageStamp = fileStamp(f)
        if (!isGameProcess()) {
            prefs(context).edit().putBoolean(KEY_PUBLIC_STORAGE, enabled).apply()
        }
    }

    /** Optional absolute path overriding the default shared-storage directory. */
    fun getPublicStorageDirectory(context: Context): String? {
        val cached = cachedPublicStorageDir
        val f = File(appFilesDir(context), PUBLIC_STORAGE_DIR_FILE_NAME)
        val stamp = fileStamp(f)
        if (cached != null && (!isGameProcess() || stamp == cachedPublicStorageDirStamp)) {
            return cached.takeIf { it != MISSING_PREF_SENTINEL }
        }
        val fromFile = try {
            if (f.isFile) f.readText(Charsets.UTF_8).trim() else null
        } catch (_: Throwable) {
            null
        }
        val raw = when {
            fromFile == null -> prefs(context).getString(KEY_PUBLIC_STORAGE_DIRECTORY, null)
            fromFile.isEmpty() -> null
            else -> fromFile
        }
        val resolved = raw?.trim()?.takeIf { it.isNotEmpty() && File(it).isAbsolute }
        cachedPublicStorageDir = resolved ?: MISSING_PREF_SENTINEL
        cachedPublicStorageDirStamp = stamp
        return resolved
    }

    /** Pass null (or the default path) to return to the default shared-storage directory. */
    fun setPublicStorageDirectory(context: Context, path: String?) {
        val clean = path?.trim()?.takeIf { it.isNotEmpty() && File(it).isAbsolute }
        val normalized = clean?.let { File(it).toPath().normalize() }
        val isDefault = normalized == AppStorage.defaultSharedStorageDirectory().toPath().normalize()
        val stored = if (clean == null || isDefault) null else normalized.toString()
        cachedPublicStorageDir = stored ?: MISSING_PREF_SENTINEL
        val f = File(appFilesDir(context), PUBLIC_STORAGE_DIR_FILE_NAME)
        try {
            writeFileAtomically(f, stored.orEmpty())
        } catch (_: Throwable) {
        }
        cachedPublicStorageDirStamp = fileStamp(f)
        if (!isGameProcess()) {
            val editor = prefs(context).edit()
            if (stored == null) editor.remove(KEY_PUBLIC_STORAGE_DIRECTORY)
            else editor.putString(KEY_PUBLIC_STORAGE_DIRECTORY, stored)
            editor.apply()
        }
    }

    // --- Online Download Settings & Catalog Cache ---

    fun isOnlineInstallEnabled(context: Context): Boolean =
        prefs(context).getBoolean(KEY_ONLINE_INSTALL, false)

    fun setOnlineInstallEnabled(context: Context, enabled: Boolean) {
        prefs(context).edit().putBoolean(KEY_ONLINE_INSTALL, enabled).apply()
    }

    fun isUpdateCheckEnabled(context: Context): Boolean =
        prefs(context).getBoolean(KEY_UPDATE_CHECK_ENABLED, true)

    fun setUpdateCheckEnabled(context: Context, enabled: Boolean) {
        prefs(context).edit().putBoolean(KEY_UPDATE_CHECK_ENABLED, enabled).apply()
    }

    fun normalizeDownloadConcurrency(raw: Int): Int =
        raw.coerceIn(MIN_DOWNLOAD_CONCURRENCY, MAX_DOWNLOAD_CONCURRENCY)

    fun getDownloadConcurrency(context: Context): Int =
        normalizeDownloadConcurrency(prefs(context).getInt(KEY_DOWNLOAD_CONCURRENCY, DEFAULT_DOWNLOAD_CONCURRENCY))

    fun setDownloadConcurrency(context: Context, concurrency: Int) {
        prefs(context).edit().putInt(KEY_DOWNLOAD_CONCURRENCY, normalizeDownloadConcurrency(concurrency)).apply()
    }

    fun getCachedBaseGameSize(context: Context, cdnBaseUrl: String): Long {
        val clean = cdnBaseUrl.trimEnd('/')
        val saved = prefs(context).getLong(KEY_BASE_SIZE_PREFIX + clean, -1L)
        if (saved > 0L) return saved
        val slug = clean.substringAfterLast('/')
        return OnlineInstaller.DEFAULT_ONLINE_GAMES[slug] ?: -1L
    }

    fun setCachedBaseGameSize(context: Context, cdnBaseUrl: String, totalBytes: Long) {
        if (totalBytes <= 0L) return
        val clean = cdnBaseUrl.trimEnd('/')
        prefs(context).edit().putLong(KEY_BASE_SIZE_PREFIX + clean, totalBytes).apply()
    }

    fun setCachedBaseGameSizes(context: Context, sizes: Map<String, Long>) {
        if (sizes.isEmpty()) return
        val editor = prefs(context).edit()
        var any = false
        for ((cdnBaseUrl, totalBytes) in sizes) {
            if (totalBytes <= 0L) continue
            val clean = cdnBaseUrl.trimEnd('/')
            editor.putLong(KEY_BASE_SIZE_PREFIX + clean, totalBytes)
            any = true
        }
        if (any) editor.apply()
    }

    fun getOnlineCatalogJson(context: Context): String? =
        prefs(context).getString(KEY_ONLINE_CATALOG_JSON, null)?.takeIf { it.isNotBlank() }

    fun getOnlineCatalogTimestamp(context: Context): Long =
        prefs(context).getLong(KEY_ONLINE_CATALOG_TS, 0L)

    fun setOnlineCatalogCache(context: Context, json: String, timestampMs: Long) {
        prefs(context).edit()
            .putString(KEY_ONLINE_CATALOG_JSON, json)
            .putLong(KEY_ONLINE_CATALOG_TS, timestampMs)
            .apply()
    }

    // --- Cross-process atomic file-backed settings ---

    private fun safePrefFileName(key: String): String {
        val safe = key.replace(SAFE_PREF_REGEX, "_")
        if (safe == key && safe.isNotEmpty() && safe != "." && safe != "..") return safe
        val crc = java.util.zip.CRC32()
        crc.update(key.toByteArray(Charsets.UTF_8))
        val suffix = String.format(Locale.ROOT, "%08x", crc.value)
        return "${safe.take(64)}_u$suffix"
    }

    private fun shouldUseGamePrefCache(key: String): Boolean {
        val isSpeedKey = key.startsWith(KEY_SPEED_MULT_PREFIX)
        return if (isGameProcess()) isSpeedKey else !isSpeedKey
    }

    private fun writeFileAtomically(target: File, value: String) {
        val dir = target.parentFile ?: return
        dir.mkdirs()
        val tmp = File(dir, ".${target.name}.${android.os.Process.myPid()}.${System.nanoTime()}.tmp")
        try {
            tmp.writeText(value, Charsets.UTF_8)
            if (!tmp.renameTo(target)) {
                target.writeText(value, Charsets.UTF_8)
            }
        } finally {
            if (tmp.exists()) tmp.delete()
        }
    }

    private fun writeGamePrefFile(context: Context, key: String, value: String) {
        try {
            val dir = File(context.applicationContext.filesDir, GAME_PREFS_DIR_NAME)
            writeFileAtomically(File(dir, safePrefFileName(key)), value)
            if (shouldUseGamePrefCache(key)) {
                gamePrefCache[key] = value.trim()
            } else {
                gamePrefCache.remove(key)
            }
        } catch (_: Throwable) {
            gamePrefCache.remove(key)
        }
    }

    private fun readGamePrefFile(context: Context, key: String): String? {
        val useCache = shouldUseGamePrefCache(key)
        if (useCache) {
            gamePrefCache[key]?.let { cached ->
                return if (cached == MISSING_PREF_SENTINEL) null else cached
            }
        }
        val resolved = try {
            val dir = File(context.applicationContext.filesDir, GAME_PREFS_DIR_NAME)
            val f = File(dir, safePrefFileName(key))
            if (f.isFile) f.readText(Charsets.UTF_8).trim() else null
        } catch (_: Throwable) {
            null
        }
        if (useCache) {
            gamePrefCache[key] = resolved ?: MISSING_PREF_SENTINEL
        }
        return resolved
    }

    private fun deleteGamePrefFile(context: Context, key: String) {
        try {
            val dir = File(context.applicationContext.filesDir, GAME_PREFS_DIR_NAME)
            val f = File(dir, safePrefFileName(key))
            if (f.isFile) f.delete()
            if (shouldUseGamePrefCache(key)) {
                gamePrefCache[key] = MISSING_PREF_SENTINEL
            } else {
                gamePrefCache.remove(key)
            }
        } catch (_: Throwable) {
            gamePrefCache.remove(key)
        }
    }

    fun hasPerGamePrefs(context: Context, gameId: String): Boolean {
        if (gameId.isBlank()) return false
        val p = prefs(context)
        val keys = arrayOf(
            KEY_GAME_ENCODING_PREFIX + gameId,
            KEY_GAME_ENGINE_PREFIX + gameId,
            KEY_SPEED_MULT_PREFIX + gameId
        )
        for (k in keys) {
            if (p.contains(k) || readGamePrefFile(context, k) != null) return true
        }
        return gameId in getFavoriteGameIds(context)
    }

    private fun writeGamePrefFileOrThrow(context: Context, key: String, value: String) {
        val dir = File(appFilesDir(context), GAME_PREFS_DIR_NAME)
        writeFileAtomically(File(dir, safePrefFileName(key)), value)
        if (shouldUseGamePrefCache(key)) {
            gamePrefCache[key] = value.trim()
        } else {
            gamePrefCache.remove(key)
        }
    }

    fun migratePerGamePrefs(context: Context, fromGameId: String, toGameId: String): Boolean {
        if (fromGameId.isBlank() || toGameId.isBlank() || fromGameId == toGameId) return true
        val p = prefs(context)

        val oldEncKey = KEY_GAME_ENCODING_PREFIX + fromGameId
        val newEncKey = KEY_GAME_ENCODING_PREFIX + toGameId
        val oldEngKey = KEY_GAME_ENGINE_PREFIX + fromGameId
        val newEngKey = KEY_GAME_ENGINE_PREFIX + toGameId
        val oldSpdKey = KEY_SPEED_MULT_PREFIX + fromGameId
        val newSpdKey = KEY_SPEED_MULT_PREFIX + toGameId

        val encVal = readGamePrefFile(context, oldEncKey) ?: p.getString(oldEncKey, null)
        val engVal = readGamePrefFile(context, oldEngKey) ?: p.getString(oldEngKey, null)
        val spdVal = readGamePrefFile(context, oldSpdKey)?.toIntOrNull()
            ?: if (p.contains(oldSpdKey)) p.getInt(oldSpdKey, DEFAULT_SPEED_MULT) else null
        val favs = getFavoriteGameIds(context)
        val hadFav = fromGameId in favs

        val writtenNewFiles = ArrayList<String>()
        val editor = p.edit()
        var prefsChanged = false

        try {
            if (encVal != null && readGamePrefFile(context, newEncKey) == null && !p.contains(newEncKey)) {
                val valid = normalizeEncoding(encVal)
                writeGamePrefFileOrThrow(context, newEncKey, valid)
                writtenNewFiles.add(newEncKey)
                editor.putString(newEncKey, valid)
                prefsChanged = true
            }
            if (engVal != null && readGamePrefFile(context, newEngKey) == null && !p.contains(newEngKey)) {
                val valid = normalizeEngineOverride(engVal)
                writeGamePrefFileOrThrow(context, newEngKey, valid)
                writtenNewFiles.add(newEngKey)
                editor.putString(newEngKey, valid)
                prefsChanged = true
            }
            if (spdVal != null && readGamePrefFile(context, newSpdKey) == null && !p.contains(newSpdKey)) {
                val clamped = clampSpeedMult(spdVal)
                writeGamePrefFileOrThrow(context, newSpdKey, clamped.toString())
                writtenNewFiles.add(newSpdKey)
                editor.putInt(newSpdKey, clamped)
                prefsChanged = true
            }
            if (p.contains(oldEncKey)) {
                editor.remove(oldEncKey)
                prefsChanged = true
            }
            if (p.contains(oldEngKey)) {
                editor.remove(oldEngKey)
                prefsChanged = true
            }
            if (p.contains(oldSpdKey)) {
                editor.remove(oldSpdKey)
                prefsChanged = true
            }
            if (hadFav) {
                val nextFavs = HashSet(favs)
                nextFavs.remove(fromGameId)
                nextFavs.add(toGameId)
                editor.putStringSet(KEY_FAVORITE_GAME_IDS, nextFavs)
                prefsChanged = true
            }
            if (prefsChanged && !isGameProcess()) {
                if (!editor.commit()) {
                    throw java.io.IOException("Failed to commit migrated SharedPreferences")
                }
            }
        } catch (_: Throwable) {
            for (k in writtenNewFiles) {
                deleteGamePrefFile(context, k)
            }
            return false
        }

        deleteGamePrefFile(context, oldEncKey)
        deleteGamePrefFile(context, oldEngKey)
        deleteGamePrefFile(context, oldSpdKey)
        return true
    }

    // --- Text Encoding (auto / cp936 / cp932 / utf8) ---

    fun normalizeEncoding(raw: String?): String = when (raw?.trim()?.lowercase(Locale.ROOT)) {
        ENCODING_CP936, "gbk", "936" -> ENCODING_CP936
        ENCODING_CP932, "sjis", "shift_jis", "932" -> ENCODING_CP932
        ENCODING_UTF8, "utf-8", "65001" -> ENCODING_UTF8
        else -> ENCODING_AUTO
    }

    fun getDefaultEncoding(context: Context): String {
        val fromFile = readGamePrefFile(context, KEY_DEFAULT_ENCODING)
        if (fromFile != null) return normalizeEncoding(fromFile)
        return normalizeEncoding(prefs(context).getString(KEY_DEFAULT_ENCODING, ENCODING_AUTO))
    }

    fun setDefaultEncoding(context: Context, encoding: String) {
        val valid = normalizeEncoding(encoding)
        writeGamePrefFile(context, KEY_DEFAULT_ENCODING, valid)
        prefs(context).edit().putString(KEY_DEFAULT_ENCODING, valid).apply()
    }

    fun getGameEncodingOverride(context: Context, gameId: String): String {
        val key = KEY_GAME_ENCODING_PREFIX + gameId
        val fromFile = readGamePrefFile(context, key)
        if (fromFile != null) return normalizeEncoding(fromFile)
        val fromPrefs = prefs(context).getString(key, null)
        return if (fromPrefs != null) normalizeEncoding(fromPrefs) else getDefaultEncoding(context)
    }

    fun setGameEncodingOverride(context: Context, gameId: String, encoding: String) {
        val valid = normalizeEncoding(encoding)
        val key = KEY_GAME_ENCODING_PREFIX + gameId
        writeGamePrefFile(context, key, valid)
        prefs(context).edit().putString(key, valid).apply()
    }

    // --- Per-Game Engine Override (auto / ai6win / ai5win) ---

    @Volatile
    private var engineOverrideMigrationV1Done = false
    private val engineOverrideMigrationV1Lock = Any()

    // One-time cleanup of stale overrides left over from pre-v1.1.11 catalog engine mistakes
    // (e.g., datsuijan3/kakyuusei2/hanatohebi/raimuiro_ryuukitan_x previously tagged AI6WIN,
    // and words_worth previously tagged AI5WIN). Runs once per install; user changes afterward stay intact.
    private val STALE_ENGINE_OVERRIDES_V1 = mapOf(
        "datsuijan3" to ENGINE_AI6WIN,
        "kakyuusei2" to ENGINE_AI6WIN,
        "hanatohebi" to ENGINE_AI6WIN,
        "raimuiro_ryuukitan_x" to ENGINE_AI6WIN,
        "words_worth" to ENGINE_AI5WIN
    )

    private fun migrateStaleEngineOverridesIfNeeded(context: Context) {
        if (engineOverrideMigrationV1Done) return
        synchronized(engineOverrideMigrationV1Lock) {
            if (engineOverrideMigrationV1Done) return
            val marker = File(appFilesDir(context), ENGINE_OVERRIDE_MIGRATION_V1_FILE_NAME)
            val p = prefs(context)
            if (marker.isFile || p.getBoolean(KEY_ENGINE_OVERRIDE_MIGRATION_V1, false)) {
                if (!marker.isFile) {
                    runCatching { writeFileAtomically(marker, "1") }
                }
                engineOverrideMigrationV1Done = true
                return
            }
            val editor = p.edit()
            for ((gameId, staleEngine) in STALE_ENGINE_OVERRIDES_V1) {
                val key = KEY_GAME_ENGINE_PREFIX + gameId
                val fromFile = readGamePrefFile(context, key)
                val fromPrefs = p.getString(key, null)
                val stored = normalizeEngineOverride(fromFile ?: fromPrefs)
                if (stored == staleEngine) {
                    deleteGamePrefFile(context, key)
                    editor.remove(key)
                }
            }
            editor.putBoolean(KEY_ENGINE_OVERRIDE_MIGRATION_V1, true).apply()
            runCatching { writeFileAtomically(marker, "1") }
            engineOverrideMigrationV1Done = true
        }
    }

    fun normalizeEngineOverride(raw: String?): String = when (raw?.trim()?.lowercase(Locale.ROOT)) {
        ENGINE_AI6WIN -> ENGINE_AI6WIN
        ENGINE_AI5WIN -> ENGINE_AI5WIN
        else -> ENGINE_AUTO
    }

    fun getGameEngineOverride(context: Context, gameId: String): String {
        migrateStaleEngineOverridesIfNeeded(context)
        val key = KEY_GAME_ENGINE_PREFIX + gameId
        val fromFile = readGamePrefFile(context, key)
        if (fromFile != null) return normalizeEngineOverride(fromFile)
        return normalizeEngineOverride(prefs(context).getString(key, ENGINE_AUTO))
    }

    fun setGameEngineOverride(context: Context, gameId: String, engineMode: String) {
        migrateStaleEngineOverridesIfNeeded(context)
        val valid = normalizeEngineOverride(engineMode)
        val key = KEY_GAME_ENGINE_PREFIX + gameId
        writeGamePrefFile(context, key, valid)
        prefs(context).edit().putString(key, valid).apply()
    }

    // --- In-Game Floating Menu & Speed ---

    fun isFloatingMenuEnabled(context: Context): Boolean {
        val cached = cachedFloatingMenu
        if (cached != null && !isGameProcess()) return cached
        val f = File(context.applicationContext.filesDir, FLOATING_MENU_FILE_NAME)
        val stamp = fileStamp(f)
        if (cached != null && stamp == cachedFloatingMenuStamp) return cached
        val fromRoot = try {
            if (f.isFile) f.readText(Charsets.UTF_8).trim() else null
        } catch (_: Throwable) {
            null
        }
        val resolved = when (fromRoot) {
            "true" -> true
            "false" -> false
            else -> when (readGamePrefFile(context, KEY_FLOATING_MENU)) {
                "true" -> true
                "false" -> false
                else -> prefs(context).getBoolean(KEY_FLOATING_MENU, true)
            }
        }
        cachedFloatingMenu = resolved
        cachedFloatingMenuStamp = fileStamp(f)
        return resolved
    }

    fun setFloatingMenuEnabled(context: Context, enabled: Boolean) {
        cachedFloatingMenu = enabled
        val str = enabled.toString()
        val f = File(context.applicationContext.filesDir, FLOATING_MENU_FILE_NAME)
        try {
            writeFileAtomically(f, str)
        } catch (_: Throwable) {
        }
        cachedFloatingMenuStamp = fileStamp(f)
        writeGamePrefFile(context, KEY_FLOATING_MENU, str)
        prefs(context).edit().putBoolean(KEY_FLOATING_MENU, enabled).apply()
    }

    fun clampSpeedMult(mult: Int): Int = mult.coerceIn(MIN_SPEED_MULT, MAX_SPEED_MULT)

    fun getGameSpeedMult(context: Context, gameId: String?): Int {
        val key = KEY_SPEED_MULT_PREFIX + (gameId?.ifBlank { "default" } ?: "default")
        val raw = readGamePrefFile(context, key)?.toIntOrNull()
            ?: prefs(context).getInt(key, DEFAULT_SPEED_MULT)
        return clampSpeedMult(raw)
    }

    fun setGameSpeedMult(context: Context, gameId: String?, mult: Int) {
        val key = KEY_SPEED_MULT_PREFIX + (gameId?.ifBlank { "default" } ?: "default")
        val clamped = clampSpeedMult(mult)
        // Always write to the cross-process atomic file; NEVER touch SharedPreferences from `:game`
        // so `:game`'s stale SharedPreferences snapshot can never overwrite main-process settings.
        writeGamePrefFile(context, key, clamped.toString())
        if (!isGameProcess()) {
            prefs(context).edit().putInt(key, clamped).apply()
        }
    }

    fun setRunningGameIdSync(context: Context, gameId: String?) {
        val clean = gameId?.trim().orEmpty()
        // Persist runningGameId strictly via atomic IPC file (never SharedPreferences) to avoid
        // `:game` clobbering main-process elfhub_settings.xml with stale snapshots.
        writeRunningGameFile(context, clean)
    }

    fun clearRunningGameIdSync(context: Context) {
        setRunningGameIdSync(context, null)
    }

    private fun writeRunningGameFile(context: Context, value: String) {
        try {
            val f = File(appFilesDir(context), RUNNING_GAME_FILE_NAME)
            writeFileAtomically(f, value)
        } catch (_: Throwable) {
        }
    }

    fun getRunningGameId(context: Context): String? {
        if (!ElfRuntimeUtils.isGameProcessRunning(context)) return null
        val f = File(appFilesDir(context), RUNNING_GAME_FILE_NAME)
        if (f.isFile) {
            return try {
                f.readText(Charsets.UTF_8).trim().takeIf { it.isNotBlank() }
            } catch (_: Throwable) {
                null
            }
        }
        return prefs(context).getString(KEY_RUNNING_GAME_ID, null)?.takeIf { it.isNotBlank() }
    }
}

open class ThemedActivity : Activity() {
    protected var recreatingForTheme: Boolean = false
    private var appliedThemeMode: Int = AppSettings.THEME_AUTO
    private var appliedNightBits: Int = Configuration.UI_MODE_NIGHT_UNDEFINED
    private var appliedColorPalette: String = AppSettings.PALETTE_INDIGO
    private var appliedCustomPaletteColor: Int = AppSettings.DEFAULT_CUSTOM_PALETTE_COLOR
    private var appliedLanguageMode: String = AppSettings.LANG_AUTO
    private var appliedEffectiveLang: String = ""
    private val highRefreshRate by lazy { HighRefreshRate.WindowController(this) }

    override fun attachBaseContext(newBase: Context) {
        super.attachBaseContext(AppSettings.wrapThemeContext(newBase))
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        ErrorReportKit.installUncaughtExceptionHandler(this)
        appliedThemeMode = AppSettings.getThemeMode(this)
        appliedNightBits = resources.configuration.uiMode and Configuration.UI_MODE_NIGHT_MASK
        appliedColorPalette = AppSettings.getColorPalette(this)
        appliedCustomPaletteColor = AppSettings.getCustomPaletteColor(this)
        appliedLanguageMode = AppSettings.getLanguageMode(this)
        appliedEffectiveLang = AppSettings.resolveLocale(this).toLanguageTag()
        setTheme(AppSettings.resolveThemeRes(this, appliedColorPalette))
        super.onCreate(savedInstanceState)
        highRefreshRate.apply()
        try {
            val info = packageManager.getActivityInfo(componentName, 0)
            if (info.labelRes != 0) {
                title = getString(info.labelRes)
            }
        } catch (_: Throwable) {
        }
    }

    override fun onPostCreate(savedInstanceState: Bundle?) {
        super.onPostCreate(savedInstanceState)
        CustomPalette.applyToActivity(this)
        ThemeTransition.attachIfPending(this)
    }

    override fun onStart() {
        super.onStart()
        highRefreshRate.startListening()
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        highRefreshRate.apply()
        if (isFinishing || isDestroyed || ThemeTransition.hasPendingFor(this)) return
        val currentMode = AppSettings.getThemeMode(this)
        val expectedBits = AppSettings.effectiveNightBits(currentMode)
        val actualBits = resources.configuration.uiMode and Configuration.UI_MODE_NIGHT_MASK
        val newNightBits = newConfig.uiMode and Configuration.UI_MODE_NIGHT_MASK
        val needsRecreate = if (currentMode == AppSettings.THEME_AUTO) {
            newNightBits != Configuration.UI_MODE_NIGHT_UNDEFINED &&
                (newNightBits != appliedNightBits || actualBits != newNightBits)
        } else {
            expectedBits != Configuration.UI_MODE_NIGHT_UNDEFINED && actualBits != expectedBits
        }
        if (needsRecreate) {
            ThemeTransition.recreateAnimated(this, anchorView = null, circularReveal = false)
        }
    }

    protected fun syncAppliedThemeMode(mode: Int) {
        appliedThemeMode = mode
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
        ErrorReportKit.handleActivityResult(this, requestCode, resultCode, data)
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) {
            highRefreshRate.apply()
        }
    }

    override fun onResume() {
        super.onResume()
        highRefreshRate.apply()
        recreatingForTheme = false
        val currentMode = AppSettings.getThemeMode(this)
        val expectedBits = AppSettings.effectiveNightBits(currentMode)
        val actualBits = resources.configuration.uiMode and Configuration.UI_MODE_NIGHT_MASK
        val currentPalette = AppSettings.getColorPalette(this)
        val currentCustomColor = AppSettings.getCustomPaletteColor(this)
        val currentLangMode = AppSettings.getLanguageMode(this)
        val currentEffectiveLang = AppSettings.resolveLocale(this).toLanguageTag()

        if (currentMode != appliedThemeMode ||
            (expectedBits != Configuration.UI_MODE_NIGHT_UNDEFINED &&
                (expectedBits != appliedNightBits || actualBits != expectedBits)) ||
            currentPalette != appliedColorPalette ||
            (currentPalette == AppSettings.PALETTE_CUSTOM && currentCustomColor != appliedCustomPaletteColor) ||
            currentLangMode != appliedLanguageMode ||
            currentEffectiveLang != appliedEffectiveLang
        ) {
            recreatingForTheme = true
            ThemeTransition.recreateAnimated(this, anchorView = null, circularReveal = false)
        }
    }

    override fun onPause() {
        ErrorReportKit.cancelPendingCrashCheck()
        super.onPause()
    }

    override fun onStop() {
        highRefreshRate.stopListening()
        super.onStop()
    }

    override fun onDestroy() {
        highRefreshRate.stopListening()
        ThemeTransition.cleanup(this)
        ErrorReportKit.cancelPendingCrashCheck()
        ErrorReportKit.dismissActiveDialogIfOwnedBy(this)
        super.onDestroy()
    }
}

sealed class StorageMigrationState {
    object Idle : StorageMigrationState()
    object Migrating : StorageMigrationState()
    data class Completed(val movedCount: Int, val targetPath: String) : StorageMigrationState()
}

object AppStorage {
    private val MIGRATE_SUBDIRS = listOf("games", "saves", "save_backups", "fonts", "screenshots")
    private const val MIGRATE_COPY_BUF_BYTES = 256 * 1024
    private const val MIGRATE_SPACE_MARGIN_BYTES = 32L * 1024L * 1024L
    private const val MIGRATE_PARALLEL_FILE_MAX_BYTES = 4L * 1024L * 1024L
    private const val MIGRATE_PARALLEL_THREADS = 4
    private val migrationLock = AtomicBoolean(false)
    private val cacheClearLock = AtomicBoolean(false)
    private val migrationExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "ElfHubStorageMigration").apply { isDaemon = true }
    }
    private val trashExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "ElfHubTrash").apply { isDaemon = true }
    }
    private val sweptTrashRoots = java.util.Collections.synchronizedSet(HashSet<String>())
    private val migrationMainHandler = Handler(Looper.getMainLooper())
    private val migrationListeners = CopyOnWriteArraySet<(StorageMigrationState) -> Unit>()

    @Volatile
    var migrationState: StorageMigrationState = StorageMigrationState.Idle
        private set

    fun isMigrationInProgress(): Boolean =
        migrationLock.get() || migrationState is StorageMigrationState.Migrating

    fun isClearingCache(): Boolean = cacheClearLock.get()

    fun tryBeginCacheClear(): Boolean = cacheClearLock.compareAndSet(false, true)

    fun endCacheClear() {
        cacheClearLock.set(false)
    }

    fun notifyCacheClearInProgress(context: Context) {
        val lctx = AppSettings.wrapThemeContext(context)
        Toast.makeText(
            lctx,
            GamepadBridge.tr(
                lctx,
                "正在清理缓存，请等待清理完成后再操作",
                "キャッシュを消去中です。完了してから操作してください",
                "Clearing cache. Please wait until it finishes."
            ),
            Toast.LENGTH_SHORT
        ).show()
    }

    fun addMigrationListener(listener: (StorageMigrationState) -> Unit) {
        migrationListeners.add(listener)
    }

    fun removeMigrationListener(listener: (StorageMigrationState) -> Unit) {
        migrationListeners.remove(listener)
    }

    fun consumeCompletedMigrationState() {
        if (migrationState is StorageMigrationState.Completed) {
            publishMigrationState(StorageMigrationState.Idle)
        }
    }

    private fun publishMigrationState(next: StorageMigrationState) {
        migrationState = next
        migrationMainHandler.post {
            for (l in migrationListeners) {
                runCatching { l(next) }
            }
        }
    }

    fun notifyMigrationInProgress(context: Context) {
        val lctx = AppSettings.wrapThemeContext(context)
        Toast.makeText(
            lctx,
            GamepadBridge.tr(
                lctx,
                "正在迁移存储目录，请等待迁移完成后再操作",
                "ストレージを移行中です。完了してから操作してください",
                "Storage migration is in progress. Please wait until it finishes."
            ),
            Toast.LENGTH_SHORT
        ).show()
    }

    fun bindMigrationDialog(
        activity: Activity,
        existing: Dialog?,
        state: StorageMigrationState
    ): Dialog? {
        if (state is StorageMigrationState.Migrating) {
            if (existing?.isShowing == true) return existing
            if (activity.isFinishing || activity.isDestroyed) return null
            return InstallManager.showIndefiniteDialog(
                activity,
                activity.getString(R.string.storage_location),
                GamepadBridge.tr(
                    activity,
                    "正在将游戏与存档迁移至公共目录 ElfHub…",
                    "ゲームとセーブデータを共有フォルダ ElfHub へ移行中…",
                    "Migrating games and saves to ElfHub shared folder..."
                ),
                UiKit.primaryColor(activity)
            )
        }
        if (existing != null) {
            try { if (existing.isShowing) existing.dismiss() } catch (_: Throwable) {}
        }
        return null
    }

    /**
     * Checks whether app-private files need migration to public storage and, if so, runs the
     * migration on a singleton background worker whose state can be observed and re-attached
     * across Activity recreations.
     */
    fun startMigrationIfNeeded(context: Context, markSeenIfNoMigration: Boolean = false): Boolean {
        if (isMigrationInProgress() ||
            isClearingCache() ||
            InstallManager.isInstalling() ||
            ElfRuntimeUtils.isGameProcessRunning(context)
        ) {
            return false
        }
        if (!AppSettings.prefersPublicStorage(context) || !hasPermission(context)) return false
        if (!migrationLock.compareAndSet(false, true)) return false
        if (isClearingCache()) {
            migrationLock.set(false)
            return false
        }
        val appCtx = context.applicationContext
        try {
            migrationExecutor.execute {
                var startedMigration = false
                var publishedTerminal = false
                try {
                    val shouldMigrate = try {
                        if (isClearingCache() ||
                            InstallManager.isInstalling() ||
                            ElfRuntimeUtils.isGameProcessRunning(appCtx) ||
                            publicRoot(appCtx) == null
                        ) {
                            false
                        } else {
                            ensurePublicDirectories(appCtx)
                            val hasData = hasPrivateDataToMigrate(appCtx)
                            if (!hasData && markSeenIfNoMigration) {
                                ErrorReportKit.markExistingCrashesSeen(appCtx)
                            }
                            hasData
                        }
                    } catch (_: Throwable) {
                        false
                    }
                    if (!shouldMigrate) return@execute
                    if (isClearingCache() || InstallManager.isInstalling() || ElfRuntimeUtils.isGameProcessRunning(appCtx)) {
                        return@execute
                    }
                    startedMigration = true
                    publishMigrationState(StorageMigrationState.Migrating)
                    val moved = migratePrivateToPublic(appCtx)
                    ErrorReportKit.markExistingCrashesSeen(appCtx)
                    val targetPath = sharedStorageDirectory(appCtx).absolutePath
                    publishMigrationState(StorageMigrationState.Completed(moved, targetPath))
                    publishedTerminal = true
                } catch (_: Throwable) {
                    // Terminal Idle fallback handled in finally while still holding migrationLock.
                } finally {
                    if (startedMigration && !publishedTerminal) {
                        publishMigrationState(StorageMigrationState.Idle)
                    }
                    migrationLock.set(false)
                }
            }
            return true
        } catch (_: RejectedExecutionException) {
            migrationLock.set(false)
            return false
        }
    }

    fun tryAcquireMigrationLock(): Boolean = migrationLock.compareAndSet(false, true)

    fun releaseMigrationLock() {
        migrationLock.set(false)
    }

    fun submitMigrationTask(task: Runnable) {
        migrationExecutor.execute(task)
    }

    fun hasPermission(context: Context): Boolean {
        return runCatching {
            if (Build.VERSION.SDK_INT >= 30) {
                Environment.isExternalStorageManager()
            } else {
                context.checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) ==
                    PackageManager.PERMISSION_GRANTED
            }
        }.getOrDefault(false)
    }

    fun defaultSharedStorageDirectory(): File = File(Environment.getExternalStorageDirectory(), "ElfHub")

    fun sharedStorageDirectory(): File = defaultSharedStorageDirectory()

    fun sharedStorageDirectory(context: Context): File =
        AppSettings.getPublicStorageDirectory(context)?.let(::File) ?: defaultSharedStorageDirectory()

    fun sharedStoragePath(): String = defaultSharedStorageDirectory().absolutePath

    fun sharedStoragePath(context: Context): String = sharedStorageDirectory(context).absolutePath

    fun isUsingDefaultSharedStorageDirectory(context: Context): Boolean =
        sharedStorageDirectory(context).toPath().toAbsolutePath().normalize() ==
            defaultSharedStorageDirectory().toPath().toAbsolutePath().normalize()

    internal fun resolveCanonicalOrNormalizedPath(file: File): Path {
        val normalized = file.toPath().toAbsolutePath().normalize()
        val suffix = ArrayList<String>()
        var cursor: Path? = normalized
        while (cursor != null && !Files.exists(cursor)) {
            val name = cursor.fileName?.toString() ?: break
            suffix.add(name)
            cursor = cursor.parent
        }
        var base = if (cursor != null) {
            runCatching { cursor.toRealPath() }.getOrElse { cursor }
        } else {
            normalized
        }
        for (i in suffix.indices.reversed()) {
            base = base.resolve(suffix[i])
        }
        return base.normalize()
    }

    internal fun isSharedStorageMounted(root: File): Boolean {
        val state = runCatching { Environment.getExternalStorageState(root) }.getOrNull()
        if (state == Environment.MEDIA_MOUNTED) return true
        if (state != null && state != Environment.MEDIA_UNKNOWN) return false
        val rootPath = resolveCanonicalOrNormalizedPath(root)
        val primaryPath = resolveCanonicalOrNormalizedPath(Environment.getExternalStorageDirectory())
        val underPrimary = rootPath == primaryPath || rootPath.startsWith(primaryPath)
        return underPrimary && Environment.getExternalStorageState() == Environment.MEDIA_MOUNTED
    }

    fun privateRootPath(context: Context): String =
        (context.getExternalFilesDir(null) ?: context.filesDir).absolutePath

    fun privateGamesPath(context: Context): String =
        File(context.getExternalFilesDir(null) ?: context.filesDir, "games").absolutePath

    fun privateSavesPath(context: Context): String =
        File(context.getExternalFilesDir(null) ?: context.filesDir, "saves").absolutePath

    fun activeDisplayPath(context: Context): String =
        publicRoot(context)?.absolutePath ?: privateRootPath(context)

    fun publicRoot(context: Context): File? {
        if (!AppSettings.prefersPublicStorage(context) || !hasPermission(context)) return null
        val dir = sharedStorageDirectory(context)
        if (!isSharedStorageMounted(dir)) return null
        return if ((dir.isDirectory || dir.mkdirs()) && dir.canWrite()) dir else null
    }

    private val ensuredNoMediaPaths = java.util.Collections.synchronizedSet(HashSet<String>())

    private fun isEphemeralNoMediaPath(dir: File): Boolean {
        var cur: File? = dir
        while (cur != null) {
            val n = cur.name
            if (n.startsWith(".staging_") || n.startsWith(".import_") || n.startsWith(".trash_")) {
                return true
            }
            cur = cur.parentFile
        }
        return false
    }

    /**
     * Places an empty `.nomedia` marker inside game/save/font directories on shared storage so
     * Android's MediaProvider skips MediaScanner/audio indexing (critical for games like YU-NO
     * with 30,000+ loose `.ogg` voice files) and keeps game voices out of music apps.
     */
    fun ensureNoMedia(dir: File) {
        val path = dir.absolutePath
        val ephemeral = isEphemeralNoMediaPath(dir)
        if (!ephemeral && path in ensuredNoMediaPaths) return
        val ok = runCatching {
            if (dir.isDirectory || dir.mkdirs()) {
                val marker = File(dir, ".nomedia")
                marker.isFile || marker.createNewFile() || marker.isFile
            } else {
                false
            }
        }.getOrDefault(false)
        if (ok && !ephemeral) {
            ensuredNoMediaPaths.add(path)
        }
    }

    fun trashDirectoryAsync(dir: File): Boolean {
        if (!dir.exists()) return true
        val parent = dir.parentFile
        if (parent != null) {
            val trashed = File(parent, ".trash_${System.nanoTime()}_${dir.name}")
            if (dir.renameTo(trashed)) {
                try {
                    trashExecutor.execute {
                        runCatching { ArchiveExtractor.deleteDirectoryFast(trashed) }
                    }
                } catch (_: RejectedExecutionException) {
                    return ArchiveExtractor.deleteDirectoryFast(trashed)
                }
                return true
            }
        }
        return ArchiveExtractor.deleteDirectoryFast(dir)
    }

    fun sweepOrphanTrash(dir: File) {
        try {
            trashExecutor.execute {
                runCatching {
                    if (!dir.isDirectory) return@runCatching
                    dir.listFiles()?.forEach { child ->
                        if (child.name.startsWith(".trash_")) {
                            ArchiveExtractor.deleteDirectoryFast(child)
                        }
                    }
                }
            }
        } catch (_: RejectedExecutionException) {
        }
    }

    fun ensurePublicDirectories(context: Context): File? {
        val root = publicRoot(context) ?: return null
        for (sub in MIGRATE_SUBDIRS) {
            val subDir = File(root, sub).apply { mkdirs() }
            if (sub != "screenshots") {
                ensureNoMedia(subDir)
            }
        }
        return root
    }

    fun privateRoot(context: Context): File {
        val base = context.getExternalFilesDir(null) ?: context.filesDir
        base.mkdirs()
        return base
    }

    fun rootDir(context: Context): File = publicRoot(context) ?: privateRoot(context)

    fun gameRoots(context: Context): List<File> {
        val roots = LinkedHashSet<File>()
        publicRoot(context)?.let { roots.add(File(it, "games")) }
        roots.add(File(privateRoot(context), "games"))
        return roots.toList()
    }

    fun saveRoots(context: Context): List<File> {
        val roots = LinkedHashSet<File>()
        publicRoot(context)?.let { roots.add(File(it, "saves")) }
        roots.add(File(privateRoot(context), "saves"))
        return roots.toList()
    }

    fun gamesDir(context: Context): File = File(rootDir(context), "games").apply {
        mkdirs()
        ensureNoMedia(this)
        if (!AppSettings.isGameProcess() && sweptTrashRoots.add(absolutePath)) {
            sweepOrphanTrash(this)
        }
    }
    fun savesRootDir(context: Context): File = File(rootDir(context), "saves").apply {
        mkdirs()
        ensureNoMedia(this)
    }
    fun gameSaveDirPath(context: Context, gameId: String): File = File(File(rootDir(context), "saves"), gameId)
    fun gameSaveDir(context: Context, gameId: String): File = File(savesRootDir(context), gameId).apply { mkdirs() }
    fun backupDir(context: Context, gameId: String): File = File(File(rootDir(context), "save_backups"), gameId)
    fun screenshotsDir(context: Context): File = File(rootDir(context), "screenshots").apply { mkdirs() }
    fun cacheDir(context: Context): File = File(context.cacheDir, "elfhub_tmp").apply { mkdirs() }
    fun iconCacheDir(context: Context): File = File(context.cacheDir, "game_icons").apply { mkdirs() }
    fun fontsDir(context: Context): File = File(rootDir(context), "fonts").apply { mkdirs() }

    private fun isMigratableEntry(f: File): Boolean {
        val n = f.name
        if (n == ".nomedia" || n.startsWith(".staging_") || n.startsWith(".import_") ||
            n.startsWith(".migrating_") || n.startsWith(".trash_") || n.endsWith(".tmp")
        ) {
            return false
        }
        return if (f.isDirectory) f.listFiles()?.any { it.name != ".nomedia" } == true else f.isFile
    }

    fun hasPrivateDataToMigrate(context: Context): Boolean {
        val pub = publicRoot(context) ?: return false
        val priv = privateRoot(context)
        if (pub.canonicalPath == priv.canonicalPath) return false
        for (sub in MIGRATE_SUBDIRS) {
            val src = File(priv, sub)
            if (!src.isDirectory) continue
            val entries = src.listFiles()?.filter { isMigratableEntry(it) }.orEmpty()
            if (entries.isNotEmpty()) return true
        }
        return false
    }

    fun migratePrivateToPublic(context: Context): Int {
        val pub = ensurePublicDirectories(context) ?: return 0
        val priv = privateRoot(context)
        if (pub.canonicalPath == priv.canonicalPath) return 0
        var movedCount = 0
        for (sub in MIGRATE_SUBDIRS) {
            val srcSub = File(priv, sub)
            if (!srcSub.isDirectory) continue
            val dstSub = File(pub, sub).apply { mkdirs() }
            val children = srcSub.listFiles()?.filter { isMigratableEntry(it) }.orEmpty()
            for (child in children) {
                val target = File(dstSub, child.name)
                if (moveEntrySafely(child, target)) {
                    movedCount++
                }
            }
        }
        return movedCount
    }

    private fun filesHaveIdenticalBytes(a: File, b: File): Boolean {
        if (!a.isFile || !b.isFile) return false
        if (a.length() != b.length()) return false
        return try {
            val bufA = ByteArray(64 * 1024)
            val bufB = ByteArray(64 * 1024)
            a.inputStream().use { inA ->
                b.inputStream().use { inB ->
                    var identical = true
                    while (true) {
                        val nA = inA.read(bufA)
                        if (nA < 0) {
                            identical = inB.read() < 0
                            break
                        }
                        var off = 0
                        while (off < nA) {
                            val nB = inB.read(bufB, off, nA - off)
                            if (nB < 0) {
                                identical = false
                                break
                            }
                            off += nB
                        }
                        if (!identical) break
                        for (i in 0 until nA) {
                            if (bufA[i] != bufB[i]) {
                                identical = false
                                break
                            }
                        }
                        if (!identical) break
                    }
                    identical
                }
            }
        } catch (_: Throwable) {
            false
        }
    }

    private fun hasSpaceForCopy(targetDir: File, requiredFileBytes: Long): Boolean {
        val checkDir = if (targetDir.exists()) targetDir else (targetDir.parentFile ?: targetDir)
        val needed = ArchiveExtractor.saturatingAddBytes(
            requiredFileBytes.coerceAtLeast(0L),
            MIGRATE_SPACE_MARGIN_BYTES
        )
        val avail = try {
            StatFs(checkDir.absolutePath).availableBytes
        } catch (_: Throwable) {
            Long.MAX_VALUE
        }
        return avail >= needed
    }

    private fun copyFileAtomically(
        src: File,
        dst: File,
        buf: ByteArray = ByteArray(MIGRATE_COPY_BUF_BYTES)
    ): Boolean {
        val parent = dst.parentFile ?: return false
        parent.mkdirs()
        val tmp = File(parent, ".migrating_${dst.name}_${Thread.currentThread().id}_${System.nanoTime()}.tmp")
        val srcLen = src.length()
        val srcMtime = src.lastModified()
        var renamed = false
        return try {
            var copied = 0L
            FileInputStream(src).use { input ->
                FileOutputStream(tmp).use { output ->
                    while (true) {
                        val n = input.read(buf)
                        if (n < 0) break
                        if (n > 0) {
                            output.write(buf, 0, n)
                            copied += n
                        }
                    }
                }
            }
            if (copied != srcLen || tmp.length() != srcLen) {
                tmp.delete()
                return false
            }
            if (srcMtime > 0L) {
                runCatching { tmp.setLastModified(srcMtime) }
            }
            renamed = tmp.renameTo(dst)
            if (!renamed) {
                tmp.delete()
            }
            renamed
        } catch (_: Throwable) {
            if (!renamed) runCatching { tmp.delete() }
            false
        }
    }

    private fun uniqueConflictTarget(dst: File, srcMtime: Long): File {
        val parent = dst.parentFile ?: File(".")
        val first = File(parent, "${dst.name}.bak")
        if (!first.exists()) return first
        val stamped = File(parent, "${dst.name}.bak.$srcMtime")
        if (!stamped.exists()) return stamped
        for (i in 1..999) {
            val cand = File(parent, "${dst.name}.bak.${srcMtime}_$i")
            if (!cand.exists()) return cand
        }
        return File(parent, "${dst.name}.bak.${System.nanoTime()}")
    }

    private fun moveSingleFileSafely(
        src: File,
        dst: File,
        srcLen: Long,
        buf: ByteArray,
        tryRenameFirst: Boolean,
        spacePrechecked: Boolean
    ): Boolean {
        if (dst.exists()) {
            if (!dst.isFile) return false
            if (runCatching { src.canonicalFile == dst.canonicalFile }.getOrDefault(false)) {
                return true
            }
            // Only delete src when content is verified byte-for-byte identical (save slots have fixed size).
            if (filesHaveIdenticalBytes(src, dst)) {
                src.delete()
                return true
            }
            val dstParent = dst.parentFile ?: dst
            // Content differs: never silently destroy newer progress or conflicting user files.
            if (src.lastModified() > dst.lastModified()) {
                val dstLen = dst.length().coerceAtLeast(0L)
                if (!hasSpaceForCopy(dstParent, ArchiveExtractor.saturatingAddBytes(dstLen, srcLen))) {
                    return false
                }
                val bak = uniqueConflictTarget(dst, dst.lastModified())
                if (!copyFileAtomically(dst, bak, buf)) {
                    return false
                }
                return if (copyFileAtomically(src, dst, buf)) {
                    src.delete()
                    true
                } else {
                    false
                }
            } else {
                val conflictTarget = uniqueConflictTarget(dst, src.lastModified())
                if (tryRenameFirst && src.renameTo(conflictTarget)) return true
                if (!spacePrechecked && !hasSpaceForCopy(dstParent, srcLen)) {
                    return false
                }
                return if (copyFileAtomically(src, conflictTarget, buf)) {
                    src.delete()
                    true
                } else {
                    false
                }
            }
        }
        val dstParent = dst.parentFile
        dstParent?.mkdirs()
        if (tryRenameFirst && src.renameTo(dst)) return true
        if (!spacePrechecked && !hasSpaceForCopy(dstParent ?: dst, srcLen)) {
            return false
        }
        return if (copyFileAtomically(src, dst, buf)) {
            src.delete()
            true
        } else {
            false
        }
    }

    internal fun moveDirectorySafely(src: File, dst: File): Boolean = moveEntrySafely(src, dst)

    private fun moveEntrySafely(src: File, dst: File): Boolean {
        if (!src.exists()) return false
        if (src.isDirectory) {
            val dstExistedBefore = dst.exists()
            if (!dstExistedBefore && src.renameTo(dst)) return true
            if (!dst.isDirectory && !dst.mkdirs() && !dst.isDirectory) return false

            var crossMount = !dstExistedBefore
            val filesToMove = ArrayList<Triple<File, File, Long>>()
            val dirsPostOrder = ArrayList<File>()
            var allWalkOk = true
            var largestFileBytes = 0L

            fun collectDir(curSrc: File, curDst: File) {
                val children = curSrc.listFiles()
                if (children == null) {
                    allWalkOk = false
                    return
                }
                for (child in children) {
                    val dstChild = File(curDst, child.name)
                    if (child.isDirectory) {
                        if (dstChild.exists() && !dstChild.isDirectory) {
                            allWalkOk = false
                            continue
                        }
                        if (!crossMount && !dstChild.exists()) {
                            if (child.renameTo(dstChild)) continue
                            crossMount = true
                        }
                        if (!dstChild.isDirectory && !dstChild.mkdirs() && !dstChild.isDirectory) {
                            allWalkOk = false
                            continue
                        }
                        collectDir(child, dstChild)
                        dirsPostOrder.add(child)
                    } else if (child.isFile) {
                        val sz = child.length().coerceAtLeast(0L)
                        if (sz > largestFileBytes) largestFileBytes = sz
                        filesToMove.add(Triple(child, dstChild, sz))
                    } else {
                        allWalkOk = false
                    }
                }
            }
            collectDir(src, dst)

            // If dst existed before and there were no subdirectories, probe one missing-target file to detect EXDEV.
            var probedIdx = -1
            if (!crossMount && filesToMove.isNotEmpty()) {
                for (i in filesToMove.indices) {
                    val (s, d, _) = filesToMove[i]
                    if (!d.exists()) {
                        d.parentFile?.mkdirs()
                        if (s.renameTo(d)) {
                            probedIdx = i
                        } else {
                            crossMount = true
                        }
                        break
                    }
                }
            }

            if (crossMount && filesToMove.isNotEmpty() && !hasSpaceForCopy(dst, largestFileBytes)) {
                return false
            }

            val allOk = AtomicBoolean(allWalkOk)
            val parallelBatch = ArrayList<Triple<File, File, Long>>()
            val sequentialBatch = ArrayList<Triple<File, File, Long>>()
            if (crossMount && filesToMove.size >= 8) {
                val lowerCounts = HashMap<String, Int>(filesToMove.size)
                for (i in filesToMove.indices) {
                    if (i == probedIdx) continue
                    val low = filesToMove[i].second.path.lowercase(Locale.ROOT)
                    lowerCounts[low] = (lowerCounts[low] ?: 0) + 1
                }
                for (i in filesToMove.indices) {
                    if (i == probedIdx) continue
                    val item = filesToMove[i]
                    val low = item.second.path.lowercase(Locale.ROOT)
                    if (item.third <= MIGRATE_PARALLEL_FILE_MAX_BYTES && (lowerCounts[low] ?: 0) == 1) {
                        parallelBatch.add(item)
                    } else {
                        sequentialBatch.add(item)
                    }
                }
            } else {
                for (i in filesToMove.indices) {
                    if (i != probedIdx) sequentialBatch.add(filesToMove[i])
                }
            }

            if (parallelBatch.size >= 8) {
                val workerCount = minOf(MIGRATE_PARALLEL_THREADS, parallelBatch.size)
                val nextIdx = AtomicInteger(0)
                val pool = Executors.newFixedThreadPool(workerCount) { r ->
                    Thread(r, "ElfHubMigrateWorker").apply { isDaemon = true }
                }
                try {
                    val futures = ArrayList<Future<*>>(workerCount)
                    for (w in 0 until workerCount) {
                        futures.add(pool.submit {
                            val buf = ByteArray(MIGRATE_COPY_BUF_BYTES)
                            while (true) {
                                val idx = nextIdx.getAndIncrement()
                                if (idx >= parallelBatch.size) break
                                val (s, d, sz) = parallelBatch[idx]
                                if (!moveSingleFileSafely(s, d, sz, buf, tryRenameFirst = false, spacePrechecked = true)) {
                                    allOk.set(false)
                                }
                            }
                        })
                    }
                    for (f in futures) {
                        try {
                            f.get()
                        } catch (_: Throwable) {
                            allOk.set(false)
                        }
                    }
                } finally {
                    pool.shutdown()
                    runCatching { pool.awaitTermination(30L, TimeUnit.SECONDS) }
                }
            } else if (parallelBatch.isNotEmpty()) {
                sequentialBatch.addAll(0, parallelBatch)
            }

            if (sequentialBatch.isNotEmpty()) {
                val buf = ByteArray(MIGRATE_COPY_BUF_BYTES)
                for ((s, d, sz) in sequentialBatch) {
                    if (!moveSingleFileSafely(s, d, sz, buf, tryRenameFirst = !crossMount, spacePrechecked = crossMount)) {
                        allOk.set(false)
                    }
                }
            }

            val ok = allOk.get()
            if (ok) {
                for (d in dirsPostOrder) {
                    d.delete()
                }
                src.delete()
            }
            return ok
        }
        val buf = ByteArray(MIGRATE_COPY_BUF_BYTES)
        return moveSingleFileSafely(
            src = src,
            dst = dst,
            srcLen = src.length().coerceAtLeast(0L),
            buf = buf,
            tryRenameFirst = true,
            spacePrechecked = false
        )
    }
}
