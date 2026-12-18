package io.github.elfhub

import org.w3c.dom.Element
import org.w3c.dom.Node
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.EOFException
import java.io.IOException
import java.io.InputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.net.URI
import java.net.URLDecoder
import java.nio.charset.StandardCharsets
import java.security.MessageDigest
import java.security.SecureRandom
import java.util.Base64
import java.util.Locale
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference
import javax.net.ssl.HttpsURLConnection
import javax.net.ssl.SNIHostName
import javax.net.ssl.SSLSocket
import javax.net.ssl.SSLSocketFactory
import javax.xml.parsers.DocumentBuilderFactory

class WebDavHttpException(
    val statusCode: Int,
    message: String
) : IOException(message)

data class WebDavEntry(
    val name: String,
    val relativePath: String,
    val isDirectory: Boolean,
    val size: Long,
    val etag: String?,
    val lastModified: String?
)

/**
 * Lightweight, zero-dependency HTTP/1.1 + TLS WebDAV client supporting PROPFIND, MKCOL,
 * GET, PUT, DELETE, and OPTIONS with Basic and Digest authentication.
 */
class WebDavClient(
    rawBaseUrl: String,
    private val username: String,
    private val password: String,
    private val connectTimeoutMs: Int = 8_000,
    private val readTimeoutMs: Int = 25_000
) {
    companion object {
        private const val MAX_REDIRECTS = 3
        private const val MAX_PROPFIND_BYTES = 4 * 1024 * 1024
        private const val MAX_FILE_BYTES = 64 * 1024 * 1024
        private const val PROPFIND_BODY =
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>" +
                "<D:propfind xmlns:D=\"DAV:\">" +
                "<D:prop><D:resourcetype/><D:getcontentlength/><D:getetag/><D:getlastmodified/></D:prop>" +
                "</D:propfind>"

        fun normalizeServerUrl(raw: String): String {
            val trimmed = raw.trim()
            if (trimmed.isEmpty()) return ""
            val withScheme = if (trimmed.contains("://")) trimmed else "https://$trimmed"
            return withScheme.trimEnd('/')
        }

        fun normalizeRemotePath(raw: String): String {
            val segments = raw.replace('\\', '/')
                .split('/')
                .map { it.trim() }
                .filter { it.isNotEmpty() && it != "." && it != ".." }
            return if (segments.isEmpty()) "" else "/" + segments.joinToString("/")
        }

        @JvmStatic
        fun encodeSegment(segment: String): String {
            val bytes = segment.toByteArray(StandardCharsets.UTF_8)
            val sb = StringBuilder(bytes.size * 2)
            for (b in bytes) {
                val c = b.toInt() and 0xFF
                val unreserved = (c in 'A'.code..'Z'.code) ||
                    (c in 'a'.code..'z'.code) ||
                    (c in '0'.code..'9'.code) ||
                    c == '-'.code || c == '.'.code || c == '_'.code || c == '~'.code
                if (unreserved) {
                    sb.append(c.toChar())
                } else {
                    sb.append('%')
                    sb.append("0123456789ABCDEF"[c ushr 4])
                    sb.append("0123456789ABCDEF"[c and 0x0F])
                }
            }
            return sb.toString()
        }

        @JvmStatic
        fun decodePath(rawHref: String): String {
            val pathPart = try {
                if (rawHref.startsWith("http://", ignoreCase = true) ||
                    rawHref.startsWith("https://", ignoreCase = true)
                ) {
                    URI(rawHref).rawPath ?: "/"
                } else {
                    rawHref.substringBefore('?').substringBefore('#')
                }
            } catch (_: Throwable) {
                rawHref.substringBefore('?').substringBefore('#')
            }
            // Preserve '+' literally (it is not a space in URI paths).
            val safe = pathPart.replace("+", "%2B")
            return try {
                URLDecoder.decode(safe, "UTF-8")
            } catch (_: Throwable) {
                pathPart
            }
        }

        private fun normalizeDecodedPath(path: String): String {
            val parts = path.split('/').filter { it.isNotEmpty() }
            return if (parts.isEmpty()) "/" else "/" + parts.joinToString("/")
        }

        private fun containsHeaderInjectionChars(value: String): Boolean {
            for (ch in value) {
                if (ch == '\r' || ch == '\n' || ch == '\u0000') return true
            }
            return false
        }

        private fun requireNoHeaderInjection(fieldName: String, value: String) {
            if (containsHeaderInjectionChars(value)) {
                throw IOException("Invalid control character in WebDAV $fieldName")
            }
        }

        internal fun normalizeEtag(raw: String?): String? {
            val trimmed = raw?.trim()?.takeIf { it.isNotEmpty() } ?: return null
            if (containsHeaderInjectionChars(trimmed)) return null
            return trimmed
        }

        @JvmStatic
        fun isStrongEtag(etag: String?): Boolean {
            if (etag.isNullOrBlank()) return false
            if (containsHeaderInjectionChars(etag)) return false
            val trimmed = etag.trim()
            if (trimmed.startsWith("W/", ignoreCase = true)) return false
            return trimmed.startsWith("\"") && trimmed.endsWith("\"") && trimmed.length >= 2
        }

        @JvmStatic
        fun parsePropfindXml(
            xmlBytes: ByteArray,
            requestedEncodedPath: String,
            parentRelPath: String
        ): List<WebDavEntry> {
            val dbf = DocumentBuilderFactory.newInstance().apply {
                isNamespaceAware = true
                try {
                    setFeature("http://apache.org/xml/features/disallow-doctype-decl", true)
                } catch (_: Throwable) {
                }
                try {
                    setFeature("http://xml.org/sax/features/external-general-entities", false)
                } catch (_: Throwable) {
                }
                try {
                    setFeature("http://xml.org/sax/features/external-parameter-entities", false)
                } catch (_: Throwable) {
                }
                try {
                    isExpandEntityReferences = false
                } catch (_: Throwable) {
                }
            }
            val doc = dbf.newDocumentBuilder().parse(ByteArrayInputStream(xmlBytes))
            val reqDecoded = normalizeDecodedPath(decodePath(requestedEncodedPath))
            val reqParts = reqDecoded.split('/').filter { it.isNotEmpty() }

            val results = mutableListOf<WebDavEntry>()
            val seen = HashSet<String>()
            val responses = collectElementsByLocalName(doc.documentElement, "response")
            var matchedCollection = responses.isEmpty()
            for (resp in responses) {
                val hrefText = firstChildTextByLocalName(resp, "href")?.trim() ?: continue
                val decoded = normalizeDecodedPath(decodePath(hrefText))
                if (decoded == reqDecoded) {
                    matchedCollection = true
                    continue
                }

                val parts = decoded.split('/').filter { it.isNotEmpty() }
                if (parts.size != reqParts.size + 1) continue
                var prefixMatches = true
                for (i in reqParts.indices) {
                    if (parts[i] != reqParts[i]) {
                        prefixMatches = false
                        break
                    }
                }
                if (!prefixMatches) continue
                matchedCollection = true

                val name = parts.last()
                if (name.isEmpty() || name == "." || name == "..") continue

                val okProp = findOkPropElement(resp) ?: continue
                val resTypeEl = firstChildElementByLocalName(okProp, "resourcetype")
                val isDir = (resTypeEl != null && firstChildElementByLocalName(resTypeEl, "collection") != null) ||
                    hrefText.endsWith("/")
                val size = firstChildTextByLocalName(okProp, "getcontentlength")?.trim()?.toLongOrNull() ?: -1L
                val etag = normalizeEtag(firstChildTextByLocalName(okProp, "getetag"))
                val lastMod = firstChildTextByLocalName(okProp, "getlastmodified")?.trim()?.takeIf { it.isNotEmpty() }
                val rel = if (parentRelPath.isEmpty()) name else "$parentRelPath/$name"
                if (seen.add(rel)) {
                    results.add(
                        WebDavEntry(
                            name = name,
                            relativePath = rel,
                            isDirectory = isDir,
                            size = size,
                            etag = etag,
                            lastModified = lastMod
                        )
                    )
                }
            }
            if (!matchedCollection) {
                throw IOException("WebDAV PROPFIND listing does not match requested collection ($reqDecoded)")
            }
            return results
        }

        private fun localNameOf(node: Node): String {
            val ln = node.localName
            if (!ln.isNullOrEmpty()) return ln.lowercase(Locale.ROOT)
            return node.nodeName.substringAfter(':').lowercase(Locale.ROOT)
        }

        private fun collectElementsByLocalName(root: Element?, target: String): List<Element> {
            if (root == null) return emptyList()
            val out = mutableListOf<Element>()
            fun walk(el: Element) {
                val children = el.childNodes
                for (i in 0 until children.length) {
                    val node = children.item(i)
                    if (node is Element) {
                        if (localNameOf(node) == target) {
                            out.add(node)
                        } else {
                            walk(node)
                        }
                    }
                }
            }
            if (localNameOf(root) == target) {
                out.add(root)
            } else {
                walk(root)
            }
            return out
        }

        private fun firstChildElementByLocalName(parent: Element, target: String): Element? {
            val children = parent.childNodes
            for (i in 0 until children.length) {
                val node = children.item(i)
                if (node is Element && localNameOf(node) == target) return node
            }
            return null
        }

        private fun firstChildTextByLocalName(parent: Element, target: String): String? =
            firstChildElementByLocalName(parent, target)?.textContent

        private fun findOkPropElement(resp: Element): Element? {
            var fallback: Element? = null
            val children = resp.childNodes
            for (i in 0 until children.length) {
                val node = children.item(i)
                if (node !is Element || localNameOf(node) != "propstat") continue
                val prop = firstChildElementByLocalName(node, "prop") ?: continue
                if (fallback == null) fallback = prop
                val status = firstChildTextByLocalName(node, "status").orEmpty()
                if (status.contains(" 200 ") || status.endsWith(" 200") || status.isEmpty()) {
                    return prop
                }
            }
            return fallback
        }
    }

    private data class RawResponse(
        val statusCode: Int,
        val reason: String,
        val headers: Map<String, List<String>>,
        val body: ByteArray,
        val effectivePath: String
    ) {
        fun firstHeader(name: String): String? = headers[name.lowercase(Locale.ROOT)]?.firstOrNull()
    }

    private val baseUri: URI
    private val basePathSegments: List<String>
    private val nonceRng = SecureRandom()
    private val cancelled = AtomicBoolean(false)
    private val activeSocket = AtomicReference<Socket?>(null)

    fun cancel() {
        cancelled.set(true)
        try {
            activeSocket.getAndSet(null)?.close()
        } catch (_: Throwable) {
        }
    }

    init {
        val normalized = normalizeServerUrl(rawBaseUrl)
        val uri = try {
            URI(normalized)
        } catch (e: Exception) {
            throw IOException("Invalid WebDAV URL: ${e.message}", e)
        }
        val scheme = uri.scheme?.lowercase(Locale.ROOT)
        if (scheme != "http" && scheme != "https") {
            throw IOException("WebDAV URL must use http:// or https://")
        }
        val host = uri.host
        if (host.isNullOrBlank()) {
            throw IOException("WebDAV URL is missing host")
        }
        requireNoHeaderInjection("host", host)
        if (scheme == "http" && !AiTranslateConfig.isLocalOrLanHost(host)) {
            throw IOException("WebDAV requires https:// for non-LAN hosts")
        }
        baseUri = uri
        val decodedBasePath = decodePath(uri.rawPath ?: "")
        basePathSegments = decodedBasePath.split('/').filter { it.isNotEmpty() }
    }

    private fun buildEncodedPath(relativePath: String, trailingSlash: Boolean): String {
        val relSegments = relativePath.replace('\\', '/')
            .split('/')
            .filter { it.isNotEmpty() && it != "." && it != ".." }
        val all = ArrayList<String>(basePathSegments.size + relSegments.size)
        all.addAll(basePathSegments)
        all.addAll(relSegments)
        if (all.isEmpty()) return "/"
        val joined = "/" + all.joinToString("/") { encodeSegment(it) }
        return if (trailingSlash) "$joined/" else joined
    }

    fun testConnection(remoteRootPath: String = "") {
        val rootPath = buildEncodedPath("", trailingSlash = true)
        val resp = request("PROPFIND", rootPath, mapOf("Depth" to "0", "Content-Type" to "application/xml; charset=utf-8"), PROPFIND_BODY.toByteArray(StandardCharsets.UTF_8), MAX_PROPFIND_BYTES)
        if (resp.statusCode == 401 || resp.statusCode == 403) {
            throw WebDavHttpException(resp.statusCode, "Authentication failed (HTTP ${resp.statusCode})")
        }
        if (resp.statusCode !in 200..299 && resp.statusCode != 207) {
            // Some servers reject PROPFIND at root but accept OPTIONS or subpath PROPFIND.
            val opt = request("OPTIONS", rootPath, emptyMap(), null, MAX_PROPFIND_BYTES)
            if (opt.statusCode == 401 || opt.statusCode == 403) {
                throw WebDavHttpException(opt.statusCode, "Authentication failed (HTTP ${opt.statusCode})")
            }
            if (opt.statusCode !in 200..299) {
                throw WebDavHttpException(resp.statusCode, "WebDAV server returned HTTP ${resp.statusCode}")
            }
        }
        val cleanRemote = normalizeRemotePath(remoteRootPath).trimStart('/')
        if (cleanRemote.isNotEmpty()) {
            ensureDirectory(cleanRemote)
        }
    }

    fun ensureDirectory(relativeDirPath: String) {
        val segments = relativeDirPath.replace('\\', '/')
            .split('/')
            .filter { it.isNotEmpty() && it != "." && it != ".." }
        if (segments.isEmpty()) return
        val built = StringBuilder()
        for (seg in segments) {
            if (built.isNotEmpty()) built.append('/')
            built.append(seg)
            val encoded = buildEncodedPath(built.toString(), trailingSlash = true)
            val resp = request("MKCOL", encoded, emptyMap(), null, MAX_PROPFIND_BYTES)
            if (resp.statusCode in listOf(200, 201, 204, 301, 405)) {
                continue
            }
            if (resp.statusCode == 401 || resp.statusCode == 403) {
                throw WebDavHttpException(resp.statusCode, "Authentication failed (HTTP ${resp.statusCode})")
            }
            // Some servers (e.g. Alist/Caddy/Nginx) return 409 or 400 when dir already exists; probe it.
            val check = request("PROPFIND", encoded, mapOf("Depth" to "0"), PROPFIND_BODY.toByteArray(StandardCharsets.UTF_8), MAX_PROPFIND_BYTES)
            if (check.statusCode == 207 || check.statusCode in 200..299) {
                continue
            }
            throw WebDavHttpException(resp.statusCode, "MKCOL $encoded failed (HTTP ${resp.statusCode})")
        }
    }

    fun listDirectory(relativeDirPath: String, parentRelPath: String = ""): List<WebDavEntry>? {
        val encoded = buildEncodedPath(relativeDirPath, trailingSlash = true)
        val resp = request(
            method = "PROPFIND",
            encodedPath = encoded,
            headers = mapOf(
                "Depth" to "1",
                "Content-Type" to "application/xml; charset=utf-8"
            ),
            body = PROPFIND_BODY.toByteArray(StandardCharsets.UTF_8),
            maxResponseBytes = MAX_PROPFIND_BYTES
        )
        if (resp.statusCode == 404) return null
        if (resp.statusCode == 401 || resp.statusCode == 403) {
            throw WebDavHttpException(resp.statusCode, "Authentication failed (HTTP ${resp.statusCode})")
        }
        if (resp.statusCode != 207 && resp.statusCode !in 200..299) {
            throw WebDavHttpException(resp.statusCode, "PROPFIND $encoded failed (HTTP ${resp.statusCode})")
        }
        return parsePropfindXml(resp.body, resp.effectivePath, parentRelPath)
    }

    fun download(relativeFilePath: String): ByteArray {
        val encoded = buildEncodedPath(relativeFilePath, trailingSlash = false)
        val resp = request("GET", encoded, emptyMap(), null, MAX_FILE_BYTES)
        if (resp.statusCode == 401 || resp.statusCode == 403) {
            throw WebDavHttpException(resp.statusCode, "Authentication failed (HTTP ${resp.statusCode})")
        }
        if (resp.statusCode !in 200..299) {
            throw WebDavHttpException(resp.statusCode, "GET $encoded failed (HTTP ${resp.statusCode})")
        }
        return resp.body
    }

    @JvmOverloads
    fun upload(
        relativeFilePath: String,
        data: ByteArray,
        expectedEtag: String? = null,
        createOnly: Boolean = false
    ): Pair<String?, String?> {
        val encoded = buildEncodedPath(relativeFilePath, trailingSlash = false)
        val headers = LinkedHashMap<String, String>()
        headers["Content-Type"] = "application/octet-stream"
        if (createOnly) {
            headers["If-None-Match"] = "*"
        } else if (isStrongEtag(expectedEtag)) {
            headers["If-Match"] = expectedEtag!!.trim()
        }
        val resp = request(
            method = "PUT",
            encodedPath = encoded,
            headers = headers,
            body = data,
            maxResponseBytes = MAX_PROPFIND_BYTES
        )
        if (resp.statusCode == 401 || resp.statusCode == 403) {
            throw WebDavHttpException(resp.statusCode, "Authentication failed (HTTP ${resp.statusCode})")
        }
        if (resp.statusCode !in 200..299) {
            throw WebDavHttpException(resp.statusCode, "PUT $encoded failed (HTTP ${resp.statusCode})")
        }
        return Pair(
            normalizeEtag(resp.firstHeader("etag")),
            resp.firstHeader("last-modified")?.trim()?.takeIf { it.isNotEmpty() && !containsHeaderInjectionChars(it) }
        )
    }

    private fun basicAuthHeader(): String? {
        if (username.isEmpty() && password.isEmpty()) return null
        val token = Base64.getEncoder().encodeToString("$username:$password".toByteArray(StandardCharsets.UTF_8))
        return "Basic $token"
    }

    internal fun buildDigestAuthHeader(challenge: String, method: String, requestUri: String): String? {
        if (!challenge.startsWith("Digest ", ignoreCase = true)) return null
        if (containsHeaderInjectionChars(challenge) ||
            containsHeaderInjectionChars(method) ||
            containsHeaderInjectionChars(requestUri) ||
            containsHeaderInjectionChars(username)
        ) {
            return null
        }
        val params = parseDigestParams(challenge.substring(7))
        val realm = params["realm"] ?: return null
        val nonce = params["nonce"] ?: return null
        val opaque = params["opaque"]
        if (containsHeaderInjectionChars(realm) ||
            containsHeaderInjectionChars(nonce) ||
            (opaque != null && containsHeaderInjectionChars(opaque))
        ) {
            return null
        }
        val rawAlgo = params["algorithm"]
        if (rawAlgo != null && containsHeaderInjectionChars(rawAlgo)) return null
        val algoNorm = rawAlgo?.trim()?.uppercase(Locale.ROOT) ?: "MD5"
        val (digestAlgo, canonicalAlgo) = when (algoNorm) {
            "MD5" -> "MD5" to "MD5"
            "SHA-256" -> "SHA-256" to "SHA-256"
            else -> return null
        }
        fun hashHex(input: String): String {
            val md = MessageDigest.getInstance(digestAlgo)
            return md.digest(input.toByteArray(StandardCharsets.UTF_8))
                .joinToString("") { "%02x".format(it) }
        }
        val ha1 = hashHex("$username:$realm:$password")
        val ha2 = hashHex("$method:$requestUri")
        val qopOptions = params["qop"]?.split(',')?.map { it.trim() }.orEmpty()
        val useAuthQop = qopOptions.any { it.equals("auth", ignoreCase = true) }
        val sb = StringBuilder("Digest ")
        sb.append("username=\"").append(escapeQuoted(username)).append("\", ")
        sb.append("realm=\"").append(escapeQuoted(realm)).append("\", ")
        sb.append("nonce=\"").append(escapeQuoted(nonce)).append("\", ")
        sb.append("uri=\"").append(escapeQuoted(requestUri)).append("\", ")
        if (useAuthQop) {
            val nc = "00000001"
            val cnonceBytes = ByteArray(8)
            nonceRng.nextBytes(cnonceBytes)
            val cnonce = cnonceBytes.joinToString("") { "%02x".format(it) }
            val response = hashHex("$ha1:$nonce:$nc:$cnonce:auth:$ha2")
            sb.append("qop=auth, nc=").append(nc).append(", cnonce=\"").append(cnonce).append("\", ")
            sb.append("response=\"").append(response).append("\"")
        } else {
            val response = hashHex("$ha1:$nonce:$ha2")
            sb.append("response=\"").append(response).append("\"")
        }
        if (params.containsKey("algorithm")) {
            sb.append(", algorithm=").append(canonicalAlgo)
        }
        if (!opaque.isNullOrEmpty()) {
            sb.append(", opaque=\"").append(escapeQuoted(opaque)).append("\"")
        }
        return sb.toString()
    }

    internal fun escapeQuoted(value: String): String {
        requireNoHeaderInjection("quoted parameter", value)
        return value.replace("\\", "\\\\").replace("\"", "\\\"")
    }

    private fun parseDigestParams(raw: String): Map<String, String> {
        val out = LinkedHashMap<String, String>()
        var i = 0
        val n = raw.length
        while (i < n) {
            while (i < n && (raw[i] == ',' || raw[i] == ' ' || raw[i] == '\t')) i++
            if (i >= n) break
            val keyStart = i
            while (i < n && raw[i] != '=' && raw[i] != ',') i++
            val key = raw.substring(keyStart, i).trim().lowercase(Locale.ROOT)
            if (i >= n || raw[i] != '=') {
                while (i < n && raw[i] != ',') i++
                continue
            }
            i++ // skip '='
            while (i < n && (raw[i] == ' ' || raw[i] == '\t')) i++
            val value = if (i < n && raw[i] == '"') {
                i++
                val sb = StringBuilder()
                while (i < n && raw[i] != '"') {
                    if (raw[i] == '\\' && i + 1 < n) {
                        i++
                    }
                    sb.append(raw[i])
                    i++
                }
                if (i < n && raw[i] == '"') i++
                sb.toString()
            } else {
                val valStart = i
                while (i < n && raw[i] != ',') i++
                raw.substring(valStart, i).trim()
            }
            if (key.isNotEmpty()) out[key] = value
        }
        return out
    }

    private fun request(
        method: String,
        encodedPath: String,
        headers: Map<String, String>,
        body: ByteArray?,
        maxResponseBytes: Int
    ): RawResponse {
        var currentUri = baseUri
        var currentPath = encodedPath
        var authHeader = basicAuthHeader()
        var digestTried = false
        var redirects = 0
        val maxAttempts = (MAX_REDIRECTS + 1) * 2

        for (attempt in 0 until maxAttempts) {
            val resp = executeOnce(currentUri, method, currentPath, headers, authHeader, body, maxResponseBytes)
            if (resp.statusCode == 401 && !digestTried && (username.isNotEmpty() || password.isNotEmpty())) {
                val wwwAuth = resp.headers["www-authenticate"]?.firstOrNull {
                    it.startsWith("Digest ", ignoreCase = true)
                }
                if (wwwAuth != null) {
                    val digest = buildDigestAuthHeader(wwwAuth, method, currentPath)
                    if (digest != null) {
                        digestTried = true
                        authHeader = digest
                        continue
                    }
                }
            }
            if (resp.statusCode in listOf(301, 302, 307, 308)) {
                val location = resp.firstHeader("location")?.trim()
                if (!location.isNullOrEmpty() && !containsHeaderInjectionChars(location) && redirects < MAX_REDIRECTS) {
                    val target = try {
                        currentUri.resolve(location)
                    } catch (_: Throwable) {
                        null
                    }
                    if (target != null && isSameOrigin(currentUri, target)) {
                        currentUri = target
                        currentPath = target.rawPath?.takeIf { it.isNotEmpty() } ?: "/"
                        if (!target.rawQuery.isNullOrEmpty()) {
                            currentPath = "$currentPath?${target.rawQuery}"
                        }
                        digestTried = false
                        authHeader = basicAuthHeader()
                        redirects++
                        continue
                    }
                }
            }
            return resp
        }
        throw IOException("Too many WebDAV redirects")
    }

    private fun isSameOrigin(a: URI, b: URI): Boolean {
        val schemeA = a.scheme?.lowercase(Locale.ROOT) ?: return false
        val schemeB = b.scheme?.lowercase(Locale.ROOT) ?: return false
        val hostA = a.host?.lowercase(Locale.ROOT) ?: return false
        val hostB = b.host?.lowercase(Locale.ROOT) ?: return false
        val portA = if (a.port > 0) a.port else if (schemeA == "https") 443 else 80
        val portB = if (b.port > 0) b.port else if (schemeB == "https") 443 else 80
        return schemeA == schemeB && hostA == hostB && portA == portB
    }

    internal fun validateRequestHeaders(
        method: String,
        requestTarget: String,
        hostHeader: String,
        authHeader: String?,
        extraHeaders: Map<String, String>
    ) {
        if (method.isEmpty() || ' ' in method || '\t' in method) {
            throw IOException("Invalid WebDAV HTTP method")
        }
        requireNoHeaderInjection("method", method)
        if (requestTarget.isEmpty() || ' ' in requestTarget || '\t' in requestTarget) {
            throw IOException("Invalid WebDAV request target")
        }
        requireNoHeaderInjection("request target", requestTarget)
        if (hostHeader.isEmpty()) {
            throw IOException("Invalid WebDAV host header")
        }
        requireNoHeaderInjection("host header", hostHeader)
        if (authHeader != null) {
            requireNoHeaderInjection("authorization header", authHeader)
        }
        for ((k, v) in extraHeaders) {
            if (k.isEmpty() || containsHeaderInjectionChars(k) || ':' in k || ' ' in k || '\t' in k) {
                throw IOException("Invalid WebDAV header name")
            }
            requireNoHeaderInjection("header '$k'", v)
        }
    }

    private fun executeOnce(
        uri: URI,
        method: String,
        requestTarget: String,
        extraHeaders: Map<String, String>,
        authHeader: String?,
        body: ByteArray?,
        maxResponseBytes: Int
    ): RawResponse {
        val scheme = uri.scheme.lowercase(Locale.ROOT)
        val isHttps = scheme == "https"
        val host = uri.host
        val defaultPort = if (isHttps) 443 else 80
        val port = if (uri.port > 0) uri.port else defaultPort
        val hostHeader = if (port == defaultPort) host else "$host:$port"
        validateRequestHeaders(method, requestTarget, hostHeader, authHeader, extraHeaders)

        val socket = openSocket(host, port, isHttps)
        activeSocket.set(socket)
        if (cancelled.get()) {
            activeSocket.compareAndSet(socket, null)
            try {
                socket.close()
            } catch (_: Throwable) {
            }
            throw IOException("WebDAV request cancelled")
        }
        try {
            socket.use { sock ->
                sock.soTimeout = readTimeoutMs
                val out = BufferedOutputStream(sock.getOutputStream())
                val req = StringBuilder()
                req.append(method).append(' ').append(requestTarget).append(" HTTP/1.1\r\n")
                req.append("Host: ").append(hostHeader).append("\r\n")
                req.append("User-Agent: ElfHub-WebDAV/1.0\r\n")
                req.append("Connection: close\r\n")
                req.append("Accept-Encoding: identity\r\n")
                if (authHeader != null) {
                    req.append("Authorization: ").append(authHeader).append("\r\n")
                }
                for ((k, v) in extraHeaders) {
                    req.append(k).append(": ").append(v).append("\r\n")
                }
                val payload = body ?: ByteArray(0)
                if (body != null || method == "PUT" || method == "PROPFIND") {
                    req.append("Content-Length: ").append(payload.size).append("\r\n")
                }
                req.append("\r\n")
                out.write(req.toString().toByteArray(StandardCharsets.ISO_8859_1))
                if (payload.isNotEmpty()) {
                    out.write(payload)
                }
                out.flush()

                val input = BufferedInputStream(sock.getInputStream())
                var statusLine = readAsciiLine(input) ?: throw EOFException("Empty HTTP response")
                // Skip 100 Continue interim status responses if sent by server.
                while (statusLine.startsWith("HTTP/1.1 100", ignoreCase = true) ||
                    statusLine.startsWith("HTTP/1.0 100", ignoreCase = true)
                ) {
                    while (true) {
                        val hdr = readAsciiLine(input) ?: throw EOFException("Truncated 100 Continue response")
                        if (hdr.isEmpty()) break
                    }
                    statusLine = readAsciiLine(input) ?: throw EOFException("Empty HTTP response after 100 Continue")
                }
                val parts = statusLine.split(' ', limit = 3)
                if (parts.size < 2) throw IOException("Malformed HTTP status line: $statusLine")
                val code = parts[1].toIntOrNull() ?: throw IOException("Invalid HTTP status code: $statusLine")
                val reason = parts.getOrNull(2).orEmpty()

                val respHeaders = LinkedHashMap<String, MutableList<String>>()
                var headerCount = 0
                while (true) {
                    val line = readAsciiLine(input) ?: break
                    if (line.isEmpty()) break
                    if (++headerCount > 256) throw IOException("Too many HTTP response headers")
                    val colon = line.indexOf(':')
                    if (colon <= 0) continue
                    val key = line.substring(0, colon).trim().lowercase(Locale.ROOT)
                    val value = line.substring(colon + 1).trim()
                    respHeaders.getOrPut(key) { mutableListOf() }.add(value)
                }

                val respBody = if (method == "HEAD" || code == 204 || code == 304) {
                    ByteArray(0)
                } else {
                    val transferEncoding = respHeaders["transfer-encoding"]?.joinToString(",").orEmpty()
                    val contentLength = respHeaders["content-length"]?.firstOrNull()?.toLongOrNull()
                    when {
                        transferEncoding.contains("chunked", ignoreCase = true) -> readChunkedBody(input, maxResponseBytes)
                        contentLength != null -> readFixedBody(input, contentLength, maxResponseBytes)
                        else -> readToEof(input, maxResponseBytes)
                    }
                }
                return RawResponse(code, reason, respHeaders, respBody, requestTarget)
            }
        } finally {
            activeSocket.compareAndSet(socket, null)
        }
    }

    private fun openSocket(host: String, port: Int, isHttps: Boolean): Socket {
        val raw = Socket()
        raw.connect(InetSocketAddress(host, port), connectTimeoutMs)
        if (!isHttps) return raw
        return try {
            val sslFactory = SSLSocketFactory.getDefault() as SSLSocketFactory
            val ssl = sslFactory.createSocket(raw, host, port, true) as SSLSocket
            ssl.soTimeout = connectTimeoutMs
            try {
                if (!isIpLiteral(host)) {
                    val params = ssl.sslParameters
                    params.serverNames = listOf(SNIHostName(host))
                    ssl.sslParameters = params
                }
            } catch (_: Throwable) {
            }
            ssl.startHandshake()
            if (!HttpsURLConnection.getDefaultHostnameVerifier().verify(host, ssl.session)) {
                ssl.close()
                throw IOException("TLS hostname verification failed for $host")
            }
            ssl
        } catch (t: Throwable) {
            try {
                raw.close()
            } catch (_: Throwable) {
            }
            if (t is IOException) throw t else throw IOException("TLS connection failed: ${t.message}", t)
        }
    }

    private fun isIpLiteral(host: String): Boolean {
        if (host.contains(':')) return true
        return host.all { it in '0'..'9' || it == '.' }
    }

    private fun readAsciiLine(input: InputStream): String? {
        val buf = ByteArrayOutputStream(128)
        var gotAny = false
        while (true) {
            val b = input.read()
            if (b < 0) return if (!gotAny) null else buf.toString("ISO-8859-1")
            gotAny = true
            if (b == '\n'.code) break
            if (b != '\r'.code) {
                if (buf.size() >= 16_384) throw IOException("HTTP header line too long")
                buf.write(b)
            }
        }
        return buf.toString("ISO-8859-1")
    }

    private fun readFixedBody(input: InputStream, length: Long, maxBytes: Int): ByteArray {
        if (length < 0) throw IOException("Negative Content-Length: $length")
        if (length > maxBytes) throw IOException("Response exceeds size limit ($length > $maxBytes)")
        val total = length.toInt()
        val out = ByteArray(total)
        var off = 0
        while (off < total) {
            val n = input.read(out, off, total - off)
            if (n < 0) throw EOFException("Truncated HTTP body ($off/$total)")
            off += n
        }
        return out
    }

    internal fun readChunkedBody(input: InputStream, maxBytes: Int): ByteArray {
        val out = ByteArrayOutputStream()
        val tmp = ByteArray(8192)
        while (true) {
            val sizeLine = readAsciiLine(input) ?: throw EOFException("Truncated chunked body")
            val chunkSize = sizeLine.substringBefore(';').trim().toIntOrNull(16)
                ?: throw IOException("Malformed chunk size: $sizeLine")
            if (chunkSize < 0) throw IOException("Negative chunk size")
            if (chunkSize == 0) {
                while (true) {
                    val trailer = readAsciiLine(input) ?: break
                    if (trailer.isEmpty()) break
                }
                break
            }
            if (out.size().toLong() + chunkSize.toLong() > maxBytes.toLong()) {
                throw IOException("Chunked response exceeds size limit ($maxBytes)")
            }
            var remaining = chunkSize
            while (remaining > 0) {
                val n = input.read(tmp, 0, minOf(remaining, tmp.size))
                if (n < 0) throw EOFException("Truncated chunk data")
                out.write(tmp, 0, n)
                remaining -= n
            }
            // Consume CRLF after chunk payload
            readAsciiLine(input)
        }
        return out.toByteArray()
    }

    private fun readToEof(input: InputStream, maxBytes: Int): ByteArray {
        val out = ByteArrayOutputStream()
        val tmp = ByteArray(8192)
        while (true) {
            val n = input.read(tmp)
            if (n < 0) break
            if (out.size().toLong() + n.toLong() > maxBytes.toLong()) {
                throw IOException("Response exceeds size limit ($maxBytes)")
            }
            out.write(tmp, 0, n)
        }
        return out.toByteArray()
    }
}
