package io.github.elfhub

import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL
import java.util.Locale

object UpdateCheck {
    const val REPO_WEB = "https://github.com/TomorrowX6/ElfHub"
    private const val API = "https://api.github.com/repos/TomorrowX6/ElfHub"
    private const val PACKAGE_ID = "io.github.elfhub"
    const val STORE_FDROID_INDEX_URL = "https://elf.000.moe/store/files/fdroid/repo/index-v1.json"
    private const val STORE_FDROID_REPO_BASE = "https://elf.000.moe/store/files/fdroid/repo/"

    private val releaseTag = Regex("[A-Za-z0-9._-]{1,64}")
    private val buildCommit = Regex("[0-9a-fA-F]{40}")
    private val shaTag = Regex("[0-9a-fA-F]{7,40}")
    private val fdroidShaVersionTag = Regex("^(?:main-)?([0-9a-fA-F]{7,40})$", RegexOption.IGNORE_CASE)
    private val apkAbiSuffix = Regex("""-(?:arm64-v8a|armeabi-v7a|universal|x86_64|x86|arm64)$""", RegexOption.IGNORE_CASE)
    private val semverPrefix = Regex("""^[vV]?(\d+)\.(\d+)(?:\.(\d+))?(?:-([0-9A-Za-z.-]+))?(?:\+[0-9A-Za-z.-]+)?""")
    private val gitBuildSuffix = Regex("""^(?:[0-9a-fA-F]{4,40}|dev)$""", RegexOption.IGNORE_CASE)
    private val sha256Pattern = Regex("[0-9a-fA-F]{64}")
    private val sha256SumsLine = Regex("""^([0-9a-fA-F]{64})\s+\*?(.+)$""")
    private const val MAX_SHA256SUMS_BYTES = 256 * 1024
    private const val MAX_SUMS_REDIRECTS = 6

    data class ReleaseInfo(
        val tag: String,
        val title: String,
        val notes: String,
        val releaseUrl: String,
        val downloadUrls: List<String>,
        val apkName: String,
        val apkSize: Long,
        val sha256: String?
    )

    sealed class CheckResult {
        data class UpdateAvailable(val release: ReleaseInfo) : CheckResult()
        object UpToDate : CheckResult()
        data class Failed(val reason: String?) : CheckResult()
    }

    private data class HttpJsonResult(val code: Int, val json: JSONObject?)

    fun releaseUrl(tag: String): String = "$REPO_WEB/releases/tag/$tag"

    fun latestReleasesWebUrl(): String = "$REPO_WEB/releases/latest"

    fun isValidTag(tag: String): Boolean =
        releaseTag.matches(tag) && !tag.contains("..") && tag != "."

    fun isBehind(comparison: JSONObject): Boolean =
        comparison.optString("status") == "behind"

    fun compareUrl(commit: String, tag: String): String? =
        if (buildCommit.matches(commit) && isValidTag(tag)) {
            "$API/compare/$tag...$commit?per_page=1"
        } else null

    internal data class Semver(
        val major: Int,
        val minor: Int,
        val patch: Int,
        val prerelease: List<String> = emptyList()
    ) : Comparable<Semver> {
        override fun compareTo(other: Semver): Int {
            if (major != other.major) return major.compareTo(other.major)
            if (minor != other.minor) return minor.compareTo(other.minor)
            if (patch != other.patch) return patch.compareTo(other.patch)
            val aPre = prerelease
            val bPre = other.prerelease
            if (aPre.isEmpty() && bPre.isEmpty()) return 0
            if (aPre.isEmpty()) return 1
            if (bPre.isEmpty()) return -1
            val n = minOf(aPre.size, bPre.size)
            for (i in 0 until n) {
                val ai = aPre[i]
                val bi = bPre[i]
                if (ai == bi) continue
                val aNum = ai.toLongOrNull()
                val bNum = bi.toLongOrNull()
                return when {
                    aNum != null && bNum != null -> aNum.compareTo(bNum)
                    aNum != null -> -1
                    bNum != null -> 1
                    else -> ai.compareTo(bi)
                }
            }
            return aPre.size.compareTo(bPre.size)
        }

        fun canonicalTag(): String = if (prerelease.isEmpty()) {
            "v$major.$minor.$patch"
        } else {
            "v$major.$minor.$patch-${prerelease.joinToString(".")}"
        }
    }

    internal fun parseSemver(raw: String?): Semver? {
        val beforeBuildMeta = raw?.trim().orEmpty().substringBefore('+')
        val m = semverPrefix.find(beforeBuildMeta) ?: return null
        val major = m.groupValues[1].toIntOrNull() ?: return null
        val minor = m.groupValues[2].toIntOrNull() ?: return null
        val patch = m.groupValues[3].toIntOrNull() ?: 0
        val preRaw = m.groupValues[4]
        val pre = if (preRaw.isNotEmpty() && !gitBuildSuffix.matches(preRaw)) {
            preRaw.split('.').filter { it.isNotEmpty() }
        } else {
            emptyList()
        }
        return Semver(major, minor, patch, pre)
    }

    internal fun parseSemverTriple(raw: String?): Triple<Int, Int, Int>? {
        val v = parseSemver(raw) ?: return null
        return Triple(v.major, v.minor, v.patch)
    }

    internal fun isNewerSemver(candidate: String, baseline: String): Boolean {
        val a = parseSemver(candidate) ?: return false
        val b = parseSemver(baseline) ?: return false
        return a > b
    }

    private fun isSafeApkFilename(name: String): Boolean =
        name.isNotEmpty() &&
            !name.contains('/') &&
            !name.contains('\\') &&
            !name.contains("..") &&
            name.endsWith(".apk", ignoreCase = true)

    internal fun extractFdroidReleaseTag(
        versionName: String,
        apkName: String = "",
        releaseTagField: String = ""
    ): String? {
        val explicit = releaseTagField.trim()
        if (explicit.isNotEmpty() && isValidTag(explicit)) {
            return explicit
        }
        val cleanApk = apkName.trim()
        if (isSafeApkFilename(cleanApk)) {
            val stem = cleanApk.substring(0, cleanApk.length - 4)
            val withoutAbi = apkAbiSuffix.replace(stem, "")
            if (withoutAbi.startsWith("ElfHub-", ignoreCase = true)) {
                val candidate = withoutAbi.substring("ElfHub-".length).trim()
                if (isValidTag(candidate) && (shaTag.matches(candidate) || parseSemver(candidate) != null)) {
                    return candidate
                }
            }
        }
        val cleanVer = versionName.trim()
        fdroidShaVersionTag.matchEntire(cleanVer)?.groupValues?.get(1)?.let { return it }
        parseSemver(cleanVer)?.let { return it.canonicalTag() }
        return null
    }

    internal fun tagsMatch(a: String, b: String): Boolean {
        val ta = a.trim()
        val tb = b.trim()
        if (ta.isEmpty() || tb.isEmpty()) return false
        if (ta.equals(tb, ignoreCase = true)) return true
        val shaA = fdroidShaVersionTag.matchEntire(ta)?.groupValues?.get(1)
        val shaB = fdroidShaVersionTag.matchEntire(tb)?.groupValues?.get(1)
        if (shaA != null && shaB != null && shaA.equals(shaB, ignoreCase = true)) return true
        val semA = parseSemver(ta)
        val semB = parseSemver(tb)
        return semA != null && semB != null && semA == semB
    }

    private fun parseAssetSha256(digest: String): String? {
        val trimmed = digest.trim()
        val hex = if (trimmed.startsWith("sha256:", ignoreCase = true)) {
            trimmed.substring(7).trim()
        } else {
            return null
        }
        return hex.takeIf { sha256Pattern.matches(it) }?.lowercase(Locale.ROOT)
    }

    fun parseGitHubRelease(json: JSONObject): ReleaseInfo? {
        val tag = json.optString("tag_name").trim()
        if (!isValidTag(tag)) return null

        val title = (json.opt("name") as? String).orEmpty().trim().ifEmpty { "ElfHub $tag" }
        val notes = (json.opt("body") as? String).orEmpty().trim()
        val rawUrl = (json.opt("html_url") as? String).orEmpty().trim()
        val htmlUrl = if (rawUrl.startsWith("$REPO_WEB/")) rawUrl else releaseUrl(tag)

        var chosenName = ""
        var chosenUrl = ""
        var chosenSize = 0L
        var chosenSha256: String? = null
        val assets = json.optJSONArray("assets")
        if (assets != null) {
            for (i in 0 until assets.length()) {
                val asset = assets.optJSONObject(i) ?: continue
                val name = asset.optString("name").trim()
                val url = asset.optString("browser_download_url").trim()
                if (!isSafeApkFilename(name) || !url.startsWith("https://")) continue
                val size = asset.optLong("size", 0L).coerceAtLeast(0L)
                val sha = parseAssetSha256(asset.optString("digest"))
                val isPreferred = name.contains("arm64", ignoreCase = true)
                if (chosenUrl.isEmpty() || isPreferred) {
                    chosenName = name
                    chosenUrl = url
                    chosenSize = size
                    chosenSha256 = sha
                    if (isPreferred) break
                }
            }
        }

        val apkName = chosenName.ifEmpty { "ElfHub-$tag-arm64-v8a.apk" }
        val urls = if (chosenUrl.isNotEmpty()) listOf(chosenUrl) else emptyList()
        return ReleaseInfo(
            tag = tag,
            title = title,
            notes = notes,
            releaseUrl = htmlUrl,
            downloadUrls = urls,
            apkName = apkName,
            apkSize = chosenSize,
            sha256 = chosenSha256
        )
    }

    fun sha256SumsUrl(tag: String): String? {
        val clean = tag.trim()
        return if (isValidTag(clean)) {
            "$REPO_WEB/releases/download/$clean/SHA256SUMS.txt"
        } else null
    }

    fun extractSha256SumsUrl(json: JSONObject): String? {
        val assets = json.optJSONArray("assets") ?: return null
        for (i in 0 until assets.length()) {
            val asset = assets.optJSONObject(i) ?: continue
            val name = asset.optString("name").trim()
            val url = asset.optString("browser_download_url").trim()
            if (name.equals("SHA256SUMS.txt", ignoreCase = true) && url.startsWith("https://")) {
                return url
            }
        }
        return null
    }

    @JvmStatic
    fun parseSha256Sums(content: String, assetName: String): String? {
        val target = assetName.substringAfterLast('/').substringAfterLast('\\').trim()
        if (target.isEmpty()) return null
        for (rawLine in content.lineSequence()) {
            val line = rawLine.trim()
            if (line.isEmpty() || line.startsWith("#")) continue
            val m = sha256SumsLine.matchEntire(line) ?: continue
            val hash = m.groupValues[1].lowercase(Locale.ROOT)
            val fileToken = m.groupValues[2].trim().removePrefix("./")
            val base = fileToken.substringAfterLast('/').substringAfterLast('\\')
            if (fileToken.equals(target, ignoreCase = true) || base.equals(target, ignoreCase = true)) {
                return hash
            }
        }
        return null
    }

    fun fetchSha256ForAsset(
        tag: String,
        apkName: String,
        sumsUrl: String? = null,
        timeoutMs: Int = 5_000
    ): String? {
        val startUrlStr = sumsUrl?.takeIf { it.isNotBlank() } ?: sha256SumsUrl(tag) ?: return null
        return try {
            var currentUrl = URL(startUrlStr)
            if (!AppUpdater.isAllowedUpdateUrl(currentUrl)) return null
            val initialHost = currentUrl.host
            var hops = 0
            while (hops <= MAX_SUMS_REDIRECTS) {
                if (!AppUpdater.isAllowedUpdateUrl(currentUrl, initialHost)) return null
                val conn = currentUrl.openConnection() as HttpURLConnection
                conn.instanceFollowRedirects = false
                conn.connectTimeout = timeoutMs
                conn.readTimeout = timeoutMs
                conn.setRequestProperty("User-Agent", "ElfHub/${BuildConfig.VERSION_NAME}")
                try {
                    val code = conn.responseCode
                    if (code == HttpURLConnection.HTTP_MOVED_PERM ||
                        code == HttpURLConnection.HTTP_MOVED_TEMP ||
                        code == HttpURLConnection.HTTP_SEE_OTHER ||
                        code == 307 ||
                        code == 308
                    ) {
                        val location = conn.getHeaderField("Location") ?: return null
                        currentUrl = URL(currentUrl, location)
                        hops++
                        continue
                    }
                    if (code != HttpURLConnection.HTTP_OK) return null
                    val bytes = conn.inputStream.use { input ->
                        val out = java.io.ByteArrayOutputStream()
                        val buf = ByteArray(8 * 1024)
                        var total = 0
                        while (true) {
                            val n = input.read(buf)
                            if (n < 0) break
                            if (n == 0) continue
                            total += n
                            if (total > MAX_SHA256SUMS_BYTES) return null
                            out.write(buf, 0, n)
                        }
                        out.toByteArray()
                    }
                    return parseSha256Sums(String(bytes, Charsets.UTF_8), apkName)
                } finally {
                    conn.disconnect()
                }
            }
            null
        } catch (_: Exception) {
            null
        }
    }

    fun parseFdroidIndex(
        json: JSONObject,
        currentVersionCode: Int,
        currentCommit: String,
        currentVersion: String = "",
        lang: String = "zh"
    ): ReleaseInfo? {
        val pkgs = json.optJSONObject("packages")?.optJSONArray(PACKAGE_ID) ?: return null
        var best: JSONObject? = null
        var bestTag: String? = null
        var bestCode = -1
        for (i in 0 until pkgs.length()) {
            val item = pkgs.optJSONObject(i) ?: continue
            val apkName = item.optString("apkName").trim()
            val verName = item.optString("versionName").trim()
            val relTagField = (item.opt("releaseTag") as? String).orEmpty().trim()
            val verCode = item.optInt("versionCode", -1)
            if (!isSafeApkFilename(apkName)) continue
            val tag = extractFdroidReleaseTag(verName, apkName, relTagField) ?: continue
            if (verCode > bestCode) {
                bestCode = verCode
                best = item
                bestTag = tag
            }
        }
        val pkg = best ?: return null
        val tag = bestTag ?: return null
        if (bestCode <= 0) return null
        if (shaTag.matches(tag) && currentCommit.startsWith(tag, ignoreCase = true)) return null
        if (currentVersion.isNotBlank() && isNewerSemver(currentVersion, tag)) return null
        val newerSemver = currentVersion.isNotBlank() && isNewerSemver(tag, currentVersion)
        if (bestCode <= currentVersionCode && !newerSemver) return null

        val apkName = pkg.optString("apkName").trim()
        val apkSize = pkg.optLong("size", 0L).coerceAtLeast(0L)
        val rawHash = pkg.optString("hash").trim()
        val hashType = pkg.optString("hashType").trim()
        val sha256 = rawHash.takeIf {
            hashType.equals("sha256", ignoreCase = true) && sha256Pattern.matches(it)
        }?.lowercase(Locale.ROOT)

        val notes = extractFdroidWhatsNew(json, lang)
        val mirrorUrl = "$STORE_FDROID_REPO_BASE$apkName"
        val githubUrl = "$REPO_WEB/releases/download/$tag/$apkName"
        return ReleaseInfo(
            tag = tag,
            title = "ElfHub $tag",
            notes = notes,
            releaseUrl = releaseUrl(tag),
            downloadUrls = listOf(mirrorUrl, githubUrl),
            apkName = apkName,
            apkSize = apkSize,
            sha256 = sha256
        )
    }

    fun mergeFdroidMirror(release: ReleaseInfo, fdroidJson: JSONObject?): ReleaseInfo {
        val pkgs = fdroidJson?.optJSONObject("packages")?.optJSONArray(PACKAGE_ID) ?: return release
        for (i in 0 until pkgs.length()) {
            val pkg = pkgs.optJSONObject(i) ?: continue
            val verName = pkg.optString("versionName").trim()
            val apkName = pkg.optString("apkName").trim()
            val relTagField = (pkg.opt("releaseTag") as? String).orEmpty().trim()
            if (!isSafeApkFilename(apkName)) continue
            val pkgTag = extractFdroidReleaseTag(verName, apkName, relTagField) ?: continue
            if (!tagsMatch(pkgTag, release.tag)) continue

            val rawHash = pkg.optString("hash").trim()
            val hashType = pkg.optString("hashType").trim()
            val mirrorSha = rawHash.takeIf {
                hashType.equals("sha256", ignoreCase = true) && sha256Pattern.matches(it)
            }?.lowercase(Locale.ROOT)
            if (release.sha256 != null && mirrorSha != null &&
                !release.sha256.equals(mirrorSha, ignoreCase = true)
            ) {
                continue
            }

            val mirrorUrl = "$STORE_FDROID_REPO_BASE$apkName"
            val mergedUrls = LinkedHashSet<String>().apply {
                add(mirrorUrl)
                addAll(release.downloadUrls)
            }.toList()
            val mirrorSize = pkg.optLong("size", 0L).coerceAtLeast(0L)
            return release.copy(
                downloadUrls = mergedUrls,
                apkSize = if (release.apkSize > 0L) release.apkSize else mirrorSize,
                sha256 = release.sha256 ?: mirrorSha
            )
        }
        return release
    }

    private fun extractFdroidWhatsNew(json: JSONObject, lang: String): String {
        val apps = json.optJSONArray("apps") ?: return ""
        val app = apps.optJSONObject(0) ?: return ""
        val localized = app.optJSONObject("localized") ?: return ""
        val preferred = when {
            lang.startsWith("zh", ignoreCase = true) -> listOf("zh-CN", "en-US", "ja-JP")
            lang.startsWith("ja", ignoreCase = true) -> listOf("ja-JP", "en-US", "zh-CN")
            else -> listOf("en-US", "zh-CN", "ja-JP")
        }
        for (localeKey in preferred) {
            val text = (localized.optJSONObject(localeKey)?.opt("whatsNew") as? String).orEmpty().trim()
            if (text.isNotEmpty()) return text
        }
        return ""
    }

    private fun fetchJson(url: String, timeoutMs: Int = 5_000): HttpJsonResult {
        val connection = URL(url).openConnection() as HttpURLConnection
        try {
            connection.connectTimeout = timeoutMs
            connection.readTimeout = timeoutMs
            connection.setRequestProperty("User-Agent", "ElfHub/${BuildConfig.VERSION_NAME}")
            connection.setRequestProperty("Accept", "application/vnd.github+json, application/json")
            val code = connection.responseCode
            if (code != HttpURLConnection.HTTP_OK) {
                return HttpJsonResult(code, null)
            }
            val body = connection.inputStream.bufferedReader().use { it.readText() }
            return HttpJsonResult(code, JSONObject(body))
        } finally {
            connection.disconnect()
        }
    }

    private fun tryFetchJson(url: String, timeoutMs: Int = 5_000): HttpJsonResult = try {
        fetchJson(url, timeoutMs)
    } catch (_: Exception) {
        HttpJsonResult(-1, null)
    }

    fun checkForUpdate(
        currentCommit: String = BuildConfig.GIT_COMMIT,
        currentVersion: String = BuildConfig.VERSION_NAME,
        currentVersionCode: Int = BuildConfig.VERSION_CODE,
        lang: String = "zh"
    ): CheckResult {
        val latestResp = tryFetchJson("$API/releases/latest", timeoutMs = 5_000)
        if (latestResp.code == HttpURLConnection.HTTP_NOT_FOUND) {
            return CheckResult.UpToDate
        }
        val latestJson = latestResp.json
        if (latestJson != null) {
            val parsed = parseGitHubRelease(latestJson)
            if (parsed != null) {
                if (isNewerSemver(currentVersion, parsed.tag)) {
                    return CheckResult.UpToDate
                }
                val cmpUrl = compareUrl(currentCommit, parsed.tag)
                val updateAvailable = if (cmpUrl != null) {
                    val cmpJson = tryFetchJson(cmpUrl, timeoutMs = 5_000).json
                    if (cmpJson != null) {
                        when (cmpJson.optString("status")) {
                            "behind" -> true
                            "identical", "ahead" -> false
                            else -> isNewerSemver(parsed.tag, currentVersion)
                        }
                    } else {
                        isNewerSemver(parsed.tag, currentVersion)
                    }
                } else {
                    isNewerSemver(parsed.tag, currentVersion)
                }
                if (!updateAvailable) return CheckResult.UpToDate
                var enriched = mergeFdroidMirror(
                    parsed,
                    tryFetchJson(STORE_FDROID_INDEX_URL, timeoutMs = 3_500).json
                )
                if (enriched.sha256.isNullOrBlank()) {
                    val ghSha = fetchSha256ForAsset(
                        tag = enriched.tag,
                        apkName = enriched.apkName,
                        sumsUrl = extractSha256SumsUrl(latestJson),
                        timeoutMs = 5_000
                    )
                    if (!ghSha.isNullOrBlank()) {
                        enriched = enriched.copy(sha256 = ghSha)
                    }
                }
                return CheckResult.UpdateAvailable(enriched)
            }
        }

        // Fallback to self-hosted F-Droid mirror on elf.000.moe when GitHub API is unreachable.
        val fdroidJson = tryFetchJson(STORE_FDROID_INDEX_URL, timeoutMs = 5_000).json
        if (fdroidJson != null) {
            val fromStore = parseFdroidIndex(
                json = fdroidJson,
                currentVersionCode = currentVersionCode,
                currentCommit = currentCommit,
                currentVersion = currentVersion,
                lang = lang
            )
            return if (fromStore != null) {
                CheckResult.UpdateAvailable(fromStore)
            } else {
                CheckResult.UpToDate
            }
        }

        return CheckResult.Failed("network")
    }

    fun fetchNewRelease(
        commit: String = BuildConfig.GIT_COMMIT,
        currentVersion: String = BuildConfig.VERSION_NAME,
        currentVersionCode: Int = BuildConfig.VERSION_CODE,
        lang: String = "zh"
    ): String? = when (val res = checkForUpdate(commit, currentVersion, currentVersionCode, lang)) {
        is CheckResult.UpdateAvailable -> res.release.tag
        else -> null
    }
}
