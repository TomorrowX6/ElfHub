package io.github.elfhub

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import org.json.JSONArray
import java.io.ByteArrayOutputStream
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.util.Locale

/**
 * Developer & human-contributor metadata for [AboutActivity], with strict bot filtering,
 * local disk caching, and optional asynchronous refresh from the GitHub Contributors API.
 */
object AboutContributors {
    private const val CONTRIBUTORS_API_URL =
        "https://api.github.com/repos/TomorrowX6/ElfHub/contributors?per_page=100"
    private const val CACHE_FILE_NAME = "about_contributors.json"
    private const val AVATAR_CACHE_DIR = "about_avatars"
    private const val CONTRIBUTORS_TTL_MS = 6L * 60L * 60L * 1000L
    private const val AVATAR_TTL_MS = 24L * 60L * 60L * 1000L
    private const val MAX_AVATAR_BYTES = 512 * 1024

    data class Profile(
        val login: String,
        val displayName: String,
        val profileUrl: String,
        val avatarUrl: String,
        val contributions: Int = 0
    )

    val DEVELOPER = Profile(
        login = "TomorrowX6",
        displayName = "AzusaMoe",
        profileUrl = "https://github.com/TomorrowX6",
        avatarUrl = "https://avatars.githubusercontent.com/u/61819285?v=4&s=128"
    )

    val BUILTIN_CONTRIBUTORS: List<Profile> = listOf(
        Profile(
            login = "Plastic-time",
            displayName = "RRFZ",
            profileUrl = "https://github.com/Plastic-time",
            avatarUrl = "https://avatars.githubusercontent.com/u/247457381?v=4&s=128",
            contributions = 12
        )
    )

    private val KNOWN_BOT_LOGINS = setOf(
        "fossabot",
        "cursoragent",
        "devin-ai-integration",
        "devin-ai-integration[bot]",
        "dependabot",
        "dependabot[bot]",
        "renovate",
        "renovate[bot]",
        "github-actions",
        "github-actions[bot]",
        "actions-user",
        "web-flow",
        "codecov",
        "codecov[bot]",
        "copilot",
        "copilot-swe-agent",
        "claude",
        "claude-bot",
        "codex",
        "imgbot",
        "mergify",
        "snyk-bot",
        "allcontributors",
        "pre-commit-ci",
        "coderabbitai"
    )

    private val KNOWN_BOT_PREFIXES = listOf(
        "devin-",
        "dependabot",
        "renovate",
        "github-actions",
        "copilot-",
        "cursoragent",
        "coderabbit"
    )

    private val builtinDisplayNameByLogin: Map<String, String> =
        BUILTIN_CONTRIBUTORS.associate { it.login.lowercase(Locale.ROOT) to it.displayName }

    fun isBotContributor(login: String?, type: String?): Boolean {
        if (type.equals("Bot", ignoreCase = true)) return true
        val norm = login?.trim()?.lowercase(Locale.ROOT) ?: return true
        if (norm.isEmpty()) return true
        if (norm.contains("[bot]")) return true
        if (norm in KNOWN_BOT_LOGINS) return true
        if (norm.endsWith("-bot") || norm.endsWith("_bot") || norm.endsWith("bot")) return true
        if (KNOWN_BOT_PREFIXES.any { norm.startsWith(it) }) return true
        return false
    }

    fun parseContributorsJson(rawJson: String): List<Profile> {
        val arr = try {
            JSONArray(rawJson)
        } catch (_: Throwable) {
            return emptyList()
        }
        val out = ArrayList<Profile>()
        val seen = HashSet<String>()
        for (i in 0 until arr.length()) {
            val obj = arr.optJSONObject(i) ?: continue
            val login = obj.optString("login", "").trim()
            val type = obj.optString("type", "").trim()
            if (isBotContributor(login, type)) continue
            val lower = login.lowercase(Locale.ROOT)
            if (lower == DEVELOPER.login.lowercase(Locale.ROOT)) continue
            if (!seen.add(lower)) continue
            val htmlUrl = obj.optString("html_url", "").trim()
                .ifEmpty { "https://github.com/$login" }
            val rawAvatar = obj.optString("avatar_url", "").trim()
            val avatarUrl = if (rawAvatar.isNotEmpty()) {
                if (rawAvatar.contains("?")) "$rawAvatar&s=128" else "$rawAvatar?s=128"
            } else {
                ""
            }
            val contributions = obj.optInt("contributions", 0).coerceAtLeast(0)
            val displayName = builtinDisplayNameByLogin[lower] ?: login
            out.add(
                Profile(
                    login = login,
                    displayName = displayName,
                    profileUrl = htmlUrl,
                    avatarUrl = avatarUrl,
                    contributions = contributions
                )
            )
        }
        return out
    }

    fun loadCachedOrBuiltin(context: Context): List<Profile> {
        val cacheFile = File(context.cacheDir, CACHE_FILE_NAME)
        if (cacheFile.isFile && cacheFile.length() > 0L) {
            val parsed = runCatching {
                parseContributorsJson(cacheFile.readText(Charsets.UTF_8))
            }.getOrDefault(emptyList())
            if (parsed.isNotEmpty()) return parsed
        }
        return BUILTIN_CONTRIBUTORS
    }

    fun refreshContributorsIfStale(context: Context): List<Profile>? {
        val cacheFile = File(context.cacheDir, CACHE_FILE_NAME)
        val now = System.currentTimeMillis()
        if (cacheFile.isFile && cacheFile.length() > 0L && (now - cacheFile.lastModified()) < CONTRIBUTORS_TTL_MS) {
            val cached = runCatching { parseContributorsJson(cacheFile.readText(Charsets.UTF_8)) }
                .getOrDefault(emptyList())
            if (cached.isNotEmpty()) return cached
        }
        val conn = try {
            (URL(CONTRIBUTORS_API_URL).openConnection() as HttpURLConnection).apply {
                requestMethod = "GET"
                connectTimeout = 4500
                readTimeout = 4500
                setRequestProperty("Accept", "application/vnd.github+json")
                setRequestProperty("User-Agent", "ElfHub-Android/${BuildConfig.VERSION_NAME}")
            }
        } catch (_: Throwable) {
            return null
        }
        return try {
            val code = conn.responseCode
            if (code !in 200..299) return null
            val body = conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
            val parsed = parseContributorsJson(body)
            if (parsed.isEmpty()) return null
            runCatching { cacheFile.writeText(body, Charsets.UTF_8) }
            parsed
        } catch (_: Throwable) {
            null
        } finally {
            try {
                conn.disconnect()
            } catch (_: Throwable) {
            }
        }
    }

    fun loadAvatarBitmap(context: Context, login: String, avatarUrl: String): Bitmap? {
        if (avatarUrl.isBlank()) return null
        val dir = File(context.cacheDir, AVATAR_CACHE_DIR).apply { mkdirs() }
        val safeName = login.replace(Regex("""[^A-Za-z0-9._\-]"""), "_") + ".img"
        val file = File(dir, safeName)
        val now = System.currentTimeMillis()
        if (file.isFile && file.length() > 0L && (now - file.lastModified()) < AVATAR_TTL_MS) {
            runCatching { BitmapFactory.decodeFile(file.absolutePath) }.getOrNull()?.let { return it }
        }
        val conn = try {
            (URL(avatarUrl).openConnection() as HttpURLConnection).apply {
                requestMethod = "GET"
                connectTimeout = 4500
                readTimeout = 4500
                instanceFollowRedirects = true
                setRequestProperty("User-Agent", "ElfHub-Android/${BuildConfig.VERSION_NAME}")
            }
        } catch (_: Throwable) {
            return runCatching { if (file.isFile) BitmapFactory.decodeFile(file.absolutePath) else null }.getOrNull()
        }
        return try {
            if (conn.responseCode !in 200..299) {
                return runCatching { if (file.isFile) BitmapFactory.decodeFile(file.absolutePath) else null }.getOrNull()
            }
            val bytes = conn.inputStream.use { input ->
                val out = ByteArrayOutputStream()
                val buf = ByteArray(8192)
                var total = 0
                while (true) {
                    val n = input.read(buf)
                    if (n <= 0) break
                    if (total + n > MAX_AVATAR_BYTES) break
                    out.write(buf, 0, n)
                    total += n
                }
                out.toByteArray()
            }
            if (bytes.isEmpty()) return null
            val bmp = BitmapFactory.decodeByteArray(bytes, 0, bytes.size) ?: return null
            runCatching { file.writeBytes(bytes) }
            bmp
        } catch (_: Throwable) {
            runCatching { if (file.isFile) BitmapFactory.decodeFile(file.absolutePath) else null }.getOrNull()
        } finally {
            try {
                conn.disconnect()
            } catch (_: Throwable) {
            }
        }
    }
}
