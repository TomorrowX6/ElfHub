package io.github.elfhub;

import android.app.AlertDialog;
import android.content.Context;
import android.content.DialogInterface;
import android.content.Intent;
import android.os.Looper;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.Switch;

import org.json.JSONArray;
import org.json.JSONObject;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.Robolectric;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.Shadows;
import org.robolectric.annotation.Config;
import org.robolectric.annotation.ConscryptMode;
import org.robolectric.shadows.ShadowAlertDialog;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicReference;

import kotlin.Pair;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;
import static org.junit.Assert.fail;

@RunWith(RobolectricTestRunner.class)
@Config(sdk = 34)
@ConscryptMode(ConscryptMode.Mode.OFF)
public class AiTranslateTest {

    @Test
    public void bridgeFallsBackGracefullyWithoutNativeLibraryAndParsesUtf8Payload() {
        assertFalse(AiTranslateBridge.INSTANCE.setCaptureEnabled(true));
        assertFalse(AiTranslateBridge.INSTANCE.setInjectEnabled(true));
        assertNull(AiTranslateBridge.INSTANCE.pollCapturedText(0L));

        final java.util.List<String> prefetched = new java.util.ArrayList<>();
        final boolean[] lastBlocking = { false };
        AiTranslateBridge.INSTANCE.setInjectTranslator(new AiTranslateBridge.InjectTranslator() {
            @Override
            public String translateForInject(String sourceUtf8, boolean cacheOnly) {
                return cacheOnly ? null : ("译:" + sourceUtf8);
            }

            @Override
            public String beginTranslateForInject(String sourceUtf8, boolean cacheOnly) {
                if (cacheOnly) return null;
                if ("ASYNC".equals(sourceUtf8)) return "";
                return "译:" + sourceUtf8;
            }

            @Override
            public String pollTranslateForInject(String sourceUtf8) {
                return "ASYNC".equals(sourceUtf8) ? "译:异步完成" : null;
            }

            @Override
            public void prefetchBatchForInject(List<String> sourcesUtf8, boolean blocking) {
                prefetched.clear();
                prefetched.addAll(sourcesUtf8);
                lastBlocking[0] = blocking;
            }
        });
        try {
            byte[] out = AiTranslateBridge.translateForInject("ランス「行くぞ！」".getBytes(StandardCharsets.UTF_8), false);
            assertNotNull(out);
            assertEquals("译:ランス「行くぞ！」", new String(out, StandardCharsets.UTF_8));
            assertNull(AiTranslateBridge.translateForInject("ランス「行くぞ！」".getBytes(StandardCharsets.UTF_8), true));

            byte[] pending = AiTranslateBridge.beginTranslateForInject("ASYNC".getBytes(StandardCharsets.UTF_8), false);
            assertNotNull(pending);
            assertEquals(0, pending.length);
            byte[] polled = AiTranslateBridge.pollTranslateForInject("ASYNC".getBytes(StandardCharsets.UTF_8));
            assertNotNull(polled);
            assertEquals("译:异步完成", new String(polled, StandardCharsets.UTF_8));

            AiTranslateBridge.prefetchBatchForInject("第一句\u001E第二句\u001E\u001E第三句".getBytes(StandardCharsets.UTF_8), true);
            assertEquals(3, prefetched.size());
            assertEquals("第一句", prefetched.get(0));
            assertEquals("第二句", prefetched.get(1));
            assertEquals("第三句", prefetched.get(2));
            assertTrue(lastBlocking[0]);
        } finally {
            AiTranslateBridge.INSTANCE.setInjectTranslator(null);
        }

        String raw = "42\nL\tランス「行くぞ！」\u001EF\tシィル「はい、ご主人様✨」";
        AiTranslateBridge.CapturedBatch batch =
                AiTranslateBridge.INSTANCE.parseCapturedPayload(raw.getBytes(StandardCharsets.UTF_8));
        assertNotNull(batch);
        assertEquals(42L, batch.getLatestSeq());
        assertEquals(2, batch.getChunks().size());
        assertEquals('L', batch.getChunks().get(0).getKind());
        assertEquals("ランス「行くぞ！」", batch.getChunks().get(0).getText());
        assertEquals('F', batch.getChunks().get(1).getKind());
        assertEquals("シィル「はい、ご主人様✨」", batch.getChunks().get(1).getText());
    }

    @Test
    public void configPersistsPerGameSettingsAndParsesGlossary() {
        Context context = RuntimeEnvironment.getApplication();
        Map<String, AiTranslateConfig.GameSettings> games = new LinkedHashMap<>();
        games.put("biniku", new AiTranslateConfig.GameSettings(
                true, AiTranslateConfig.MODE_INJECT, "日本語", "", "ランス=兰斯\nシィル->希露\n# comment\n魔人：魔人", "保留口癖"));
        games.put("yuno", new AiTranslateConfig.GameSettings(
                false, AiTranslateConfig.MODE_OVERLAY, AiTranslateConfig.SOURCE_AUTO, "", "", ""));

        AiTranslateConfig.GlobalConfig initial = new AiTranslateConfig.GlobalConfig(
                0L,
                "https://api.deepseek.com/v1",
                "sk-test-1234",
                "deepseek-chat",
                "简体中文",
                5,
                25,
                0.2,
                true,
                false,
                16,
                82,
                0.25f,
                0.15f,
                games
        );
        AiTranslateConfig.GlobalConfig saved = AiTranslateConfig.INSTANCE.save(context, initial);
        assertTrue(saved.getRevision() >= 1L);

        AiTranslateConfig.GlobalConfig reloaded = AiTranslateConfig.INSTANCE.load(context);
        assertEquals("https://api.deepseek.com/v1", reloaded.getApiBaseUrl());
        assertEquals("sk-test-1234", reloaded.getApiKey());
        assertEquals("deepseek-chat", reloaded.getModel());
        assertTrue(reloaded.forGame("biniku").getEnabled());
        assertEquals(AiTranslateConfig.MODE_INJECT, reloaded.forGame("biniku").getDisplayMode());
        assertFalse(reloaded.forGame("yuno").getEnabled());
        assertEquals(AiTranslateConfig.MODE_OVERLAY, reloaded.forGame("yuno").getDisplayMode());
        assertEquals(16, reloaded.getOverlayFontSizeSp());
        assertEquals(82, reloaded.getOverlayAlphaPercent());

        List<Pair<String, String>> glossary =
                AiTranslateConfig.INSTANCE.parseGlossaryEntries(reloaded.forGame("biniku").getGlossary());
        assertEquals(3, glossary.size());
        assertEquals("兰斯", glossary.get(0).getSecond());
        assertEquals("希露", glossary.get(1).getSecond());
        assertEquals("魔人", glossary.get(2).getSecond());
    }

    @Test
    public void cachePersistsAcrossInstancesAndRespectsGlossaryChanges() {
        Context context = RuntimeEnvironment.getApplication();
        String gameKey = "../unsafe/yuno_ai5";
        AiTranslateCache.Companion.clear(context, gameKey);

        AiTranslateCache cache = AiTranslateCache.Companion.open(context, gameKey);
        cache.put("こんにちは", "简体中文", "ランス=兰斯", "你好");
        cache.flushToDisk();

        assertEquals(1, AiTranslateCache.Companion.count(context, gameKey));

        AiTranslateCache reopened = AiTranslateCache.Companion.open(context, gameKey);
        assertEquals("你好", reopened.get("こんにちは", "简体中文", "ランス=兰斯"));
        assertNull(reopened.get("こんにちは", "简体中文", "ランス=蓝斯"));
        assertNull(reopened.get("こんにちは", "English", "ランス=兰斯"));
        assertNull(reopened.get("こんにちは", "简体中文", "ランス=兰斯", "更热血一点", AiTranslateConfig.SOURCE_AUTO, ""));
        assertNull(reopened.get("こんにちは", "简体中文", "ランス=兰斯", "", "日本語", ""));
        assertNull(reopened.get("こんにちは", "简体中文", "ランス=兰斯", "", AiTranslateConfig.SOURCE_AUTO, "gemini-3.8-flash"));

        // External clear (from settings process) must prevent an already-open cache from resurrecting entries.
        reopened.put("さようなら", "简体中文", "ランス=兰斯", "再见");
        assertTrue(AiTranslateCache.Companion.clear(context, gameKey));
        assertTrue(reopened.wasClearedExternally());
        reopened.flushToDisk();
        assertEquals(0, AiTranslateCache.Companion.count(context, gameKey));
    }

    @Test
    public void endpointNormalizationAndOutputCleaningWorkCorrectly() {
        assertEquals(
                "https://api.deepseek.com/v1/chat/completions",
                OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("https://api.deepseek.com")
        );
        assertEquals(
                "https://api.deepseek.com/v1/chat/completions",
                OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("https://api.deepseek.com/v1/")
        );
        assertEquals(
                "https://proxy.example.com/custom/chat/completions",
                OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("https://proxy.example.com/custom/chat/completions")
        );
        assertEquals(
                "https://proxy.example.com/v1/chat/completions?api-version=2026-01-01",
                OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("https://proxy.example.com/v1?api-version=2026-01-01")
        );
        assertEquals(
                "http://192.168.1.50:11434/v1/chat/completions",
                OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("http://192.168.1.50:11434/v1")
        );
        assertEquals(
                "http://[::1]:11434/v1/chat/completions",
                OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("http://[::1]:11434/v1")
        );
        try {
            OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("http://api.example.com/v1");
            fail("Expected TranslateException for non-LAN cleartext HTTP");
        } catch (Throwable expected) {
            assertTrue(expected instanceof OpenAiTranslateClient.TranslateException);
        }
        assertEquals(
                "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions",
                OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("https://generativelanguage.googleapis.com/v1beta/openai")
        );
        assertEquals(
                "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions",
                OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("https://generativelanguage.googleapis.com/v1beta")
        );
        assertEquals(
                "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions",
                OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("https://generativelanguage.googleapis.com")
        );
        assertEquals(
                "API key not valid.",
                OpenAiTranslateClient.INSTANCE.extractApiErrorMessageFromBody$app_debug(
                        "[{\"error\":{\"code\":400,\"message\":\"API key not valid.\"}}]"
                )
        );
        assertEquals(
                "invalid_token",
                OpenAiTranslateClient.INSTANCE.extractApiErrorMessageFromBody$app_debug(
                        "{\"error\":\"invalid_token\"}"
                )
        );
        boolean foundGemini = false;
        for (AiTranslateConfig.ProviderPreset preset : AiTranslateConfig.INSTANCE.getPROVIDER_PRESETS()) {
            assertFalse("Preset label empty: " + preset.getId(), preset.getLabel().trim().isEmpty());
            assertFalse("Preset model empty: " + preset.getId(), preset.getDefaultModel().trim().isEmpty());
            String resolved = OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint(preset.getBaseUrl());
            assertTrue("Resolved endpoint invalid: " + resolved, resolved.endsWith("/chat/completions"));
            if ("gemini".equals(preset.getId())) {
                foundGemini = true;
                assertEquals(
                        "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions",
                        resolved
                );
            }
        }
        assertTrue("Gemini preset must be present", foundGemini);
        assertTrue("Should expose expanded provider presets", AiTranslateConfig.INSTANCE.getPROVIDER_PRESETS().size() >= 12);
        try {
            OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("file:///etc/passwd");
            fail("Expected TranslateException for non-http scheme");
        } catch (Throwable expected) {
            assertTrue(expected instanceof OpenAiTranslateClient.TranslateException);
            assertTrue(expected.getMessage().contains("http"));
        }

        assertEquals(
                "你好，世界！",
                OpenAiTranslateClient.INSTANCE.extractTranslatedText(
                        "{\"choices\":[{\"message\":{\"content\":\"<think>internal reasoning</think>\\n```\\n你好，世界！\\n```\"}}]}"
                )
        );
        try {
            OpenAiTranslateClient.INSTANCE.extractTranslatedText(
                    "{\"choices\":[{\"message\":{\"content\":null}}]}"
            );
            fail("Expected TranslateException for null message content");
        } catch (Throwable expected) {
            assertTrue(expected instanceof OpenAiTranslateClient.TranslateException);
        }
    }

    @Test
    public void openAiClientSendsAuthContextGlossaryAndParsesResponse() throws Exception {
        AtomicReference<String> receivedHeaders = new AtomicReference<>();
        AtomicReference<String> receivedBody = new AtomicReference<>();

        ServerSocket server = new ServerSocket(0, 4, InetAddress.getByName("127.0.0.1"));
        Thread serverThread = new Thread(() -> {
            try (Socket socket = server.accept()) {
                InputStream in = new BufferedInputStream(socket.getInputStream());
                ByteArrayOutputStream headerBuf = new ByteArrayOutputStream();
                int prev3 = 0, prev2 = 0, prev1 = 0;
                int b;
                while ((b = in.read()) != -1) {
                    headerBuf.write(b);
                    if (prev3 == '\r' && prev2 == '\n' && prev1 == '\r' && b == '\n') {
                        break;
                    }
                    prev3 = prev2;
                    prev2 = prev1;
                    prev1 = b;
                }
                String headers = new String(headerBuf.toByteArray(), StandardCharsets.UTF_8);
                receivedHeaders.set(headers);
                int contentLength = 0;
                for (String line : headers.split("\r\n")) {
                    if (line.toLowerCase().startsWith("content-length:")) {
                        contentLength = Integer.parseInt(line.substring("content-length:".length()).trim());
                    }
                }
                byte[] bodyBytes = new byte[contentLength];
                int read = 0;
                while (read < contentLength) {
                    int n = in.read(bodyBytes, read, contentLength - read);
                    if (n < 0) break;
                    read += n;
                }
                receivedBody.set(new String(bodyBytes, 0, read, StandardCharsets.UTF_8));

                byte[] jsonOut = "{\"choices\":[{\"message\":{\"content\":\"<think>ok</think>兰斯：「出发吧！」\"}}]}"
                        .getBytes(StandardCharsets.UTF_8);
                String httpResp = "HTTP/1.1 200 OK\r\n"
                        + "Content-Type: application/json; charset=utf-8\r\n"
                        + "Content-Length: " + jsonOut.length + "\r\n"
                        + "Connection: close\r\n\r\n";
                OutputStream os = socket.getOutputStream();
                os.write(httpResp.getBytes(StandardCharsets.US_ASCII));
                os.write(jsonOut);
                os.flush();
            } catch (Throwable ignored) {
            }
        });
        serverThread.setDaemon(true);
        serverThread.start();
        try {
            int port = server.getLocalPort();
            AiTranslateConfig.EffectiveConfig cfg = new AiTranslateConfig.EffectiveConfig(
                    1L,
                    "biniku",
                    true,
                    AiTranslateConfig.MODE_INJECT,
                    "http://127.0.0.1:" + port + "/v1",
                    "sk-loopback-key",
                    "test-model",
                    "日本語",
                    "简体中文",
                    "ランス=兰斯",
                    "保持热血风格",
                    3,
                    10,
                    0.2,
                    true,
                    false,
                    15,
                    78,
                    -1f,
                    -1f
            );
            List<Pair<String, String>> history = Collections.singletonList(
                    new Pair<>("おはよう", "早上好")
            );
            OpenAiTranslateClient.TranslateResult result = OpenAiTranslateClient.INSTANCE.translate(
                    cfg, "ランス「行くぞ！」", history, null);
            serverThread.join(3000L);
            assertEquals("兰斯：「出发吧！」", result.getTranslatedText());
            assertTrue(receivedHeaders.get().contains("Authorization: Bearer sk-loopback-key"));

            JSONObject sent = new JSONObject(receivedBody.get());
            assertEquals("test-model", sent.getString("model"));
            JSONArray messages = sent.getJSONArray("messages");
            assertEquals(4, messages.length());
            assertEquals("system", messages.getJSONObject(0).getString("role"));
            assertTrue(messages.getJSONObject(0).getString("content").contains("ランス => 兰斯"));
            assertTrue(messages.getJSONObject(0).getString("content").contains("保持热血风格"));
            assertEquals("おはよう", messages.getJSONObject(1).getString("content"));
            assertEquals("早上好", messages.getJSONObject(2).getString("content"));
            assertEquals("ランス「行くぞ！」", messages.getJSONObject(3).getString("content"));
        } finally {
            server.close();
        }
    }

    @Test
    public void textPipelineFiltersNoiseAndPreservesDialogue() {
        assertFalse(AiTranslateTextPipeline.INSTANCE.isMeaningfulText(""));
        assertFalse(AiTranslateTextPipeline.INSTANCE.isMeaningfulText("   \n  "));
        assertFalse(AiTranslateTextPipeline.INSTANCE.isMeaningfulText("……！？▼"));
        assertFalse(AiTranslateTextPipeline.INSTANCE.isMeaningfulText("12345"));
        assertTrue(AiTranslateTextPipeline.INSTANCE.isMeaningfulText("えっ"));
        assertTrue(AiTranslateTextPipeline.INSTANCE.isMeaningfulText("ランス「行くぞ！」"));
        assertTrue(AiTranslateTextPipeline.INSTANCE.isMeaningfulText("Hello!"));
    }

    @Test
    public void settingsActivitySavesPerGameToggleAndAppliesGameAccent() {
        Context context = RuntimeEnvironment.getApplication();
        Intent intent = new Intent(context, AiTranslateSettingsActivity.class);
        intent.putExtra(AiTranslateSettingsActivity.EXTRA_GAME_ID, "biniku");
        intent.putExtra(AiTranslateSettingsActivity.EXTRA_GAME_KEY, "binikuAiTest");
        AiTranslateSettingsActivity activity = Robolectric
                .buildActivity(AiTranslateSettingsActivity.class, intent).create().resume().get();

        int expectedAccent = ElfRuntimeUtils.INSTANCE
                .entryFor(context, "biniku")
                .getAccentColor();
        assertEquals(expectedAccent, (int) activity.activeGameAccentColor());

        Switch toggle = activity.findViewById(R.id.switch_ai_enabled);
        Button modeOverlay = activity.findViewById(R.id.btn_ai_mode_overlay);
        Button modeInject = activity.findViewById(R.id.btn_ai_mode_inject);
        View overlayCard = activity.findViewById(R.id.ai_overlay_card);
        EditText baseUrl = activity.findViewById(R.id.input_ai_base_url);
        EditText model = activity.findViewById(R.id.input_ai_model);
        Button saveBtn = activity.findViewById(R.id.btn_ai_save);

        // Default mode is now MODE_INJECT, so overlay appearance card starts hidden.
        assertEquals(View.GONE, overlayCard.getVisibility());
        assertFalse(activity.hasUnsavedChanges$app_debug());
        assertEquals(
                AiTranslateConfig.MODE_INJECT,
                AiTranslateConfig.INSTANCE.load(context).forGame("binikuAiTest").getDisplayMode()
        );

        modeOverlay.performClick();
        assertEquals(View.VISIBLE, overlayCard.getVisibility());
        assertTrue(activity.hasUnsavedChanges$app_debug());
        assertEquals(
                AiTranslateConfig.MODE_INJECT,
                AiTranslateConfig.INSTANCE.load(context).forGame("binikuAiTest").getDisplayMode()
        );
        modeInject.performClick();
        assertEquals(View.GONE, overlayCard.getVisibility());
        assertFalse(activity.hasUnsavedChanges$app_debug());

        toggle.setChecked(true);
        baseUrl.setText("https://api.openai.com/v1");
        model.setText("gpt-6-luna");
        assertTrue(activity.hasUnsavedChanges$app_debug());
        saveBtn.performClick();
        assertFalse(activity.hasUnsavedChanges$app_debug());

        AiTranslateConfig.GlobalConfig loaded = AiTranslateConfig.INSTANCE.load(context);
        assertTrue(loaded.forGame("binikuAiTest").getEnabled());
        assertEquals(AiTranslateConfig.MODE_INJECT, loaded.forGame("binikuAiTest").getDisplayMode());
        assertEquals("https://api.openai.com/v1", loaded.getApiBaseUrl());
        assertEquals("gpt-6-luna", loaded.getModel());
    }

    @Test
    public void settingsActivityPromptsOnBackWhenUnsavedAndSupportsSaveOrDiscard() {
        Context context = RuntimeEnvironment.getApplication();
        String gameKey = "binikuUnsavedTest";
        Intent intent = new Intent(context, AiTranslateSettingsActivity.class);
        intent.putExtra(AiTranslateSettingsActivity.EXTRA_GAME_ID, "biniku");
        intent.putExtra(AiTranslateSettingsActivity.EXTRA_GAME_KEY, gameKey);

        // 1. Clean back press finishes immediately without showing a dialog.
        AiTranslateSettingsActivity cleanActivity = Robolectric
                .buildActivity(AiTranslateSettingsActivity.class, intent).create().resume().get();
        assertFalse(cleanActivity.hasUnsavedChanges$app_debug());
        cleanActivity.onBackPressed();
        assertTrue(cleanActivity.isFinishing());

        // 2. Editing without saving shows dialog; Cancel stays, Discard closes without saving.
        AiTranslateSettingsActivity discardActivity = Robolectric
                .buildActivity(AiTranslateSettingsActivity.class, intent).create().resume().get();
        EditText modelEdit = discardActivity.findViewById(R.id.input_ai_model);
        String originalModel = modelEdit.getText().toString();
        modelEdit.setText("gemini-3.8-flash");
        assertTrue(discardActivity.hasUnsavedChanges$app_debug());

        discardActivity.onBackPressed();
        assertFalse(discardActivity.isFinishing());
        AlertDialog dialog = ShadowAlertDialog.getLatestAlertDialog();
        assertNotNull(dialog);
        assertTrue(dialog.isShowing());
        dialog.getButton(DialogInterface.BUTTON_NEGATIVE).performClick();
        Shadows.shadowOf(Looper.getMainLooper()).idle();
        assertFalse(discardActivity.isFinishing());

        discardActivity.onBackPressed();
        AlertDialog dialog2 = ShadowAlertDialog.getLatestAlertDialog();
        assertNotNull(dialog2);
        dialog2.getButton(DialogInterface.BUTTON_NEUTRAL).performClick();
        Shadows.shadowOf(Looper.getMainLooper()).idle();
        assertTrue(discardActivity.isFinishing());
        assertEquals(originalModel, AiTranslateConfig.INSTANCE.load(context).getModel());

        // 3. Positive button saves changes and finishes.
        AiTranslateSettingsActivity saveActivity = Robolectric
                .buildActivity(AiTranslateSettingsActivity.class, intent).create().resume().get();
        EditText baseUrlEdit = saveActivity.findViewById(R.id.input_ai_base_url);
        EditText saveModelEdit = saveActivity.findViewById(R.id.input_ai_model);
        baseUrlEdit.setText("https://generativelanguage.googleapis.com/v1beta/openai");
        saveModelEdit.setText("gemini-3.8-flash");
        saveActivity.onBackPressed();
        assertFalse(saveActivity.isFinishing());
        AlertDialog saveDialog = ShadowAlertDialog.getLatestAlertDialog();
        assertNotNull(saveDialog);
        saveDialog.getButton(DialogInterface.BUTTON_POSITIVE).performClick();
        Shadows.shadowOf(Looper.getMainLooper()).idle();
        assertTrue(saveActivity.isFinishing());

        AiTranslateConfig.GlobalConfig persisted = AiTranslateConfig.INSTANCE.load(context);
        assertEquals("https://generativelanguage.googleapis.com/v1beta/openai", persisted.getApiBaseUrl());
        assertEquals("gemini-3.8-flash", persisted.getModel());
    }

    @Test
    public void proguardRulesKeepAiTranslateBridgeJniCallback() throws Exception {
        java.io.File proguard = new java.io.File("proguard-rules.pro");
        if (!proguard.isFile()) {
            proguard = new java.io.File("app/proguard-rules.pro");
        }
        assertTrue("proguard-rules.pro must exist", proguard.isFile());
        String rules = new String(java.nio.file.Files.readAllBytes(proguard.toPath()), StandardCharsets.UTF_8);
        assertTrue(
                "ProGuard rules must keep AiTranslateBridge",
                rules.contains("io.github.elfhub.AiTranslateBridge")
        );
        assertTrue(
                "ProGuard rules must keep translateForInject(byte[], boolean) for JNI GetStaticMethodID",
                rules.contains("translateForInject(byte[], boolean)")
        );
        assertTrue(
                "ProGuard rules must keep beginTranslateForInject(byte[], boolean) for JNI GetStaticMethodID",
                rules.contains("beginTranslateForInject(byte[], boolean)")
        );
        assertTrue(
                "ProGuard rules must keep pollTranslateForInject(byte[]) for JNI GetStaticMethodID",
                rules.contains("pollTranslateForInject(byte[])")
        );
        assertTrue(
                "ProGuard rules must keep prefetchBatchForInject(byte[], boolean) for JNI GetStaticMethodID",
                rules.contains("prefetchBatchForInject(byte[], boolean)")
        );
    }

    @Test
    public void parseBatchTranslatedTextParsesNumberedItemsAndStripsThink() {
        String raw = "<think>reasoning</think>\n[1] 开始游戏\n[2] 读取存档\n[3] 设定选项\n第二行说明";
        java.util.Map<Integer, String> parsed =
                OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(raw, 3);
        assertEquals(3, parsed.size());
        assertEquals("开始游戏", parsed.get(0));
        assertEquals("读取存档", parsed.get(1));
        assertEquals("设定选项\n第二行说明", parsed.get(2));
    }

    @Test
    public void configPersistsOverlayTransparentAndPerGameEnabledToggle() {
        AiTranslateConfig.GlobalConfig orig = new AiTranslateConfig.GlobalConfig(
                1L,
                "https://api.openai.com/v1",
                "sk-test",
                "gpt-4o-mini",
                "简体中文",
                2,
                15,
                0.2,
                true,
                true,
                16,
                80,
                0.25f,
                0.15f,
                java.util.Collections.singletonMap(
                        "doukyuusei",
                        new AiTranslateConfig.GameSettings(
                                true,
                                AiTranslateConfig.MODE_INJECT,
                                AiTranslateConfig.SOURCE_AUTO,
                                "",
                                "",
                                ""
                        )
                ),
                16,
                true
        );
        AiTranslateConfig.GlobalConfig loaded =
                AiTranslateConfig.INSTANCE.fromJson(AiTranslateConfig.INSTANCE.toJson(orig));
        assertTrue(loaded.getOverlayTransparent());
        assertTrue(loaded.getOverlayLocked());
        assertTrue(loaded.effectiveForGame("doukyuusei").getOverlayLocked());
        assertEquals(16, loaded.getPrefetchCount());
        assertEquals(16, loaded.effectiveForGame("doukyuusei").getPrefetchCount());
        assertTrue(loaded.effectiveForGame("doukyuusei").getOverlayTransparent());
        assertTrue(loaded.effectiveForGame("doukyuusei").getEnabled());
        assertTrue(loaded.effectiveForGame("doukyuusei").isInjectMode());

        // Off-screen coordinates beyond screen edges must persist without clamping to [0, 1].
        Context context = RuntimeEnvironment.getApplication();
        AiTranslateConfig.INSTANCE.updateOverlayPosition(context, -0.45f, 1.15f);
        AiTranslateConfig.GlobalConfig moved = AiTranslateConfig.INSTANCE.load(context);
        assertEquals(-0.45f, moved.getOverlayPosXFraction(), 0.005f);
        assertEquals(1.15f, moved.getOverlayPosYFraction(), 0.005f);
        assertTrue(AiTranslateConfig.INSTANCE.hasCustomOverlayPosition(
                moved.getOverlayPosXFraction(), moved.getOverlayPosYFraction()));
        assertFalse(AiTranslateConfig.INSTANCE.hasCustomOverlayPosition(-1f, -1f));
        assertFalse(AiTranslateConfig.INSTANCE.hasCustomOverlayPosition(
                AiTranslateConfig.UNSET_OVERLAY_POS, AiTranslateConfig.UNSET_OVERLAY_POS));
    }

    @Test
    public void presetSwitchClearsApiKeyForDifferentHostAndDialogsDismissOnDestroy() {
        Context context = RuntimeEnvironment.getApplication();
        Intent intent = new Intent(context, AiTranslateSettingsActivity.class);
        intent.putExtra(AiTranslateSettingsActivity.EXTRA_GAME_ID, "biniku");
        intent.putExtra(AiTranslateSettingsActivity.EXTRA_GAME_KEY, "binikuPresetKeyTest");
        org.robolectric.android.controller.ActivityController<AiTranslateSettingsActivity> controller =
                Robolectric.buildActivity(AiTranslateSettingsActivity.class, intent).create().resume();
        AiTranslateSettingsActivity activity = controller.get();

        EditText baseUrl = activity.findViewById(R.id.input_ai_base_url);
        EditText apiKey = activity.findViewById(R.id.input_ai_api_key);
        baseUrl.setText("https://api.deepseek.com/v1");
        apiKey.setText("sk-deepseek-secret");

        android.widget.LinearLayout presetRow = activity.findViewById(R.id.ai_preset_row);
        assertTrue(presetRow.getChildCount() >= 2);
        // Click Gemini preset (index 1, different host) -> key must be cleared.
        presetRow.getChildAt(1).performClick();
        assertEquals("", apiKey.getText().toString());
        assertTrue(baseUrl.getText().toString().contains("generativelanguage.googleapis.com"));

        // Opening target language picker and destroying activity must dismiss the tracked dialog.
        activity.findViewById(R.id.btn_ai_target_lang).performClick();
        AlertDialog dlg = ShadowAlertDialog.getLatestAlertDialog();
        assertNotNull(dlg);
        assertTrue(dlg.isShowing());
        controller.pause().stop().destroy();
        assertFalse(dlg.isShowing());
    }

    @Test
    public void cacheFallsBackToLegacyV1KeysAndThinkingHintsTargetKnownProvidersOnly() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        String gameKey = "LegacyCacheCompatTest";
        AiTranslateCache.Companion.clear(context, gameKey);

        AiTranslateCache cache = AiTranslateCache.Companion.open(context, gameKey);
        String legacyKey = AiTranslateCache.Companion.buildLegacyKey("こんにちは", "简体中文", "");
        cache.putByKey(legacyKey, "你好");
        cache.flushToDisk();

        AiTranslateCache reopened = AiTranslateCache.Companion.open(context, gameKey);
        // Existing v1 cache entries remain warm under default auto/no-prompt lookups even with a model name.
        assertEquals(
                "你好",
                reopened.get("こんにちは", "简体中文", "", "", AiTranslateConfig.SOURCE_AUTO, "deepseek-flash")
        );
        // Custom prompt still isolates cleanly and does not hit legacy key.
        assertNull(
                reopened.get("こんにちは", "简体中文", "", "古风", AiTranslateConfig.SOURCE_AUTO, "deepseek-flash")
        );
        AiTranslateCache.Companion.clear(context, gameKey);

        JSONObject gemBody = new JSONObject();
        assertTrue(OpenAiTranslateClient.INSTANCE.applyFastThinkingHint$app_debug(
                gemBody, "https://generativelanguage.googleapis.com/v1beta/openai", "gemini-2.5-flash"));
        assertEquals("none", gemBody.getString("reasoning_effort"));

        JSONObject qwenBody = new JSONObject();
        assertTrue(OpenAiTranslateClient.INSTANCE.applyFastThinkingHint$app_debug(
                qwenBody, "https://dashscope.aliyuncs.com/compatible-mode/v1", "qwen3.8-flash"));
        assertFalse(qwenBody.getBoolean("enable_thinking"));

        JSONObject glmBody = new JSONObject();
        assertTrue(OpenAiTranslateClient.INSTANCE.applyFastThinkingHint$app_debug(
                glmBody, "https://open.bigmodel.cn/api/paas/v4", "glm-5.3-flash"));
        assertEquals("disabled", glmBody.getJSONObject("thinking").getString("type"));

        JSONObject customBody = new JSONObject();
        assertFalse(OpenAiTranslateClient.INSTANCE.applyFastThinkingHint$app_debug(
                customBody, "https://proxy.example.com/v1", "gemini-2.5-flash"));
        assertEquals(0, customBody.length());
    }

    @Test
    public void batchParserHandlesChineseBracketsMarkdownNumberedListsInlineJsonAndPlainLines() {
        // Full-width Chinese brackets 【1】
        java.util.Map<Integer, String> cnBrackets = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "【1】早上好！\n【2】今天天气真好。\n【3】我们出发吧。", 3);
        assertEquals(3, cnBrackets.size());
        assertEquals("早上好！", cnBrackets.get(0));
        assertEquals("今天天气真好。", cnBrackets.get(1));
        assertEquals("我们出发吧。", cnBrackets.get(2));

        // Markdown bold + colon
        java.util.Map<Integer, String> mdTags = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "**[1]**：第一行\n第二行\n**[2]**：下一句", 2);
        assertEquals(2, mdTags.size());
        assertEquals("第一行\n第二行", mdTags.get(0));
        assertEquals("下一句", mdTags.get(1));

        // Standard numbered list ("1. ", "2. ") and Chinese enumeration ("1、")
        java.util.Map<Integer, String> numbered = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "1. 你好\n2. 再见", 2);
        assertEquals("你好", numbered.get(0));
        assertEquals("再见", numbered.get(1));

        java.util.Map<Integer, String> cnEnum = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "1、测试一\n2、测试二", 2);
        assertEquals("测试一", cnEnum.get(0));
        assertEquals("测试二", cnEnum.get(1));

        // Inline bracketed tags on a single line
        java.util.Map<Integer, String> inline = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "[1] 攻击 [2] 防御 [3] 逃跑", 3);
        assertEquals(3, inline.size());
        assertEquals("攻击", inline.get(0));
        assertEquals("防御", inline.get(1));
        assertEquals("逃跑", inline.get(2));

        // JSON array and JSON object outputs
        java.util.Map<Integer, String> jsonArr = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "[\"选项A\", \"选项B\"]", 2);
        assertEquals("选项A", jsonArr.get(0));
        assertEquals("选项B", jsonArr.get(1));

        java.util.Map<Integer, String> jsonObj = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "{\"1\": \"开战\", \"2\": \"撤退\"}", 2);
        assertEquals("开战", jsonObj.get(0));
        assertEquals("撤退", jsonObj.get(1));

        // Plain non-blank lines matching expectedCount
        java.util.Map<Integer, String> plain = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "第一句\n第二句\n第三句", 3);
        assertEquals(3, plain.size());
        assertEquals("第一句", plain.get(0));
        assertEquals("第三句", plain.get(2));

        // Strips <thought>...</thought> reasoning wrapper before parsing batch items
        java.util.Map<Integer, String> thoughtWrapped = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "<thought>translating two lines...</thought>\n【1】你好\n【2】世界", 2);
        assertEquals(2, thoughtWrapped.size());
        assertEquals("你好", thoughtWrapped.get(0));
        assertEquals("世界", thoughtWrapped.get(1));
    }

    @Test
    public void translateBatchOverLocalHttpHandlesChineseBracketResponses() throws Exception {
        ServerSocket server = new ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"));
        AtomicReference<Throwable> serverErr = new AtomicReference<>();
        Thread worker = new Thread(() -> {
            try (Socket sock = server.accept()) {
                InputStream in = new BufferedInputStream(sock.getInputStream());
                ByteArrayOutputStream req = new ByteArrayOutputStream();
                byte[] buf = new byte[1024];
                int headerEnd = -1;
                int contentLen = 0;
                while (true) {
                    int n = in.read(buf);
                    if (n < 0) break;
                    req.write(buf, 0, n);
                    byte[] arr = req.toByteArray();
                    String s = new String(arr, StandardCharsets.ISO_8859_1);
                    if (headerEnd < 0) {
                        int idx = s.indexOf("\r\n\r\n");
                        if (idx >= 0) {
                            headerEnd = idx + 4;
                            for (String line : s.substring(0, idx).split("\r\n")) {
                                if (line.toLowerCase(java.util.Locale.ROOT).startsWith("content-length:")) {
                                    contentLen = Integer.parseInt(line.substring("content-length:".length()).trim());
                                }
                            }
                        }
                    }
                    if (headerEnd >= 0 && arr.length >= headerEnd + contentLen) {
                        break;
                    }
                }
                JSONObject resp = new JSONObject();
                JSONArray choices = new JSONArray();
                JSONObject msg = new JSONObject().put("content", "【1】早上好。\n【2】我们出发吧。");
                choices.put(new JSONObject().put("message", msg));
                resp.put("choices", choices);
                byte[] body = resp.toString().getBytes(StandardCharsets.UTF_8);
                String headers = "HTTP/1.1 200 OK\r\n"
                        + "Content-Type: application/json; charset=utf-8\r\n"
                        + "Content-Length: " + body.length + "\r\n"
                        + "Connection: close\r\n\r\n";
                OutputStream os = sock.getOutputStream();
                os.write(headers.getBytes(StandardCharsets.ISO_8859_1));
                os.write(body);
                os.flush();
            } catch (Throwable t) {
                serverErr.set(t);
            }
        });
        worker.setDaemon(true);
        worker.start();
        try {
            int port = server.getLocalPort();
            AiTranslateConfig.GlobalConfig g = new AiTranslateConfig.GlobalConfig(
                    1L,
                    "http://127.0.0.1:" + port + "/v1",
                    "",
                    "local-test-model",
                    "简体中文",
                    2,
                    15,
                    0.3,
                    false,
                    false,
                    15,
                    82,
                    0.5f,
                    0.8f,
                    Collections.singletonMap(
                            "test-game",
                            new AiTranslateConfig.GameSettings(
                                    true,
                                    AiTranslateConfig.MODE_INJECT,
                                    AiTranslateConfig.SOURCE_AUTO,
                                    "",
                                    "",
                                    ""
                            )
                    ),
                    12,
                    false
            );
            AiTranslateConfig.EffectiveConfig cfg = g.effectiveForGame("test-game");
            Map<Integer, String> res = OpenAiTranslateClient.INSTANCE.translateBatch(
                    cfg,
                    java.util.Arrays.asList("おはよう。", "出発しよう。"),
                    null
            );
            assertEquals(2, res.size());
            assertEquals("早上好。", res.get(0));
            assertEquals("我们出发吧。", res.get(1));
            worker.join(3000);
            assertNull(serverErr.get());
        } finally {
            server.close();
        }
    }

    @Test
    public void singleTranslationSanitizerCollapsesLlmDuplicatesWhilePreservingSourceRepetition() {
        // Vertical line doubling
        assertEquals(
                "「快逃！」",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation("「早く逃げろ！」", "「快逃！」\n「快逃！」")
        );
        // Horizontal quote-to-quote doubling
        assertEquals(
                "「快逃！」",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation("「早く逃げろ！」", "「快逃！」「快逃！」")
        );
        // Doubled sentence inside a single outer quote pair preserves closing quote
        assertEquals(
                "「什么啊那是！」",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation("「何だよそれ！」", "「什么啊那是！什么啊那是！」")
        );
        // Unpunctuated direct concatenation doubling
        assertEquals(
                "快点离开这里",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation("早くここから離れろ", "快点离开这里快点离开这里")
        );
        // Multi-line block repeated verbatim
        assertEquals(
                "第一行说明。\n第二行说明。",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation(
                        "一行目の説明。\n二行目の説明。",
                        "第一行说明。\n第二行说明。\n第一行说明。\n第二行说明。"
                )
        );
        // Adjacent duplicated sentence inside a longer paragraph
        assertEquals(
                "兰斯冲了上去。敌人倒下了。",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation(
                        "ランスは突撃した。敵は倒れた。",
                        "兰斯冲了上去。兰斯冲了上去。敌人倒下了。"
                )
        );
        // Genuinely repetitive Japanese source lines MUST be preserved
        assertEquals(
                "「好痛！好痛！」",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation("「痛い！痛い！」", "「好痛！好痛！」")
        );
        assertEquals(
                "「哈啊……哈啊……」",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation("「ハァ……ハァ……」", "「哈啊……哈啊……」")
        );
        // Whole-block duplication of a partially repetitive source line is STILL collapsed
        assertEquals(
                "「哈啊……哈啊……好累」",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation(
                        "「ハァ……ハァ……疲れた」",
                        "「哈啊……哈啊……好累」\n「哈啊……哈啊……好累」"
                )
        );
    }

    @Test
    public void compactRequestEmbedsContextInSystemPromptAndBatchSanitizerDropsCrossLineDuplicates() throws Exception {
        AiTranslateConfig.EffectiveConfig cfg = new AiTranslateConfig.EffectiveConfig(
                1L, "test-game", true, AiTranslateConfig.MODE_INJECT,
                "https://api.deepseek.com/v1", "sk-test", "deepseek-chat",
                "日本語", "简体中文", "", "", 2, 15, 0.2,
                true, false, 15, 80, -1f, -1f
        );
        List<Pair<String, String>> completeHistory = Collections.singletonList(
                new Pair<>("「ねえ、ちょっと待ってよ！」", "「喂，等一下啊！」")
        );
        JSONObject compactBody = OpenAiTranslateClient.INSTANCE.buildRequestBody(
                cfg, "「そんなのひどいじゃない！」", completeHistory, true);
        JSONArray msgs = compactBody.getJSONArray("messages");
        // Compact inject mode must NOT send fake assistant turns that models accidentally echo.
        assertEquals(2, msgs.length());
        assertEquals("system", msgs.getJSONObject(0).getString("role"));
        assertTrue(msgs.getJSONObject(0).getString("content").contains("reference ONLY"));
        assertTrue(msgs.getJSONObject(0).getString("content").contains("「喂，等一下啊！」"));
        assertEquals("user", msgs.getJSONObject(1).getString("role"));
        assertEquals("「そんなのひどいじゃない！」", msgs.getJSONObject(1).getString("content"));

        // Incomplete / dangling mid-sentence clauses MUST NOT be injected as reference context
        // (prevents fast LLMs from repeating clause 1 at the start of clause 2).
        List<Pair<String, String>> danglingHistory = Collections.singletonList(
                new Pair<>("マルーシュはそう言って、", "马鲁什这样说着，")
        );
        JSONObject danglingBody = OpenAiTranslateClient.INSTANCE.buildRequestBody(
                cfg, "目に涙を浮かべて部屋に入っていった。", danglingHistory, true);
        assertFalse(danglingBody.getJSONArray("messages").getJSONObject(0).getString("content")
                .contains("马鲁什这样说着"));

        List<Pair<String, String>> unclosedQuoteHistory = Collections.singletonList(
                new Pair<>("「ねえ、ちょっと待ってよ", "「喂，等一下啊")
        );
        JSONObject unclosedBody = OpenAiTranslateClient.INSTANCE.buildRequestBody(
                cfg, "　そんなのひどいじゃない！」", unclosedQuoteHistory, true);
        assertFalse(unclosedBody.getJSONArray("messages").getJSONObject(0).getString("content")
                .contains("「喂，等一下啊"));

        // Repeated full list in batch output must stop before the duplicate tail without overwriting [1]
        Map<Integer, String> truncated = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "[1] 早上好。\n[2] 我们出发吧。\n[1] 早上好。\n[2] 我们出发吧。", 2);
        assertEquals(2, truncated.size());
        assertEquals("早上好。", truncated.get(0));
        assertEquals("我们出发吧。", truncated.get(1));

        // Stray backward tag inside item [2] must not overwrite item [1]
        Map<Integer, String> noClobber = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "[1] 攻击\n[2] 选择(1)更有利", 2);
        assertEquals("攻击", noClobber.get(0));
        assertEquals("选择(1)更有利", noClobber.get(1));

        // Plain-line fallback disabled when any source item is multi-line
        Map<Integer, String> noPlainForMultiLine = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "第一行\n第二行", 2, false);
        assertTrue(noPlainForMultiLine.isEmpty());

        // Cross-item adjacent duplicate (LLM merged two half-lines and pasted same translation in both)
        List<String> sources = java.util.Arrays.asList(
                "「もし君がそんな勇者姿で隣を歩いたら",
                "　僕たちの正体がバレちゃうじゃないか」",
                "「仕方ないだろ」"
        );
        Map<Integer, String> poisoned = new LinkedHashMap<>();
        poisoned.put(0, "「要是你穿着勇者铠甲走在我们旁边，身份会暴露的」");
        poisoned.put(1, "「要是你穿着勇者铠甲走在我们旁边，身份会暴露的」");
        poisoned.put(2, "「没办法吧」");
        Map<Integer, String> cleanBatch = OpenAiTranslateClient.INSTANCE.sanitizeBatchTranslations(sources, poisoned);
        assertEquals(1, cleanBatch.size());
        assertNull(cleanBatch.get(0));
        assertNull(cleanBatch.get(1));
        assertEquals("「没办法吧」", cleanBatch.get(2));

        // Adjacent prefix-merge leak: item [1] echoed item [0]'s translation as prefix
        Map<Integer, String> prefixLeak = new LinkedHashMap<>();
        prefixLeak.put(0, "「要是你穿着勇者铠甲");
        prefixLeak.put(1, "「要是你穿着勇者铠甲，我们的身份会暴露的」");
        prefixLeak.put(2, "「没办法吧」");
        Map<Integer, String> fixedPrefix = OpenAiTranslateClient.INSTANCE.sanitizeBatchTranslations(sources, prefixLeak);
        assertEquals("「要是你穿着勇者铠甲", fixedPrefix.get(0));
        assertNull(fixedPrefix.get(1));
        assertEquals("「没办法吧」", fixedPrefix.get(2));

        // Review regression tests:
        // 1) Sparse 1-based JSON object must not copy item "1" into missing item "2"
        Map<Integer, String> sparseJson = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "{\"1\":\"攻击\",\"3\":\"逃跑\"}", 3);
        assertEquals(2, sparseJson.size());
        assertEquals("攻击", sparseJson.get(0));
        assertNull(sparseJson.get(1));
        assertEquals("逃跑", sparseJson.get(2));

        // 2) Zero-based JSON object maps cleanly without shifting or duplicating last item
        Map<Integer, String> zeroJson = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "{\"0\":\"开始\",\"1\":\"继续\"}", 2);
        assertEquals(2, zeroJson.size());
        assertEquals("开始", zeroJson.get(0));
        assertEquals("继续", zeroJson.get(1));

        // 3) Extra out-of-range batch row [3] must terminate [2] cleanly rather than bleed into [2]
        Map<Integer, String> extraRow = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "[1] 环顾四周\n[2] 离开\n[3] 存档并退出", 2);
        assertEquals(2, extraRow.size());
        assertEquals("环顾四周", extraRow.get(0));
        assertEquals("离开", extraRow.get(1));

        // 4) Multiline item with parenthesized list inside [1]-tagged batch must not split/truncate
        Map<Integer, String> parenInsideBracket = OpenAiTranslateClient.INSTANCE.parseBatchTranslatedText(
                "[1] 规则如下：\n(1) 不许逃跑\n(2) 全力战斗\n[2] 明白了吗？", 2);
        assertEquals(2, parenInsideBracket.size());
        assertEquals("规则如下：\n(1) 不许逃跑\n(2) 全力战斗", parenInsideBracket.get(0));
        assertEquals("明白了吗？", parenInsideBracket.get(1));

        // 5) Question/answer pair differing only in '?' vs '!' must NOT be collapsed
        assertEquals(
                "真的吗？\n真的吗！",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation(
                        "本当か？\nそうだ！",
                        "真的吗？\n真的吗！"
                )
        );
        assertEquals(
                "「真的吗？」「真的吗！」",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation(
                        "「本当？」「本当だ！」",
                        "「真的吗？」「真的吗！」"
                )
        );

        // 6) Multi-line passage containing one intentionally repeated line preserves that line
        assertEquals(
                "「等等！等等！」\n不要走！",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation(
                        "「待って！待って！」\n行かないで！",
                        "「等等！等等！」\n不要走！"
                )
        );

        // 7) Negated menu choice pairs ("Don't open it" before "Open it") must both be preserved
        List<String> choiceSources = java.util.Arrays.asList("開けない", "開ける");
        Map<Integer, String> choiceParsed = new LinkedHashMap<>();
        choiceParsed.put(0, "Don't open it");
        choiceParsed.put(1, "Open it");
        Map<Integer, String> choiceClean = OpenAiTranslateClient.INSTANCE.sanitizeBatchTranslations(
                choiceSources, choiceParsed);
        assertEquals(2, choiceClean.size());
        assertEquals("Don't open it", choiceClean.get(0));
        assertEquals("Open it", choiceClean.get(1));
    }

    @Test
    public void singleTranslateRetriesStatelesslyWhenModelEchoesPreviousHistoryLine() throws Exception {
        ServerSocket server = new ServerSocket(0, 4, InetAddress.getByName("127.0.0.1"));
        java.util.concurrent.atomic.AtomicInteger requestCount = new java.util.concurrent.atomic.AtomicInteger(0);
        AtomicReference<Throwable> serverErr = new AtomicReference<>();
        Thread worker = new Thread(() -> {
            try {
                for (int call = 0; call < 2; call++) {
                    try (Socket sock = server.accept()) {
                        int nCall = requestCount.incrementAndGet();
                        InputStream in = new BufferedInputStream(sock.getInputStream());
                        ByteArrayOutputStream req = new ByteArrayOutputStream();
                        byte[] buf = new byte[1024];
                        int headerEnd = -1;
                        int contentLen = 0;
                        while (true) {
                            int n = in.read(buf);
                            if (n < 0) break;
                            req.write(buf, 0, n);
                            byte[] arr = req.toByteArray();
                            String s = new String(arr, StandardCharsets.ISO_8859_1);
                            if (headerEnd < 0) {
                                int idx = s.indexOf("\r\n\r\n");
                                if (idx >= 0) {
                                    headerEnd = idx + 4;
                                    for (String line : s.substring(0, idx).split("\r\n")) {
                                        if (line.toLowerCase(java.util.Locale.ROOT).startsWith("content-length:")) {
                                            contentLen = Integer.parseInt(line.substring("content-length:".length()).trim());
                                        }
                                    }
                                }
                            }
                            if (headerEnd >= 0 && arr.length >= headerEnd + contentLen) {
                                break;
                            }
                        }
                        // First call accidentally echoes previous line's translation; second stateless call returns actual translation
                        String replyText = (nCall == 1)
                                ? "「快点跟我来，时间不多了！」"
                                : "「知道了，我马上就到！」";
                        JSONObject resp = new JSONObject().put("choices", new JSONArray().put(
                                new JSONObject().put("message", new JSONObject().put("content", replyText))
                        ));
                        byte[] body = resp.toString().getBytes(StandardCharsets.UTF_8);
                        String headers = "HTTP/1.1 200 OK\r\n"
                                + "Content-Type: application/json; charset=utf-8\r\n"
                                + "Content-Length: " + body.length + "\r\n"
                                + "Connection: close\r\n\r\n";
                        OutputStream os = sock.getOutputStream();
                        os.write(headers.getBytes(StandardCharsets.ISO_8859_1));
                        os.write(body);
                        os.flush();
                    }
                }
            } catch (Throwable t) {
                serverErr.set(t);
            }
        });
        worker.setDaemon(true);
        worker.start();
        try {
            AiTranslateConfig.EffectiveConfig cfg = new AiTranslateConfig.EffectiveConfig(
                    1L, "test-game", true, AiTranslateConfig.MODE_INJECT,
                    "http://127.0.0.1:" + server.getLocalPort() + "/v1", "", "local-model",
                    "日本語", "简体中文", "", "", 2, 10, 0.2,
                    true, false, 15, 80, -1f, -1f
            );
            List<Pair<String, String>> history = Collections.singletonList(
                    new Pair<>("「早くついてきて、時間がないんだ！」", "「快点跟我来，时间不多了！」")
            );
            OpenAiTranslateClient.TranslateResult res = OpenAiTranslateClient.INSTANCE.translate(
                    cfg, "「わかった、今すぐ行くよ！」", history, null, true);
            worker.join(3000);
            assertNull(serverErr.get());
            assertEquals(2, requestCount.get());
            assertEquals("「知道了，我马上就到！」", res.getTranslatedText());
        } finally {
            server.close();
        }
    }

    @Test
    public void clauseEchoDeduplicationHandlesExactShortAndFuzzyCrossLineBleedAcrossEngines() {
        // Exact clause prefix bleed (Oudou Yuusha screenshot regression)
        List<Pair<String, String>> oudouHist = Collections.singletonList(
                new Pair<>("マルーシュはそう言って、", "马鲁什这样说着，")
        );
        assertTrue(OpenAiTranslateClient.INSTANCE.isContextEchoDuplicate(
                "目に涙を浮かべて部屋に入っていった。",
                "马鲁什这样说着，眼里泛着泪光走进了房间。",
                oudouHist
        ));
        assertEquals(
                "眼里泛着泪光走进了房间。",
                OpenAiTranslateClient.INSTANCE.stripLeakedContextPrefix(
                        "目に涙を浮かべて部屋に入っていった。",
                        "马鲁什这样说着，眼里泛着泪光走进了房间。",
                        oudouHist
                )
        );

        // 4-char CJK clause prefix bleed ("马鲁什说，") is caught
        List<Pair<String, String>> cjk4Hist = Collections.singletonList(
                new Pair<>("マルーシュは言って、", "马鲁什说，")
        );
        assertTrue(OpenAiTranslateClient.INSTANCE.isContextEchoDuplicate(
                "部屋に入っていった。",
                "马鲁什说，走进了房间。",
                cjk4Hist
        ));
        assertEquals(
                "走进了房间。",
                OpenAiTranslateClient.INSTANCE.stripLeakedContextPrefix(
                        "部屋に入っていった。",
                        "马鲁什说，走进了房间。",
                        cjk4Hist
                )
        );

        // Legitimate shared short English interjections ("Hey!" -> "Hey, come here!") must NOT be flagged or stripped
        List<Pair<String, String>> heyHist = Collections.singletonList(
                new Pair<>("おい！", "Hey!")
        );
        assertFalse(OpenAiTranslateClient.INSTANCE.isContextEchoDuplicate(
                "ねえ、こっちに来て！",
                "Hey, come here!",
                heyHist
        ));
        assertNull(OpenAiTranslateClient.INSTANCE.stripLeakedContextPrefix(
                "ねえ、こっちに来て！",
                "Hey, come here!",
                heyHist
        ));

        // Semantically opposite / negated clauses ("我喜欢你。" -> "我不喜欢你，别再和我说话。") must NOT be flagged, stripped, or dropped from batch
        List<Pair<String, String>> negHist = Collections.singletonList(
                new Pair<>("好きだよ。", "我喜欢你。")
        );
        assertFalse(OpenAiTranslateClient.INSTANCE.isContextEchoDuplicate(
                "嫌いだ、もう話しかけるな。",
                "我不喜欢你，别再和我说话。",
                negHist
        ));
        assertNull(OpenAiTranslateClient.INSTANCE.stripLeakedContextPrefix(
                "嫌いだ、もう話しかけるな。",
                "我不喜欢你，别再和我说话。",
                negHist
        ));
        List<String> negBatchSrc = java.util.Arrays.asList("好きだよ。", "嫌いだ、もう話しかけるな。");
        Map<Integer, String> negBatchTr = new LinkedHashMap<>();
        negBatchTr.put(0, "我喜欢你。");
        negBatchTr.put(1, "我不喜欢你，别再和我说话。");
        Map<Integer, String> negBatchOut = OpenAiTranslateClient.INSTANCE.sanitizeBatchTranslations(negBatchSrc, negBatchTr);
        assertEquals(2, negBatchOut.size());
        assertEquals("我喜欢你。", negBatchOut.get(0));
        assertEquals("我不喜欢你，别再和我说话。", negBatchOut.get(1));

        // Lightly paraphrased leading-clause bleed ("马鲁什这么说着，" vs "马鲁什这样说着，...")
        List<Pair<String, String>> fuzzyHist = Collections.singletonList(
                new Pair<>("マルーシュはそう言って、", "马鲁什这么说着，")
        );
        assertTrue(OpenAiTranslateClient.INSTANCE.isContextEchoDuplicate(
                "目に涙を浮かべて部屋に入っていった。",
                "马鲁什这样说着，眼里泛着泪光走进了房间。",
                fuzzyHist
        ));
        assertEquals(
                "眼里泛着泪光走进了房间。",
                OpenAiTranslateClient.INSTANCE.stripLeakedContextPrefix(
                        "目に涙を浮かべて部屋に入っていった。",
                        "马鲁什这样说着，眼里泛着泪光走进了房间。",
                        fuzzyHist
                )
        );

        // Batch sanitizer drops both short exact and fuzzy paraphrased adjacent clause bleed
        List<String> batchSrc = java.util.Arrays.asList(
                "マルーシュはそう言って、",
                "目に涙を浮かべて部屋に入っていった。",
                "俺は何も言えなかった。"
        );
        Map<Integer, String> fuzzyBatch = new LinkedHashMap<>();
        fuzzyBatch.put(0, "马鲁什这么说着，");
        fuzzyBatch.put(1, "马鲁什这样说着，眼里泛着泪光走进了房间。");
        fuzzyBatch.put(2, "我什么也说不出来。");
        Map<Integer, String> sanitizedFuzzy = OpenAiTranslateClient.INSTANCE.sanitizeBatchTranslations(batchSrc, fuzzyBatch);
        assertEquals("马鲁什这么说着，", sanitizedFuzzy.get(0));
        assertNull(sanitizedFuzzy.get(1));
        assertEquals("我什么也说不出来。", sanitizedFuzzy.get(2));

        // Comma-delimited repeated clause inside a single line is collapsed when source has no repetition
        assertEquals(
                "马鲁什这样说着，眼里泛着泪光走进了房间。",
                OpenAiTranslateClient.INSTANCE.sanitizeSingleTranslation(
                        "マルーシュはそう言って、目に涙を浮かべて部屋に入っていった。",
                        "马鲁什这样说着，马鲁什这样说着，眼里泛着泪光走进了房间。"
                )
        );

        // Poisoned cache entry removal persists cleanly
        Context context = RuntimeEnvironment.getApplication();
        String gameKey = "PoisonedCacheRemoveTest";
        AiTranslateCache.Companion.clear(context, gameKey);
        AiTranslateCache cache = AiTranslateCache.Companion.open(context, gameKey);
        String key = AiTranslateCache.Companion.buildKey(
                "目に涙を浮かべて部屋に入っていった。", "简体中文", "", "", AiTranslateConfig.SOURCE_AUTO, "deepseek-flash");
        cache.putByKey(key, "马鲁什这样说着，眼里泛着泪光走进了房间。");
        assertNotNull(cache.getByKey(key, null));
        assertTrue(cache.removeByKey(key, null));
        assertNull(cache.getByKey(key, null));
        cache.flushToDisk();
        AiTranslateCache reopened = AiTranslateCache.Companion.open(context, gameKey);
        assertNull(reopened.getByKey(key, null));
        AiTranslateCache.Companion.clear(context, gameKey);
    }

    @Test
    public void dynamicRollingPrefetchWindowMaintains16BufferAndRefillsBy8() {
        assertEquals(16, AiTranslateConfig.DEFAULT_PREFETCH_COUNT);
        assertEquals(32, AiTranslateConfig.MAX_PREFETCH_COUNT);

        assertEquals(8, PrefetchWindowPlanner.INSTANCE.computeRefillStep(16));
        assertEquals(8, PrefetchWindowPlanner.INSTANCE.computeRefillStep(24));
        assertEquals(8, PrefetchWindowPlanner.INSTANCE.computeRefillStep(32));
        assertEquals(6, PrefetchWindowPlanner.INSTANCE.computeRefillStep(12));
        assertEquals(4, PrefetchWindowPlanner.INSTANCE.computeRefillStep(8));
        assertEquals(3, PrefetchWindowPlanner.INSTANCE.computeRefillStep(3));

        // 1. Cold start (0/16 ready, 2 slots): fast 4-line Wave 1 + 8-line Wave 2 + overflow for remaining 4
        List<Boolean> coldFlags = Collections.nCopies(16, Boolean.FALSE);
        PrefetchWindowPlanner.Plan coldPlan = PrefetchWindowPlanner.INSTANCE.plan(16, coldFlags, 2);
        assertEquals(java.util.Arrays.asList(4, 8), coldPlan.getChunkSizes());
        assertTrue(coldPlan.getHasOverflow());

        // 2. Steady state with 15..9 ready ahead (1..7 uncached): hold off, no 1-line spam
        for (int ready = 15; ready >= 9; ready--) {
            List<Boolean> flags = new java.util.ArrayList<>(16);
            for (int i = 0; i < 16; i++) flags.add(i < ready);
            PrefetchWindowPlanner.Plan holdPlan = PrefetchWindowPlanner.INSTANCE.plan(16, flags, 2);
            assertTrue("Expected hold at ready=" + ready, holdPlan.getChunkSizes().isEmpty());
        }

        // 3. Buffer dropped by 8 (8 ready, 8 uncached): automatically fire ONE 8-line refill batch!
        List<Boolean> refillFlags = new java.util.ArrayList<>(16);
        for (int i = 0; i < 16; i++) refillFlags.add(i < 8);
        PrefetchWindowPlanner.Plan refillPlan = PrefetchWindowPlanner.INSTANCE.plan(16, refillFlags, 2);
        assertEquals(Collections.singletonList(8), refillPlan.getChunkSizes());
        assertFalse(refillPlan.getHasOverflow());

        // 4. Fast-reader low runway (only 3 ready, 13 uncached, 2 slots): recover immediately back to 16
        List<Boolean> fastFlags = new java.util.ArrayList<>(16);
        for (int i = 0; i < 16; i++) fastFlags.add(i < 3);
        PrefetchWindowPlanner.Plan fastPlan = PrefetchWindowPlanner.INSTANCE.plan(16, fastFlags, 2);
        assertEquals(java.util.Arrays.asList(8, 5), fastPlan.getChunkSizes());
        assertFalse(fastPlan.getHasOverflow());

        // 5. Short end-of-scene window (5 lines left, 2 ready, 3 uncached): fetch tail immediately
        List<Boolean> tailFlags = java.util.Arrays.asList(true, true, false, false, false);
        PrefetchWindowPlanner.Plan tailPlan = PrefetchWindowPlanner.INSTANCE.plan(16, tailFlags, 2);
        assertEquals(Collections.singletonList(3), tailPlan.getChunkSizes());
        assertFalse(tailPlan.getHasOverflow());

        // 6. Cold start with 3 concurrent slots fills all 16 lines in one parallel wave [4, 8, 4]
        PrefetchWindowPlanner.Plan coldPlan3 = PrefetchWindowPlanner.INSTANCE.plan(16, coldFlags, 3);
        assertEquals(java.util.Arrays.asList(4, 8, 4), coldPlan3.getChunkSizes());
        assertFalse(coldPlan3.getHasOverflow());
    }

    @Test
    public void cacheSanitizedFlagAndExtendedFastThinkingHintsWork() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        String gameKey = "unit_test_sanitized_flag_" + System.nanoTime();
        AiTranslateCache cache = AiTranslateCache.Companion.open(context, gameKey);
        String key = AiTranslateCache.Companion.buildKey("おはよう", "简体中文", "", "", AiTranslateConfig.SOURCE_AUTO, "m");
        assertFalse(cache.isKeySanitized(key));
        cache.putByKey(key, "早上好", true);
        assertTrue(cache.isKeySanitized(key));
        cache.flushToDisk();

        // Reloaded disk entries start unmarked until sanitized once on first read.
        AiTranslateCache reopened = AiTranslateCache.Companion.open(context, gameKey);
        assertEquals("早上好", reopened.getByKey(key, null));
        assertFalse(reopened.isKeySanitized(key));
        reopened.markKeySanitized(key);
        assertTrue(reopened.isKeySanitized(key));
        reopened.removeByKey(key, null);
        assertFalse(reopened.isKeySanitized(key));
        AiTranslateCache.Companion.clear(context, gameKey);

        JSONObject sfQwen = new JSONObject();
        assertTrue(OpenAiTranslateClient.INSTANCE.applyFastThinkingHint$app_debug(
                sfQwen, "https://api.siliconflow.cn/v1", "Qwen/Qwen3-32B"));
        assertFalse(sfQwen.getBoolean("enable_thinking"));

        JSONObject orGem = new JSONObject();
        assertTrue(OpenAiTranslateClient.INSTANCE.applyFastThinkingHint$app_debug(
                orGem, "https://openrouter.ai/api/v1", "google/gemini-2.5-flash"));
        assertEquals("none", orGem.getString("reasoning_effort"));
    }

    @Test
    public void paraphrasedQuestionsDetectedWhileStatementVsQuestionPreserved() {
        List<Pair<String, String>> qHist = Collections.singletonList(
                new Pair<>("もう帰るの？", "现在就回家吗？")
        );
        // Paraphrased question echo keeps its trailing '?' / '？' metadata so mood matches -> caught!
        assertTrue(OpenAiTranslateClient.INSTANCE.isContextEchoDuplicate(
                "門はもう閉まっていた。",
                "现在要回家吗？门已经关了。",
                qHist
        ));
        assertEquals(
                "门已经关了。",
                OpenAiTranslateClient.INSTANCE.stripLeakedContextPrefix(
                        "門はもう閉まっていた。",
                        "现在要回家吗？门已经关了。",
                        qHist
                )
        );
        // Combined '！？' separator also preserves question mood.
        assertTrue(OpenAiTranslateClient.INSTANCE.isContextEchoDuplicate(
                "門はもう閉まっていた。",
                "现在要回家吗！？门已经关了。",
                qHist
        ));
        // Legitimate statement vs previous question has mismatched question mood -> preserved!
        assertFalse(OpenAiTranslateClient.INSTANCE.isContextEchoDuplicate(
                "今すぐ帰る。門はもう閉まっていた。",
                "现在要回家了。门已经关了。",
                qHist
        ));
        assertNull(OpenAiTranslateClient.INSTANCE.stripLeakedContextPrefix(
                "今すぐ帰る。門はもう閉まっていた。",
                "现在要回家了。门已经关了。",
                qHist
        ));

        // Batch sanitizer mirrors the same question-mood preservation & paraphrased question rejection.
        List<String> batchSrc = java.util.Arrays.asList(
                "もう帰るの？",
                "門はもう閉まっていた。",
                "俺は何も言えなかった。"
        );
        Map<Integer, String> echoQBatch = new LinkedHashMap<>();
        echoQBatch.put(0, "现在就回家吗？");
        echoQBatch.put(1, "现在要回家吗？门已经关了。");
        echoQBatch.put(2, "我什么也说不出来。");
        Map<Integer, String> echoQOut = OpenAiTranslateClient.INSTANCE.sanitizeBatchTranslations(batchSrc, echoQBatch);
        assertEquals("现在就回家吗？", echoQOut.get(0));
        assertNull(echoQOut.get(1));
        assertEquals("我什么也说不出来。", echoQOut.get(2));

        Map<Integer, String> stmtBatch = new LinkedHashMap<>();
        stmtBatch.put(0, "现在就回家吗？");
        stmtBatch.put(1, "现在要回家了。门已经关了。");
        stmtBatch.put(2, "我什么也说不出来。");
        Map<Integer, String> stmtOut = OpenAiTranslateClient.INSTANCE.sanitizeBatchTranslations(batchSrc, stmtBatch);
        assertEquals(3, stmtOut.size());
        assertEquals("现在要回家了。门已经关了。", stmtOut.get(1));
    }

    @Test
    public void pollTranslateForInjectVerifiesCrossBatchPrefetchEchoStatelesslyWithoutLooping() throws Exception {
        final java.util.concurrent.CountDownLatch allowPrefetchReply = new java.util.concurrent.CountDownLatch(1);
        final java.util.concurrent.CountDownLatch prefetchStarted = new java.util.concurrent.CountDownLatch(1);
        final java.util.concurrent.atomic.AtomicInteger singleCallCount = new java.util.concurrent.atomic.AtomicInteger(0);
        final java.util.concurrent.atomic.AtomicInteger batchCallCount = new java.util.concurrent.atomic.AtomicInteger(0);
        final java.util.concurrent.atomic.AtomicBoolean serverRunning = new java.util.concurrent.atomic.AtomicBoolean(true);

        final java.net.ServerSocket server = new java.net.ServerSocket(0, 16, java.net.InetAddress.getByName("127.0.0.1"));
        final java.util.concurrent.ExecutorService serverPool = java.util.concurrent.Executors.newCachedThreadPool();
        serverPool.execute(() -> {
            while (serverRunning.get()) {
                try {
                    final java.net.Socket sock = server.accept();
                    serverPool.execute(() -> {
                        try (java.net.Socket s = sock) {
                            java.io.InputStream in = s.getInputStream();
                            java.io.ByteArrayOutputStream headerBuf = new java.io.ByteArrayOutputStream();
                            int prev = 0, b;
                            int crlfStage = 0;
                            while ((b = in.read()) != -1) {
                                headerBuf.write(b);
                                if ((crlfStage == 0 && b == '\r') || (crlfStage == 1 && b == '\n') ||
                                        (crlfStage == 2 && b == '\r') || (crlfStage == 3 && b == '\n')) {
                                    crlfStage++;
                                    if (crlfStage == 4) break;
                                } else {
                                    crlfStage = (b == '\r') ? 1 : 0;
                                }
                                prev = b;
                            }
                            String headers = headerBuf.toString("UTF-8");
                            int contentLength = 0;
                            for (String line : headers.split("\r\n")) {
                                if (line.toLowerCase(java.util.Locale.ROOT).startsWith("content-length:")) {
                                    contentLength = Integer.parseInt(line.substring("content-length:".length()).trim());
                                }
                            }
                            byte[] bodyBytes = new byte[contentLength];
                            int off = 0;
                            while (off < contentLength) {
                                int n = in.read(bodyBytes, off, contentLength - off);
                                if (n < 0) break;
                                off += n;
                            }
                            String reqBody = new String(bodyBytes, 0, off, StandardCharsets.UTF_8);
                            String replyContent;
                            if (reqBody.contains("[1]") && reqBody.contains("[2]")) {
                                batchCallCount.incrementAndGet();
                                prefetchStarted.countDown();
                                allowPrefetchReply.await(5, java.util.concurrent.TimeUnit.SECONDS);
                                replyContent = "[1] 马鲁什这样说着，眼里泛着泪光走进了房间。\n[2] 我什么也说不出来。";
                            } else {
                                int call = singleCallCount.incrementAndGet();
                                replyContent = (call == 1) ? "眼里泛着泪光走进了房间。" : "意外重复调用";
                            }
                            JSONObject resp = new JSONObject();
                            org.json.JSONArray choices = new org.json.JSONArray();
                            JSONObject choice = new JSONObject();
                            JSONObject msg = new JSONObject();
                            msg.put("content", replyContent);
                            choice.put("message", msg);
                            choices.put(choice);
                            resp.put("choices", choices);
                            byte[] out = resp.toString().getBytes(StandardCharsets.UTF_8);
                            String httpHead = "HTTP/1.1 200 OK\r\n" +
                                    "Content-Type: application/json\r\n" +
                                    "Content-Length: " + out.length + "\r\n" +
                                    "Connection: close\r\n\r\n";
                            java.io.OutputStream os = s.getOutputStream();
                            os.write(httpHead.getBytes(StandardCharsets.US_ASCII));
                            os.write(out);
                            os.flush();
                        } catch (Throwable ignored) {
                        }
                    });
                } catch (Throwable ignored) {
                }
            }
        });

        FloatingTranslatorOverlay overlay = null;
        Context appCtx = RuntimeEnvironment.getApplication();
        String gameKey = "poll_echo_verify_" + System.nanoTime();
        try {
            AiTranslateCache.Companion.clear(appCtx, gameKey);
            AiTranslateCache testCache = AiTranslateCache.Companion.open(appCtx, gameKey);
            AiTranslateConfig.EffectiveConfig eff = new AiTranslateConfig.EffectiveConfig(
                    1L,
                    gameKey,
                    true,
                    AiTranslateConfig.MODE_INJECT,
                    "http://127.0.0.1:" + server.getLocalPort() + "/v1",
                    "test-key",
                    "test-model",
                    AiTranslateConfig.SOURCE_AUTO,
                    AiTranslateConfig.DEFAULT_TARGET_LANG,
                    "",
                    "",
                    AiTranslateConfig.DEFAULT_CONTEXT_TURNS,
                    AiTranslateConfig.DEFAULT_TIMEOUT_SECONDS,
                    AiTranslateConfig.DEFAULT_TEMPERATURE,
                    true,
                    false,
                    AiTranslateConfig.DEFAULT_FONT_SIZE_SP,
                    AiTranslateConfig.DEFAULT_ALPHA_PERCENT,
                    AiTranslateConfig.UNSET_OVERLAY_POS,
                    AiTranslateConfig.UNSET_OVERLAY_POS,
                    16,
                    false
            );

            // Pre-populate line 1 in cache so it displays immediately and seeds recentContext.
            String line1Src = "マルーシュはそう言って、";
            String line1Key = AiTranslateCache.Companion.buildKey(
                    line1Src, eff.getTargetLanguage(), eff.getGlossary(),
                    eff.getCustomPrompt(), eff.getSourceLanguage(), eff.getModel());
            testCache.putByKey(line1Key, "马鲁什这么说着，", true);

            overlay = new FloatingTranslatorOverlay(new ElfGameActivity());
            overlay.configureForTest$app_debug(eff, testCache);

            // Step 1: Display line 1 -> records ("マルーシュはそう言って、", "马鲁什这么说着，") in recentContext.
            assertEquals("马鲁什这么说着，", overlay.beginTranslateForInject(line1Src, false));

            // Step 2: Launch background prefetch for line 2 + line 3 (held on server until begin runs).
            String line2Src = "目に涙を浮かべて部屋に入っていった。";
            String line3Src = "俺は何も言えなかった。";
            overlay.prefetchBatchForInject(java.util.Arrays.asList(line2Src, line3Src), false);
            assertTrue("Prefetch batch should start", prefetchStarted.await(5, java.util.concurrent.TimeUnit.SECONDS));

            // Step 3: Player advances to line 2 while prefetch is still running -> begin returns pending "".
            assertEquals("", overlay.beginTranslateForInject(line2Src, false));

            // Step 4: Release prefetch response containing the cross-batch echo.
            allowPrefetchReply.countDown();

            // Step 5: Poll until stateless verification completes; must NEVER deliver the echoed text!
            String finalDelivered = null;
            long deadline = System.currentTimeMillis() + 5000L;
            while (System.currentTimeMillis() < deadline) {
                String polled = overlay.pollTranslateForInject(line2Src);
                assertNotNull("Poll must stay pending during stateless verification, not abort with null", polled);
                if (!polled.isEmpty()) {
                    assertFalse("Poll must not deliver unchecked cross-batch echo",
                            polled.contains("马鲁什这样说着"));
                    finalDelivered = polled;
                    break;
                }
                Thread.sleep(15L);
            }
            assertEquals("眼里泛着泪光走进了房间。", finalDelivered);
            assertEquals(1, batchCallCount.get());
            assertEquals("Stateless verification should run exactly once", 1, singleCallCount.get());

            // Step 6: Polling/beginning the verified line again delivers immediately without re-verifying.
            assertEquals("眼里泛着泪光走进了房间。", overlay.pollTranslateForInject(line2Src));
            assertEquals(1, singleCallCount.get());
        } finally {
            serverRunning.set(false);
            try { server.close(); } catch (Throwable ignored) {}
            serverPool.shutdownNow();
            if (overlay != null) {
                overlay.destroy();
            }
            AiTranslateCache.Companion.clear(appCtx, gameKey);
        }
    }

    @Test
    public void failedStatelessVerificationPreservesExistingCachedTranslationForOfflinePlayback() throws Exception {
        final java.util.concurrent.atomic.AtomicInteger verifyAttempts = new java.util.concurrent.atomic.AtomicInteger(0);
        final java.util.concurrent.atomic.AtomicBoolean serverRunning = new java.util.concurrent.atomic.AtomicBoolean(true);

        final java.net.ServerSocket server = new java.net.ServerSocket(0, 16, java.net.InetAddress.getByName("127.0.0.1"));
        final java.util.concurrent.ExecutorService serverPool = java.util.concurrent.Executors.newCachedThreadPool();
        serverPool.execute(() -> {
            while (serverRunning.get()) {
                try {
                    final java.net.Socket sock = server.accept();
                    serverPool.execute(() -> {
                        try (java.net.Socket s = sock) {
                            verifyAttempts.incrementAndGet();
                            String httpResp = "HTTP/1.1 500 Internal Server Error\r\n" +
                                    "Content-Type: application/json\r\n" +
                                    "Content-Length: 2\r\n" +
                                    "Connection: close\r\n\r\n{}";
                            java.io.OutputStream os = s.getOutputStream();
                            os.write(httpResp.getBytes(StandardCharsets.US_ASCII));
                            os.flush();
                        } catch (Throwable ignored) {
                        }
                    });
                } catch (Throwable ignored) {
                }
            }
        });

        FloatingTranslatorOverlay overlay = null;
        Context appCtx = RuntimeEnvironment.getApplication();
        String gameKey = "failed_verify_keep_cache_" + System.nanoTime();
        try {
            AiTranslateCache.Companion.clear(appCtx, gameKey);
            AiTranslateCache testCache = AiTranslateCache.Companion.open(appCtx, gameKey);
            AiTranslateConfig.EffectiveConfig eff = new AiTranslateConfig.EffectiveConfig(
                    1L,
                    gameKey,
                    true,
                    AiTranslateConfig.MODE_INJECT,
                    "http://127.0.0.1:" + server.getLocalPort() + "/v1",
                    "test-key",
                    "test-model",
                    AiTranslateConfig.SOURCE_AUTO,
                    AiTranslateConfig.DEFAULT_TARGET_LANG,
                    "",
                    "",
                    AiTranslateConfig.DEFAULT_CONTEXT_TURNS,
                    AiTranslateConfig.DEFAULT_TIMEOUT_SECONDS,
                    AiTranslateConfig.DEFAULT_TEMPERATURE,
                    true,
                    false,
                    AiTranslateConfig.DEFAULT_FONT_SIZE_SP,
                    AiTranslateConfig.DEFAULT_ALPHA_PERCENT,
                    AiTranslateConfig.UNSET_OVERLAY_POS,
                    AiTranslateConfig.UNSET_OVERLAY_POS,
                    16,
                    false
            );

            String line1Src = "もう話しかけないで。";
            String line2Src = "本当に疲れたから放っておいて。";
            String line1Key = AiTranslateCache.Companion.buildKey(
                    line1Src, eff.getTargetLanguage(), eff.getGlossary(),
                    eff.getCustomPrompt(), eff.getSourceLanguage(), eff.getModel());
            String line2Key = AiTranslateCache.Companion.buildKey(
                    line2Src, eff.getTargetLanguage(), eff.getGlossary(),
                    eff.getCustomPrompt(), eff.getSourceLanguage(), eff.getModel());
            testCache.putByKey(line1Key, "别再跟我说话。", true);
            testCache.putByKey(line2Key, "别再跟我说话，我累了。", true);
            testCache.flushToDisk();

            overlay = new FloatingTranslatorOverlay(new ElfGameActivity());
            overlay.configureForTest$app_debug(eff, testCache);

            assertEquals("别再跟我说话。", overlay.beginTranslateForInject(line1Src, false));
            assertEquals("", overlay.beginTranslateForInject(line2Src, false));

            String delivered = null;
            long deadline = System.currentTimeMillis() + 5000L;
            while (System.currentTimeMillis() < deadline) {
                String polled = overlay.pollTranslateForInject(line2Src);
                assertNotNull("Failed verification must not drop usable cache hit", polled);
                if (!polled.isEmpty()) {
                    delivered = polled;
                    break;
                }
                Thread.sleep(15L);
            }
            assertEquals("别再跟我说话，我累了。", delivered);
            assertEquals(1, verifyAttempts.get());

            testCache.flushToDisk();
            AiTranslateCache reopened = AiTranslateCache.Companion.open(appCtx, gameKey);
            assertEquals("别再跟我说话，我累了。", reopened.getByKey(line2Key, null));
        } finally {
            serverRunning.set(false);
            try { server.close(); } catch (Throwable ignored) {}
            serverPool.shutdownNow();
            if (overlay != null) {
                overlay.destroy();
            }
            AiTranslateCache.Companion.clear(appCtx, gameKey);
        }
    }

    @Test
    public void settingsActivityShowsAi5winFallbackHintForAi5Games() {
        Context context = RuntimeEnvironment.getApplication();

        Intent ai6Intent = new Intent(context, AiTranslateSettingsActivity.class);
        ai6Intent.putExtra(AiTranslateSettingsActivity.EXTRA_GAME_ID, "biniku");
        ai6Intent.putExtra(AiTranslateSettingsActivity.EXTRA_GAME_KEY, "binikuHintTest");
        AiTranslateSettingsActivity ai6Act = Robolectric
                .buildActivity(AiTranslateSettingsActivity.class, ai6Intent).create().resume().get();
        android.widget.TextView ai6Hint = ai6Act.findViewById(R.id.ai_mode_hint);
        assertEquals(ai6Act.getString(R.string.ai_translate_mode_inject_hint), ai6Hint.getText().toString());

        Intent ai5Intent = new Intent(context, AiTranslateSettingsActivity.class);
        ai5Intent.putExtra(AiTranslateSettingsActivity.EXTRA_GAME_ID, "yuno");
        ai5Intent.putExtra(AiTranslateSettingsActivity.EXTRA_GAME_KEY, "yunoHintTest");
        AiTranslateSettingsActivity ai5Act = Robolectric
                .buildActivity(AiTranslateSettingsActivity.class, ai5Intent).create().resume().get();
        android.widget.TextView ai5Hint = ai5Act.findViewById(R.id.ai_mode_hint);
        assertEquals(ai5Act.getString(R.string.ai_translate_mode_inject_hint_ai5), ai5Hint.getText().toString());
    }
}
