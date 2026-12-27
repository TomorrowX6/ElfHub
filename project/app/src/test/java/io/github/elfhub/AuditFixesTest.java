package io.github.elfhub;

import android.content.Context;

import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.annotation.Config;
import org.robolectric.annotation.ConscryptMode;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;

import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotEquals;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;
import static org.junit.Assert.fail;

@RunWith(RobolectricTestRunner.class)
@Config(sdk = {33})
@ConscryptMode(ConscryptMode.Mode.OFF)
public class AuditFixesTest {
    private Context context;
    private File tempRoot;

    @Before
    public void setUp() throws Exception {
        context = RuntimeEnvironment.getApplication();
        LinkedGameStorage.clearAllForTest(context);
        GameList.INSTANCE.invalidateScanCache(context);
        tempRoot = Files.createTempDirectory("elfhub_audit_fixes").toFile();
        deleteRecursively(AppStorage.INSTANCE.gamesDir(context));
    }

    @After
    public void tearDown() {
        AppStorage.INSTANCE.endCacheClear();
        LinkedGameStorage.clearAllForTest(context);
        GameList.INSTANCE.invalidateScanCache(context);
        deleteRecursively(AppStorage.INSTANCE.gamesDir(context));
        deleteRecursively(tempRoot);
    }

    private static void deleteRecursively(File f) {
        if (f == null || !f.exists()) return;
        File[] children = f.listFiles();
        if (children != null) {
            for (File c : children) deleteRecursively(c);
        }
        f.delete();
    }

    private static void writeBytes(File f, byte[] data) throws Exception {
        File p = f.getParentFile();
        if (p != null && !p.isDirectory()) p.mkdirs();
        try (FileOutputStream fos = new FileOutputStream(f)) {
            fos.write(data);
        }
    }

    private static void createSyntheticCustomAi6Game(File dir, String title) throws Exception {
        dir.mkdirs();
        writeBytes(new File(dir, "AI6WIN.exe"), new byte[]{0x4D, 0x5A, (byte) 0x90, 0x00});
        writeBytes(new File(dir, "mes.arc"), new byte[64]);
        writeBytes(
                new File(dir, "AI6WIN.INI"),
                ("[Script]\nStartUp=start.mes\nTITLE=" + title + "\n").getBytes(StandardCharsets.UTF_8)
        );
    }

    // --- ELF-05: isLocalOrLanHost IPv6 & IPv4 validation ---

    @Test
    public void elf05_isLocalOrLanHostRejectsPublicDomainsAndAcceptsValidLocalIps() {
        // Public domains starting with fc/fd/fe80 or numeric prefixes must NOT be misclassified as LAN.
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost("fcdn.example.com"));
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost("fd-api.example.com"));
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost("fc.example.com"));
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost("fe80.example.com"));
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost("fe80:not-ipv6"));
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost("fc00::evil.com"));
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost("fc::1"));
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost("10.example.com"));
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost("127.example.com"));
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost("192.168.example.com"));
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost("172.32.0.1"));
        assertFalse(AiTranslateConfig.INSTANCE.isLocalOrLanHost(""));

        // Legitimate local / LAN hosts and IPv6 ULA/link-local literals remain allowed.
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("localhost"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("dev.localhost"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("nas.local"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("router.lan"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("127.0.0.1"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("10.0.0.5"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("192.168.1.50"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("172.16.0.1"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("172.31.255.254"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("::1"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("[::1]"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("fc00::1"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("[fc00::1]"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("fd12:3456:789a::1"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("fe80::1"));
        assertTrue(AiTranslateConfig.INSTANCE.isLocalOrLanHost("[FE80::A00:27FF:FE4E:66A1]"));

        try {
            OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("http://fcdn.example.com/v1");
            fail("Expected cleartext HTTP to fcdn.example.com to be rejected");
        } catch (Throwable expected) {
            assertTrue(expected instanceof OpenAiTranslateClient.TranslateException);
            assertNotNull(expected.getMessage());
        }
    }

    // --- ELF-08: readChunkedBody signed 32-bit int overflow ---

    @Test
    public void elf08_readChunkedBodyRejectsSignedIntOverflow() throws Exception {
        WebDavClient client = new WebDavClient("http://127.0.0.1:8080/dav", "u", "p", 8000, 25000);
        // Chunk 1 writes 1 byte; Chunk 2 declares 0x7fffffff bytes.
        // 1 + 0x7fffffff overflows 32-bit signed int to -2147483648, which must NOT bypass maxBytes.
        byte[] malicious = "1\r\na\r\n7fffffff\r\n".getBytes(StandardCharsets.ISO_8859_1);
        try {
            client.readChunkedBody$app_debug(new ByteArrayInputStream(malicious), 1024);
            fail("Expected IOException for chunked size overflow");
        } catch (Throwable expected) {
            assertTrue("Expected IOException, got " + expected, expected instanceof IOException);
            assertTrue("Unexpected message: " + expected.getMessage(),
                    expected.getMessage().contains("exceeds size limit"));
        }

        // Valid chunked payload continues to decode normally.
        byte[] valid = "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n".getBytes(StandardCharsets.ISO_8859_1);
        assertArrayEquals(
                "hello world".getBytes(StandardCharsets.UTF_8),
                client.readChunkedBody$app_debug(new ByteArrayInputStream(valid), 1024)
        );
    }

    // --- ELF-09 & Cross-Repo Hardening: HTTPS enforcement, CRLF/NUL rejection, redirect + Digest ---

    @Test
    public void elf09_webDavEnforcesHttpsForNonLanHosts() throws Exception {
        for (String badUrl : new String[]{
                "http://dav.example.com/files",
                "http://fcdn.example.com/dav",
                "http://8.8.8.8/dav"
        }) {
            try {
                new WebDavClient(badUrl, "elf", "s3cr3t", 8000, 25000);
                fail("Expected IOException rejecting non-LAN HTTP URL: " + badUrl);
            } catch (Throwable expected) {
                assertTrue("Expected IOException, got " + expected, expected instanceof IOException);
                assertTrue(expected.getMessage().contains("https://"));
            }
        }

        // Localhost, LAN IPv4/IPv6, .local, and public HTTPS must all succeed.
        new WebDavClient("http://127.0.0.1:8080/dav", "elf", "s3cr3t", 8000, 25000);
        new WebDavClient("http://localhost:8080/dav", "elf", "s3cr3t", 8000, 25000);
        new WebDavClient("http://192.168.1.20:5005/dav", "elf", "s3cr3t", 8000, 25000);
        new WebDavClient("http://[::1]:8080/dav", "elf", "s3cr3t", 8000, 25000);
        new WebDavClient("http://nas.local/dav", "elf", "s3cr3t", 8000, 25000);
        new WebDavClient("https://dav.example.com/dav", "elf", "s3cr3t", 8000, 25000);
    }

    @Test
    public void elf09_webDavRejectsCrlfAndNulInEtagsDigestAndRequestHeaders() throws Exception {
        // ETag validation
        assertTrue(WebDavClient.isStrongEtag("\"abc-1\""));
        assertFalse(WebDavClient.isStrongEtag("\"abc\"\r\nX-Inject: 1"));
        assertFalse(WebDavClient.isStrongEtag("\"abc\"\n"));
        assertFalse(WebDavClient.isStrongEtag("\"abc\u0000\""));
        assertNull(WebDavClient.Companion.normalizeEtag$app_debug("\"abc\r\nX-Inject: 1\""));
        assertNull(WebDavClient.Companion.normalizeEtag$app_debug("\"abc\u0000\""));
        assertEquals("\"abc\"", WebDavClient.Companion.normalizeEtag$app_debug("\n  \"abc\"  \n"));

        WebDavClient client = new WebDavClient("http://127.0.0.1:8080/dav", "elf", "s3cr3t", 8000, 25000);

        // escapeQuoted rejects control characters
        for (String bad : new String[]{"a\r\nb", "a\nb", "a\u0000b"}) {
            try {
                client.escapeQuoted$app_debug(bad);
                fail("Expected IOException for control char in escapeQuoted");
            } catch (Throwable expected) {
                assertTrue("Expected IOException, got " + expected, expected instanceof IOException);
                assertNotNull(expected.getMessage());
            }
        }

        // Digest builder strictly allowlists algorithm and rejects CRLF/NUL in parameters
        assertNull(client.buildDigestAuthHeader$app_debug(
                "Digest realm=\"r\", nonce=\"n\", algorithm=MD5\r\nX-Evil: 1", "GET", "/dav/a"));
        assertNull(client.buildDigestAuthHeader$app_debug(
                "Digest realm=\"r\", nonce=\"n\", algorithm=MD5-sess", "GET", "/dav/a"));
        assertNull(client.buildDigestAuthHeader$app_debug(
                "Digest realm=\"r\", nonce=\"n\", algorithm=SHA-512", "GET", "/dav/a"));
        assertNull(client.buildDigestAuthHeader$app_debug(
                "Digest realm=\"r\r\nX-Evil: 1\", nonce=\"n\"", "GET", "/dav/a"));
        assertNull(client.buildDigestAuthHeader$app_debug(
                "Digest realm=\"r\", nonce=\"n\u0000x\"", "GET", "/dav/a"));
        assertNull(client.buildDigestAuthHeader$app_debug(
                "Digest realm=\"r\", nonce=\"n\", opaque=\"op\n1\"", "GET", "/dav/a"));

        String validDigest = client.buildDigestAuthHeader$app_debug(
                "Digest realm=\"ElfTest\", nonce=\"abc123\", qop=\"auth\", algorithm=sha-256",
                "GET", "/dav/a");
        assertNotNull(validDigest);
        assertTrue(validDigest.contains("algorithm=SHA-256"));
        assertFalse(validDigest.contains("\r") || validDigest.contains("\n"));

        // Central executeOnce header validator rejects CRLF/NUL in every field
        Map<String, String> okHeaders = Collections.singletonMap("Depth", "1");
        client.validateRequestHeaders$app_debug("PROPFIND", "/dav/", "127.0.0.1:8080", "Basic dGVzdA==", okHeaders);

        assertHeaderValidationFails(client, "GET\r\nEvil: 1", "/dav/", "127.0.0.1", null, okHeaders);
        assertHeaderValidationFails(client, "GET", "/dav/\r\nX-Evil: 1", "127.0.0.1", null, okHeaders);
        assertHeaderValidationFails(client, "GET", "/dav/", "127.0.0.1\r\nX-Evil: 1", null, okHeaders);
        assertHeaderValidationFails(client, "GET", "/dav/", "127.0.0.1", "Basic abc\r\nX-Evil: 1", okHeaders);
        assertHeaderValidationFails(client, "GET", "/dav/", "127.0.0.1", null,
                Collections.singletonMap("X-Test", "val\r\nInjected: 1"));
        assertHeaderValidationFails(client, "GET", "/dav/", "127.0.0.1", null,
                Collections.singletonMap("X-Bad\nName", "val"));
        assertHeaderValidationFails(client, "GET", "/dav/", "127.0.0.1", null,
                Collections.singletonMap("X-Null", "val\u0000x"));
    }

    private static void assertHeaderValidationFails(
            WebDavClient client,
            String method,
            String target,
            String host,
            String auth,
            Map<String, String> headers
    ) {
        try {
            client.validateRequestHeaders$app_debug(method, target, host, auth, headers);
            fail("Expected IOException for injected header field");
        } catch (Throwable expected) {
            assertTrue("Expected IOException, got " + expected, expected instanceof IOException);
            assertNotNull(expected.getMessage());
        }
    }

    @Test
    public void elf09_sameOriginRedirectResetsDigestAuthAndReauthenticatesTargetUri() throws Exception {
        final AtomicInteger requestCount = new AtomicInteger(0);
        final AtomicReference<String> finalDigestUri = new AtomicReference<>();
        final AtomicReference<Boolean> finalDigestVerified = new AtomicReference<>(false);
        final ServerSocket server = new ServerSocket(0, 8, InetAddress.getByName("127.0.0.1"));
        Thread worker = new Thread(() -> {
            try {
                for (int i = 0; i < 6; i++) {
                    try (Socket sock = server.accept()) {
                        BufferedInputStream in = new BufferedInputStream(sock.getInputStream());
                        BufferedOutputStream out = new BufferedOutputStream(sock.getOutputStream());
                        String reqLine = readAsciiLine(in);
                        if (reqLine == null) continue;
                        String[] parts = reqLine.split(" ");
                        String method = parts[0];
                        String target = parts[1];
                        Map<String, String> headers = new LinkedHashMap<>();
                        while (true) {
                            String line = readAsciiLine(in);
                            if (line == null || line.isEmpty()) break;
                            int colon = line.indexOf(':');
                            if (colon > 0) {
                                headers.put(line.substring(0, colon).trim().toLowerCase(Locale.ROOT),
                                        line.substring(colon + 1).trim());
                            }
                        }
                        requestCount.incrementAndGet();
                        String auth = headers.get("authorization");
                        if ("/old/save.dat".equals(target)) {
                            if (auth == null || !auth.startsWith("Digest ")) {
                                sendRaw(out, 401, "Unauthorized",
                                        Collections.singletonMap(
                                                "WWW-Authenticate",
                                                "Digest realm=\"ElfTest\", nonce=\"nonce-old\", qop=\"auth\", algorithm=SHA-256"),
                                        new byte[0]);
                            } else if (verifySha256Digest(auth, method, "/old/save.dat", "elf", "s3cr3t", "ElfTest", "nonce-old")) {
                                sendRaw(out, 307, "Temporary Redirect",
                                        Collections.singletonMap("Location", "/new/save.dat"),
                                        new byte[0]);
                            } else {
                                sendRaw(out, 403, "Forbidden", Collections.emptyMap(), new byte[0]);
                            }
                        } else if ("/new/save.dat".equals(target)) {
                            if (auth == null || !auth.startsWith("Digest ")) {
                                sendRaw(out, 401, "Unauthorized",
                                        Collections.singletonMap(
                                                "WWW-Authenticate",
                                                "Digest realm=\"ElfTest\", nonce=\"nonce-new\", qop=\"auth\", algorithm=SHA-256"),
                                        new byte[0]);
                            } else {
                                Map<String, String> dp = parseSimpleDigest(auth);
                                finalDigestUri.set(dp.get("uri"));
                                boolean ok = verifySha256Digest(auth, method, "/new/save.dat", "elf", "s3cr3t", "ElfTest", "nonce-new");
                                finalDigestVerified.set(ok);
                                if (ok) {
                                    sendRaw(out, 200, "OK", Collections.emptyMap(),
                                            "redirect-digest-ok".getBytes(StandardCharsets.UTF_8));
                                    break;
                                } else {
                                    sendRaw(out, 401, "Unauthorized",
                                            Collections.singletonMap(
                                                    "WWW-Authenticate",
                                                    "Digest realm=\"ElfTest\", nonce=\"nonce-new\", qop=\"auth\", algorithm=SHA-256"),
                                            new byte[0]);
                                }
                            }
                        }
                    }
                }
            } catch (Throwable ignored) {
            }
        });
        worker.setDaemon(true);
        worker.start();
        try {
            WebDavClient client = new WebDavClient(
                    "http://127.0.0.1:" + server.getLocalPort() + "/old",
                    "elf",
                    "s3cr3t",
                    8000,
                    25000
            );
            byte[] body = client.download("save.dat");
            assertArrayEquals("redirect-digest-ok".getBytes(StandardCharsets.UTF_8), body);
            assertEquals("/new/save.dat", finalDigestUri.get());
            assertEquals(Boolean.TRUE, finalDigestVerified.get());
            assertEquals(4, requestCount.get());
        } finally {
            server.close();
            worker.join(2000L);
        }
    }

    private static String sha256Hex(String input) throws Exception {
        byte[] d = MessageDigest.getInstance("SHA-256").digest(input.getBytes(StandardCharsets.UTF_8));
        StringBuilder sb = new StringBuilder(d.length * 2);
        for (byte b : d) sb.append(String.format(Locale.ROOT, "%02x", b));
        return sb.toString();
    }

    private static Map<String, String> parseSimpleDigest(String header) {
        Map<String, String> map = new LinkedHashMap<>();
        String body = header.substring("Digest ".length());
        for (String part : body.split(",")) {
            int eq = part.indexOf('=');
            if (eq <= 0) continue;
            String k = part.substring(0, eq).trim().toLowerCase(Locale.ROOT);
            String v = part.substring(eq + 1).trim();
            if (v.startsWith("\"") && v.endsWith("\"") && v.length() >= 2) {
                v = v.substring(1, v.length() - 1);
            }
            map.put(k, v);
        }
        return map;
    }

    private static boolean verifySha256Digest(
            String auth, String method, String expectedUri, String user, String pass, String realm, String nonce
    ) throws Exception {
        Map<String, String> p = parseSimpleDigest(auth);
        if (!expectedUri.equals(p.get("uri")) || !nonce.equals(p.get("nonce"))) return false;
        String ha1 = sha256Hex(user + ":" + realm + ":" + pass);
        String ha2 = sha256Hex(method + ":" + expectedUri);
        String expectedResp = sha256Hex(ha1 + ":" + nonce + ":" + p.get("nc") + ":" + p.get("cnonce") + ":auth:" + ha2);
        return expectedResp.equalsIgnoreCase(p.get("response"));
    }

    private static String readAsciiLine(BufferedInputStream in) throws IOException {
        ByteArrayOutputStream buf = new ByteArrayOutputStream();
        boolean any = false;
        while (true) {
            int b = in.read();
            if (b < 0) return any ? buf.toString("ISO-8859-1") : null;
            any = true;
            if (b == '\n') break;
            if (b != '\r') buf.write(b);
        }
        return buf.toString("ISO-8859-1");
    }

    private static void sendRaw(
            BufferedOutputStream out, int code, String reason, Map<String, String> headers, byte[] body
    ) throws IOException {
        StringBuilder sb = new StringBuilder();
        sb.append("HTTP/1.1 ").append(code).append(' ').append(reason).append("\r\n");
        sb.append("Content-Length: ").append(body.length).append("\r\n");
        sb.append("Connection: close\r\n");
        for (Map.Entry<String, String> e : headers.entrySet()) {
            sb.append(e.getKey()).append(": ").append(e.getValue()).append("\r\n");
        }
        sb.append("\r\n");
        out.write(sb.toString().getBytes(StandardCharsets.ISO_8859_1));
        if (body.length > 0) out.write(body);
        out.flush();
    }

    // --- ELF-01 & ELF-02: Custom import disambiguation, running guard, managed overwrite, linked disallow ---

    @Test
    public void elf01_nonCatalogCjkImportsIncludeHashAndDisambiguateExistingDirs() throws Exception {
        File gamesDir = AppStorage.INSTANCE.gamesDir(context);
        File stagedA = new File(tempRoot, "stageA");
        File stagedB = new File(tempRoot, "stageB");
        createSyntheticCustomAi6Game(stagedA, "Custom Alpha");
        createSyntheticCustomAi6Game(stagedB, "Custom Beta");

        InstallManager.ResolvedImportTarget targetA = InstallManager.INSTANCE.resolveImportTarget$app_debug(
                context, gamesDir, stagedA, ElfEngine.AI6WIN,
                Collections.singletonList("中文同人游戏甲_v1.zip"), null);
        InstallManager.ResolvedImportTarget targetB = InstallManager.INSTANCE.resolveImportTarget$app_debug(
                context, gamesDir, stagedB, ElfEngine.AI6WIN,
                Collections.singletonList("中文同人游戏乙_v1.zip"), null);

        assertTrue(targetA.getDestFolderName().startsWith("imported_v1_"));
        assertTrue(targetB.getDestFolderName().startsWith("imported_v1_"));
        assertNotEquals("Distinct CJK names must not collide after ASCII stripping",
                targetA.getDestFolderName(), targetB.getDestFolderName());
        assertNotEquals(targetA.getGameId(), targetB.getGameId());

        // Pure CJK names with zero ASCII characters also get distinct hashed directories.
        InstallManager.ResolvedImportTarget pureCjkA = InstallManager.INSTANCE.resolveImportTarget$app_debug(
                context, gamesDir, stagedA, ElfEngine.AI6WIN,
                Collections.singletonList("純日本語タイトル甲.zip"), null);
        InstallManager.ResolvedImportTarget pureCjkB = InstallManager.INSTANCE.resolveImportTarget$app_debug(
                context, gamesDir, stagedB, ElfEngine.AI6WIN,
                Collections.singletonList("純日本語タイトル乙.zip"), null);
        assertTrue(pureCjkA.getDestFolderName().startsWith("imported_"));
        assertNotEquals(pureCjkA.getDestFolderName(), pureCjkB.getDestFolderName());

        // Re-importing the exact same name without explicit targetGameId disambiguates with _2, _3.
        assertTrue(new File(gamesDir, targetA.getDestFolderName()).mkdirs());
        InstallManager.ResolvedImportTarget targetA2 = InstallManager.INSTANCE.resolveImportTarget$app_debug(
                context, gamesDir, stagedA, ElfEngine.AI6WIN,
                Collections.singletonList("中文同人游戏甲_v1.zip"), null);
        assertEquals(targetA.getDestFolderName() + "_2", targetA2.getDestFolderName());

        assertTrue(new File(gamesDir, targetA2.getDestFolderName()).mkdirs());
        InstallManager.ResolvedImportTarget targetA3 = InstallManager.INSTANCE.resolveImportTarget$app_debug(
                context, gamesDir, stagedA, ElfEngine.AI6WIN,
                Collections.singletonList("中文同人游戏甲_v1.zip"), null);
        assertEquals(targetA.getDestFolderName() + "_3", targetA3.getDestFolderName());

        // Running-game guard matches direct dest folder, custom hashed ID, and legacy custom ID.
        String folder = targetA.getDestFolderName();
        String newCustomId = GameList.INSTANCE.buildCustomGameId$app_debug(folder);
        String legacyCustomId = GameList.INSTANCE.buildLegacyCustomGameId$app_debug(folder);
        assertTrue(InstallManager.INSTANCE.matchesRunningGameId$app_debug(folder, null, folder));
        assertTrue(InstallManager.INSTANCE.matchesRunningGameId$app_debug(newCustomId, null, folder));
        assertTrue(InstallManager.INSTANCE.matchesRunningGameId$app_debug(legacyCustomId, null, folder));
        assertFalse(InstallManager.INSTANCE.matchesRunningGameId$app_debug("custom_other_12345678", null, folder));
    }

    @Test
    public void elf02_reimportingManagedCustomGameTargetsExistingTopDirAndRejectsLinkedCustom() throws Exception {
        File gamesDir = AppStorage.INSTANCE.gamesDir(context);

        // 1. Managed custom game (even with nested subfolder) must resolve to its real top-level folder name.
        File existingTopDir = new File(gamesDir, "imported_mycustom_11223344");
        File nestedRoot = new File(existingTopDir, "GameData");
        createSyntheticCustomAi6Game(nestedRoot, "My Unique Custom Game");

        List<InstalledGame> scanned = GameList.INSTANCE.scanAll(context, GameSortMode.CATALOG);
        InstalledGame managedCustom = null;
        for (InstalledGame g : scanned) {
            if (g.getEntry().getId().startsWith("custom_") && !g.isLinked()) {
                managedCustom = g;
                break;
            }
        }
        assertNotNull("Expected managed custom game to be discovered", managedCustom);
        String managedId = managedCustom.getEntry().getId();

        File replacementStage = new File(tempRoot, "replacement");
        createSyntheticCustomAi6Game(replacementStage, "My Unique Custom Game v2");

        InstallManager.ResolvedImportTarget resolvedManaged = InstallManager.INSTANCE.resolveImportTarget$app_debug(
                context, gamesDir, replacementStage, ElfEngine.AI6WIN,
                Collections.singletonList("replacement.zip"), managedId);
        assertEquals("imported_mycustom_11223344", resolvedManaged.getDestFolderName());
        assertEquals(managedId, resolvedManaged.getGameId());
        assertFalse("Must never target a double-prefixed custom_* directory",
                resolvedManaged.getDestFolderName().startsWith("custom_"));

        // 2. Linked external custom game must refuse managed overwrite under custom_* with clean error.
        File externalCustomDir = new File(tempRoot, "external_sd/MyLinkedCustom");
        createSyntheticCustomAi6Game(externalCustomDir, "Linked Custom Title");
        LinkApplyResult linkRes = LinkedGameStorage.INSTANCE.linkDirectory(context, externalCustomDir, null);
        assertNull("Expected external link to succeed", linkRes.getError());
        GameList.INSTANCE.invalidateScanCache(context);

        InstalledGame linkedCustom = null;
        for (InstalledGame g : GameList.INSTANCE.scanAll(context, GameSortMode.CATALOG)) {
            if (g.getEntry().getId().startsWith("custom_") && g.isLinked()) {
                linkedCustom = g;
                break;
            }
        }
        assertNotNull("Expected linked custom game to be discovered", linkedCustom);
        String linkedId = linkedCustom.getEntry().getId();

        try {
            InstallManager.INSTANCE.resolveImportTarget$app_debug(
                    context, gamesDir, replacementStage, ElfEngine.AI6WIN,
                    Collections.singletonList("replacement.zip"), linkedId);
            fail("Expected IOException rejecting managed overwrite of linked custom game");
        } catch (Throwable expected) {
            assertTrue("Expected IOException, got " + expected, expected instanceof IOException);
            assertNotNull(expected.getMessage());
            assertFalse(expected.getMessage().trim().isEmpty());
        }
        assertFalse(new File(gamesDir, linkedId).exists());
    }

    // --- ELF-04: FloatingTranslatorOverlay.destroy() returns joinable flush thread ---

    @Test
    public void elf04_overlayDestroyReturnsJoinableFlushThreadThatPersistsCache() throws Exception {
        String gameKey = "elf04_flush_join_" + System.nanoTime();
        AiTranslateCache.Companion.clear(context, gameKey);
        try {
            AiTranslateCache cache = AiTranslateCache.Companion.open(context, gameKey);
            cache.put("おはよう", "简体中文", "", "早上好");
            AiTranslateConfig.EffectiveConfig eff = new AiTranslateConfig.EffectiveConfig(
                    1L, gameKey, true, AiTranslateConfig.MODE_INJECT,
                    "http://127.0.0.1:11434/v1", "k", "m",
                    AiTranslateConfig.SOURCE_AUTO, AiTranslateConfig.DEFAULT_TARGET_LANG,
                    "", "", 2, 10, 0.2, true, false, 15, 80, -1f, -1f, 8, false
            );
            FloatingTranslatorOverlay overlay = new FloatingTranslatorOverlay(new ElfGameActivity());
            overlay.configureForTest$app_debug(eff, cache);

            Thread flushThread = overlay.destroy();
            assertNotNull("destroy() should return cache flush thread when cache is active", flushThread);
            flushThread.join(2000L);
            assertFalse("Flush thread should finish promptly", flushThread.isAlive());
            assertNull("Second destroy() call should be a no-op returning null", overlay.destroy());

            AiTranslateCache reopened = AiTranslateCache.Companion.open(context, gameKey);
            assertEquals("早上好", reopened.get("おはよう", "简体中文", ""));
        } finally {
            AiTranslateCache.Companion.clear(context, gameKey);
        }
    }

    // --- ELF-07: App-wide cache-clear lock coordination ---

    @Test
    public void elf07_appStorageCacheClearLockGuardsConcurrentOperations() {
        assertFalse(AppStorage.INSTANCE.isClearingCache());
        assertTrue(AppStorage.INSTANCE.tryBeginCacheClear());
        assertTrue(AppStorage.INSTANCE.isClearingCache());
        assertFalse("Second concurrent cache clear must not acquire lock",
                AppStorage.INSTANCE.tryBeginCacheClear());
        AppStorage.INSTANCE.endCacheClear();
        assertFalse(AppStorage.INSTANCE.isClearingCache());
    }

    @Test
    public void avKingRemovedAndUnsupportedEngineDetected() throws Exception {
        assertNull("av_king (Nude Maker engine) must be excluded from catalog",
                GameCatalog.INSTANCE.findById("av_king"));
        assertEquals(43, GameCatalog.INSTANCE.getEntries().size());
        assertTrue(GameCatalog.INSTANCE.isUnsupportedAvKingFileNames(
                Arrays.asList("avking.exe", "avking.map", "cg.bin")));
        assertTrue(GameCatalog.INSTANCE.isUnsupportedAvKingFileNames(
                Arrays.asList("AVKING.EXE", "BG.BIN")));
        assertFalse(GameCatalog.INSTANCE.isUnsupportedAvKingFileNames(
                Arrays.asList("AI6WIN.exe", "mes.arc")));

        File avDir = new File(tempRoot, "avking_game");
        assertTrue(avDir.mkdirs());
        assertTrue(new File(avDir, "avking.map").createNewFile());
        assertTrue(GameCatalog.INSTANCE.containsUnsupportedAvKingGame(avDir, 2));
    }

    @Test
    public void patchDirNotSkippedOnSafImportAndJsonCnPatchesDetected() throws Exception {
        assertFalse("patch/ directory must be preserved during SAF folder import",
                InstallManager.INSTANCE.shouldSkipImportEntry$app_debug("patch", true));
        assertFalse("PATCH/ directory must be preserved during SAF folder import",
                InstallManager.INSTANCE.shouldSkipImportEntry$app_debug("PATCH", true));
        assertTrue("__MACOSX must still be skipped during SAF folder import",
                InstallManager.INSTANCE.shouldSkipImportEntry$app_debug("__MACOSX", true));

        File gameDir = new File(tempRoot, "otto_ai_patch");
        assertTrue(gameDir.mkdirs());
        assertTrue(new File(gameDir, "AI6WIN.exe").createNewFile());
        assertTrue(new File(gameDir, "mes.arc").createNewFile());
        assertFalse(GameCatalog.INSTANCE.hasChinesePatch(gameDir));

        File transJson = new File(gameDir, "trans.json");
        assertTrue(transJson.createNewFile());
        assertTrue("trans.json must be detected as Chinese/AI translation patch",
                GameCatalog.INSTANCE.hasChinesePatch(gameDir));
    }
}
