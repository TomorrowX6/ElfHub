package io.github.elfhub;

import android.app.Activity;
import android.app.ActivityManager;
import android.content.ActivityNotFoundException;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.os.Environment;
import android.view.View;
import android.view.WindowManager;
import android.widget.AdapterView;
import android.widget.ListView;
import android.widget.Switch;
import android.widget.TextView;

import org.junit.After;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.Robolectric;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.Shadows;
import org.robolectric.android.controller.ActivityController;
import org.robolectric.annotation.Config;
import org.robolectric.shadows.ShadowActivityManager;
import org.robolectric.shadows.ShadowToast;

import java.io.File;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;
import static org.junit.Assert.fail;

@RunWith(RobolectricTestRunner.class)
@Config(sdk = 34)
public class AliceHubParityTest {

    @After
    public void tearDown() {
        Context ctx = RuntimeEnvironment.getApplication();
        AppSettings.INSTANCE.setPublicStorageDirectory(ctx, null);
        AppSettings.INSTANCE.setLanguageMode(ctx, AppSettings.LANG_AUTO);
        AppSettings.INSTANCE.clearRunningGameIdSync(ctx);
        DeveloperConfig.INSTANCE.reset(ctx);
        OpenAiTranslateClient.INSTANCE.resetRateLimitStateForTest$app_debug();
        OnlineInstaller.INSTANCE.resetLowSpeedStallConfigForTests();
        ShadowToast.reset();
    }

    // ---- PR #382: Shared OEM-first DocumentPickerLauncher ----

    public static class PickerTestActivity extends Activity {
        int startCount = 0;
        Intent lastIntent;
        RuntimeException failFirstWith;

        @Override
        public void startActivityForResult(Intent intent, int requestCode) {
            startCount++;
            lastIntent = intent;
            if (startCount == 1 && failFirstWith != null) {
                throw failFirstWith;
            }
        }
    }

    @Test
    public void documentPickerPrefersOpenDocumentAndFallsBackToGetContent() {
        try (ActivityController<PickerTestActivity> ctrl =
                     Robolectric.buildActivity(PickerTestActivity.class).create()) {
            PickerTestActivity act = ctrl.get();
            assertTrue(DocumentPickerLauncher.INSTANCE.launch(act, 101, true, "Pick"));
            assertEquals(1, act.startCount);
            assertEquals(Intent.ACTION_OPEN_DOCUMENT, act.lastIntent.getAction());
            assertTrue(act.lastIntent.getBooleanExtra(Intent.EXTRA_ALLOW_MULTIPLE, false));

            act.startCount = 0;
            act.failFirstWith = new SecurityException("OEM denied");
            assertTrue(DocumentPickerLauncher.INSTANCE.launch(act, 102, false, "Pick File"));
            assertEquals(2, act.startCount);
            assertEquals(Intent.ACTION_CHOOSER, act.lastIntent.getAction());
            Intent inner = act.lastIntent.getParcelableExtra(Intent.EXTRA_INTENT);
            assertNotNull(inner);
            assertEquals(Intent.ACTION_GET_CONTENT, inner.getAction());

            act.startCount = 0;
            act.failFirstWith = new ActivityNotFoundException("missing");
            assertTrue(DocumentPickerLauncher.INSTANCE.launch(act, 103, false, null));
            assertEquals(2, act.startCount);
            assertEquals(Intent.ACTION_GET_CONTENT, act.lastIntent.getAction());
        }
    }

    // ---- PR #383: FolderPickerLauncher & Custom Public Storage Directory ----

    @Test
    public void folderPickerPrefersOemOpenDocumentTreeAndFallsBackOnError() {
        try (ActivityController<PickerTestActivity> ctrl =
                     Robolectric.buildActivity(PickerTestActivity.class).create()) {
            PickerTestActivity act = ctrl.get();
            assertTrue(FolderPickerLauncher.INSTANCE.launch(act, 201));
            assertEquals(1, act.startCount);
            assertEquals(Intent.ACTION_OPEN_DOCUMENT_TREE, act.lastIntent.getAction());
            assertNull(act.lastIntent.getPackage());

            act.startCount = 0;
            act.failFirstWith = new SecurityException("OEM folder picker denied");
            assertTrue(FolderPickerLauncher.INSTANCE.launch(act, 202));
            assertEquals(2, act.startCount);
            assertEquals(Intent.ACTION_OPEN_DOCUMENT_TREE, act.lastIntent.getAction());
            assertEquals("com.android.documentsui", act.lastIntent.getPackage());
        }
    }

    @Test
    public void customPublicStorageDirectoryAndManualPathResolutionWork() {
        Context ctx = RuntimeEnvironment.getApplication();
        File defaultDir = AppStorage.INSTANCE.defaultSharedStorageDirectory();
        assertTrue(AppStorage.INSTANCE.isUsingDefaultSharedStorageDirectory(ctx));
        assertEquals(defaultDir.getAbsolutePath(), AppStorage.INSTANCE.sharedStorageDirectory(ctx).getAbsolutePath());

        File customDir = new File(defaultDir.getParentFile(), "CustomElfStorage");
        AppSettings.INSTANCE.setPublicStorageDirectory(ctx, customDir.getAbsolutePath());
        assertFalse(AppStorage.INSTANCE.isUsingDefaultSharedStorageDirectory(ctx));
        assertEquals(customDir.getAbsolutePath(), AppStorage.INSTANCE.sharedStorageDirectory(ctx).getAbsolutePath());

        AppSettings.INSTANCE.setPublicStorageDirectory(ctx, null);
        assertTrue(AppStorage.INSTANCE.isUsingDefaultSharedStorageDirectory(ctx));

        // LinkedGameStorage /sdcard alias resolution
        File extRoot = Environment.getExternalStorageDirectory();
        assertEquals(extRoot, LinkedGameStorage.INSTANCE.resolveManualPath("/sdcard"));
        assertEquals(extRoot, LinkedGameStorage.INSTANCE.resolveManualPath("sdcard"));
        assertEquals(new File(extRoot, "ElfHub/MyGame"),
                LinkedGameStorage.INSTANCE.resolveManualPath("sdcard/ElfHub/MyGame"));
        assertEquals(new File(extRoot, "Games/Kawa2"),
                LinkedGameStorage.INSTANCE.resolveManualPath("/sdcard/Games/Kawa2"));

        // PublicStorageDirectoryUi.manualPathCheckDirectory strips trailing /ElfHub segment
        File existingBase = ctx.getCacheDir();
        assertEquals(existingBase,
                PublicStorageDirectoryUi.INSTANCE.manualPathCheckDirectory(new File(existingBase, "ElfHub")));
        File customLeaf = new File(existingBase, "MyCustomRoot");
        assertEquals(customLeaf,
                PublicStorageDirectoryUi.INSTANCE.manualPathCheckDirectory(customLeaf));
    }

    // ---- PR #380: Independent Game Task Window & Restart Hint ----

    @Test
    public void elfGameActivityManifestHasIndependentTaskAndAutoRemoveFromRecents() throws Exception {
        Context ctx = RuntimeEnvironment.getApplication();
        ActivityInfo info = ctx.getPackageManager().getActivityInfo(
                new ComponentName(ctx, ElfGameActivity.class),
                PackageManager.GET_META_DATA
        );
        assertEquals(ctx.getPackageName() + ".game", info.taskAffinity);
        assertEquals(ActivityInfo.LAUNCH_SINGLE_TASK, info.launchMode);
        assertTrue((info.flags & ActivityInfo.FLAG_AUTO_REMOVE_FROM_RECENTS) != 0);
    }

    @Test
    public void gameHubBuildGameLaunchIntentUsesNewTaskFlagsForResumeAndFreshLaunch() {
        Context ctx = RuntimeEnvironment.getApplication();
        ElfCatalogEntry entry = GameCatalog.INSTANCE.getEntries().get(0);
        File fakeRoot = new File(ctx.getCacheDir(), "fake_game_" + entry.getId());
        fakeRoot.mkdirs();
        InstalledGame installed = new InstalledGame(
                entry,
                fakeRoot,
                entry.getEngine(),
                false,
                null,
                null,
                false,
                null
        );

        Intent hubIntent = new Intent(ctx, GameHubActivity.class)
                .putExtra(GameHubActivity.EXTRA_GAME_ID, entry.getId());
        try (ActivityController<GameHubActivity> ctrl =
                     Robolectric.buildActivity(GameHubActivity.class, hubIntent).create()) {
            GameHubActivity hub = ctrl.get();

            Intent resumeIntent = hub.buildGameLaunchIntent$app_debug(installed, fakeRoot, false);
            int expectedResumeFlags = Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP;
            assertEquals(expectedResumeFlags, resumeIntent.getFlags() & expectedResumeFlags);
            assertEquals(0, resumeIntent.getFlags() & Intent.FLAG_ACTIVITY_CLEAR_TASK);

            Intent freshIntent = hub.buildGameLaunchIntent$app_debug(installed, fakeRoot, true);
            int expectedFreshFlags = Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK;
            assertEquals(expectedFreshFlags, freshIntent.getFlags() & expectedFreshFlags);
        } finally {
            fakeRoot.delete();
        }
    }

    @Test
    public void gameRestartHintOnlyShowsWhenTargetGameProcessIsRunning() {
        Context ctx = RuntimeEnvironment.getApplication();
        ActivityManager am = (ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
        ShadowActivityManager sam = Shadows.shadowOf(am);
        sam.setProcesses(Collections.emptyList());

        assertFalse(GameRestartHint.INSTANCE.showIfGameRunning(ctx));
        assertFalse(GameRestartHint.INSTANCE.showIfSameGameRunning(ctx, "kawa2"));
        assertNull(ShadowToast.getLatestToast());

        ActivityManager.RunningAppProcessInfo proc = new ActivityManager.RunningAppProcessInfo(
                ctx.getPackageName() + ":game",
                4242,
                new String[]{ctx.getPackageName()}
        );
        sam.setProcesses(Collections.singletonList(proc));
        AppSettings.INSTANCE.setRunningGameIdSync(ctx, "kawa2");

        assertFalse(GameRestartHint.INSTANCE.showIfSameGameRunning(ctx, "biniku"));
        assertNull(ShadowToast.getLatestToast());

        assertTrue(GameRestartHint.INSTANCE.showIfSameGameRunning(ctx, "kawa2"));
        assertEquals(ctx.getString(R.string.game_restart_required_toast), ShadowToast.getTextOfLatestToast());

        ShadowToast.reset();
        assertTrue(GameRestartHint.INSTANCE.showIfGameRunning(ctx));
        assertEquals(ctx.getString(R.string.game_restart_required_toast), ShadowToast.getTextOfLatestToast());
    }

    // ---- PR #359 + #379: Favorites Filter Tab, Empty-Favorites Crash Guard & ChipFlowLayout ----

    @Test
    public void emptyFavoritesFilterDoesNotCrashAndRendersEmptyHint() {
        Context ctx = RuntimeEnvironment.getApplication();
        AppSettings.INSTANCE.completeOnboarding(ctx, false);
        try (ActivityController<LauncherActivity> ctrl =
                     Robolectric.buildActivity(LauncherActivity.class).setup()) {
            LauncherActivity act = ctrl.get();
            View favChip = act.findViewById(R.id.chip_filter_favorites);
            assertNotNull(favChip);
            favChip.performClick();

            ListView lv = act.findViewById(R.id.list);
            assertNotNull(lv);
            assertEquals(0, lv.getAdapter().getCount());
            assertEquals(AdapterView.INVALID_ROW_ID, lv.getAdapter().getItemId(0));
            assertEquals(AdapterView.INVALID_ROW_ID, lv.getAdapter().getItemId(-1));

            TextView emptyView = act.findViewById(R.id.search_empty_view);
            assertEquals(View.VISIBLE, emptyView.getVisibility());
            assertEquals(act.getString(R.string.launcher_empty_favorites), emptyView.getText().toString());
        }
    }

    @Test
    public void chipFlowLayoutWrapsChildrenAcrossLines() {
        Context ctx = RuntimeEnvironment.getApplication();
        ChipFlowLayout flow = new ChipFlowLayout(ctx);
        for (int i = 0; i < 4; i++) {
            View child = new View(ctx);
            child.setLayoutParams(new android.view.ViewGroup.LayoutParams(60, 20));
            flow.addView(child);
        }
        flow.measure(
                View.MeasureSpec.makeMeasureSpec(130, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED)
        );
        flow.layout(0, 0, flow.getMeasuredWidth(), flow.getMeasuredHeight());
        assertTrue("Expected wrapped height for 2+ rows, got " + flow.getMeasuredHeight(),
                flow.getMeasuredHeight() >= 40);
        assertTrue("Expected third chip on second line", flow.getChildAt(2).getTop() >= 20);
    }

    // ---- PR #357: Configurable Keep-Screen-On ----

    @Test
    public void keepScreenOnDefaultsTrueAppliesWindowFlagAndPersistsAcrossDevReset() {
        Context ctx = RuntimeEnvironment.getApplication();
        assertTrue(GameScreenOn.INSTANCE.isEnabled(ctx));

        DeveloperConfig.INSTANCE.update(ctx, cfg -> cfg.copy(
                cfg.getFullLogEnabled(),
                cfg.getSdlVerboseLog(),
                cfg.getShowPerfHud(),
                cfg.getShowTouchDebug(),
                cfg.getVsyncOverride(),
                cfg.getAudioDriverOverride(),
                cfg.getExtraEngineArgs(),
                false
        ));
        assertFalse(GameScreenOn.INSTANCE.isEnabled(ctx));

        // Resetting developer options must preserve keepScreenOn preference
        DeveloperConfig.INSTANCE.reset(ctx);
        assertFalse(GameScreenOn.INSTANCE.isEnabled(ctx));

        try (ActivityController<SettingsActivity> ctrl =
                     Robolectric.buildActivity(SettingsActivity.class).setup()) {
            SettingsActivity act = ctrl.get();
            Switch sw = act.findViewById(R.id.switch_settings_keep_screen_on);
            assertNotNull(sw);
            assertFalse(sw.isChecked());

            GameScreenOn.INSTANCE.apply(act.getWindow(), true);
            assertTrue((act.getWindow().getAttributes().flags & WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) != 0);
            assertTrue(act.getWindow().getDecorView().getKeepScreenOn());

            GameScreenOn.INSTANCE.apply(act.getWindow(), false);
            assertEquals(0, act.getWindow().getAttributes().flags & WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            assertFalse(act.getWindow().getDecorView().getKeepScreenOn());
        }
    }

    // ---- PR #340: Virtual Gamepad ABXY / BAYX Toggle ----

    @Test
    public void virtualGamepadAbxyLayoutPersistsAndMigratesPresetControls() {
        Context ctx = RuntimeEnvironment.getApplication();
        GamepadBridge.INSTANCE.saveVirtualAbxyNintendoLayout(ctx, false);
        assertFalse(GamepadBridge.INSTANCE.loadVirtualAbxyNintendoLayout(ctx));

        GamepadBridge.INSTANCE.saveVirtualAbxyNintendoLayout(ctx, true);
        assertTrue(GamepadBridge.INSTANCE.loadVirtualAbxyNintendoLayout(ctx));

        GamepadProfile migrated = GamepadBridge.INSTANCE.withVirtualAbxySwapButton(new GamepadProfile());
        int swapCount = 0;
        for (VirtualControlSpec spec : migrated.getVirtual().getControls()) {
            if (GamepadBridge.VIRTUAL_SWAP_ABXY_ID.equals(spec.getId())) {
                swapCount++;
            }
        }
        assertEquals(1, swapCount);

        GamepadBridge.INSTANCE.saveVirtualAbxyNintendoLayout(ctx, false);
    }

    // ---- Audio Mixer Persistence & Clamping ----

    @Test
    public void audioMixerConfigClampsAndPersistsPerGame() {
        Context ctx = RuntimeEnvironment.getApplication();
        AudioMixerConfig raw = new AudioMixerConfig(-20, 150, 65, 30, 0xFF);
        AudioMixerConfig clamped = raw.clamped();
        assertEquals(0, clamped.getMasterPct());
        assertEquals(100, clamped.getBgmPct());
        assertEquals(65, clamped.getSePct());
        assertEquals(30, clamped.getVoicePct());
        assertEquals(AudioMixerDialog.MUTE_ALL_MASK, clamped.getMuteMask());
        assertEquals(0.65f, clamped.linearGainForBus(AudioMixerDialog.BUS_SE), 0.0001f);
        assertTrue(clamped.isBusMuted(AudioMixerDialog.BUS_VOICE));

        AudioMixerConfig saved = AudioMixerDialog.save(ctx, "kawa2",
                new AudioMixerConfig(80, 50, 75, 90, AudioMixerDialog.MUTE_BGM));
        assertEquals(saved, AudioMixerDialog.load(ctx, "kawa2"));
        assertTrue(AudioMixerDialog.load(ctx, "biniku").isDefault());

        AudioMixerConfig reset = AudioMixerDialog.reset(ctx, "kawa2");
        assertTrue(reset.isDefault());
        assertTrue(AudioMixerDialog.load(ctx, "kawa2").isDefault());
    }

    // ---- Clean Floating Screenshot Overlay Prefs ----

    @Test
    public void screenshotOverlayPrefsPersistPerGameAndClampPosition() {
        Context ctx = RuntimeEnvironment.getApplication();
        assertFalse(ElfFloatingOverlay.isScreenshotOverlayEnabled(ctx, "kawa2"));
        ElfFloatingOverlay.setScreenshotOverlayEnabled(ctx, "kawa2", true);
        assertTrue(ElfFloatingOverlay.isScreenshotOverlayEnabled(ctx, "kawa2"));
        assertFalse(ElfFloatingOverlay.isScreenshotOverlayEnabled(ctx, "biniku"));

        ElfFloatingOverlay.setScreenshotOverlayPosition(ctx, "kawa2", 1.5f, -0.2f);
        kotlin.Pair<Float, Float> pos = ElfFloatingOverlay.getScreenshotOverlayPosition(ctx, "kawa2");
        assertEquals(1.0f, pos.getFirst(), 0.0001f);
        assertEquals(0.0f, pos.getSecond(), 0.0001f);
        assertTrue(ElfFloatingOverlay.hasCustomScreenshotOverlayPosition(pos));
        ElfFloatingOverlay.setScreenshotOverlayEnabled(ctx, "kawa2", false);
    }

    // ---- Online Download Low-Speed Stall Detector ----

    @Test
    public void lowSpeedStallDetectorTriggersEscalatesAndResetsOnRecovery() {
        OnlineInstaller.LowSpeedStallDetector.Config cfg = new OnlineInstaller.LowSpeedStallDetector.Config(
                16 * 1024L,
                32 * 1024L,
                128 * 1024L,
                5_000L,
                1_000L,
                new long[]{3_000L, 6_000L}
        );
        OnlineInstaller.LowSpeedStallDetector detector = new OnlineInstaller.LowSpeedStallDetector(cfg);
        detector.startConnection(0L, true);
        assertEquals(3_000L, detector.getCurrentStallWindowMs());

        // During ramp-up grace (0..5s), low speed must not trigger stall
        assertFalse(detector.recordSample(1024L, 2_000L));
        assertFalse(detector.recordSample(1024L, 4_500L));

        // After grace (5s), sustained low speed for 3s triggers first stall
        assertFalse(detector.recordSample(512L, 6_000L));
        assertFalse(detector.recordSample(512L, 7_000L));
        assertTrue(detector.recordSample(512L, 8_500L));
        assertEquals(1, detector.getConsecutiveUnrecoveredStalls());

        // Second connection escalates stall window to 6s
        detector.startConnection(10_000L, true);
        assertEquals(6_000L, detector.getCurrentStallWindowMs());

        // Fast recovery >= 32KB/s and >= 128KB resets consecutive stall count
        assertFalse(detector.recordSample(200 * 1024L, 12_000L));
        assertTrue(detector.getLastConnectionRecovered());
        assertEquals(0, detector.getConsecutiveUnrecoveredStalls());
    }

    // ---- AI Translation PR #358 & PR #321 ----

    @Test
    public void aiTargetLanguageFollowsAppLocaleAndSupportsCustomTarget() {
        Context ctx = RuntimeEnvironment.getApplication();
        assertEquals("简体中文", AiTranslateConfig.INSTANCE.defaultTargetLanguageForLocale(Locale.SIMPLIFIED_CHINESE));
        assertEquals("繁體中文", AiTranslateConfig.INSTANCE.defaultTargetLanguageForLocale(Locale.TRADITIONAL_CHINESE));
        assertEquals("日本語", AiTranslateConfig.INSTANCE.defaultTargetLanguageForLocale(Locale.JAPANESE));
        assertEquals("English", AiTranslateConfig.INSTANCE.defaultTargetLanguageForLocale(Locale.ENGLISH));
        assertEquals("English", AiTranslateConfig.INSTANCE.defaultTargetLanguageForLocale(Locale.FRENCH));

        AiTranslateConfig.GlobalConfig blankTarget = new AiTranslateConfig.GlobalConfig();
        assertEquals("", blankTarget.getTargetLanguage());

        AppSettings.INSTANCE.setLanguageMode(ctx, AppSettings.LANG_EN);
        assertEquals("English", blankTarget.effectiveForGame(ctx, "kawa2").getTargetLanguage());

        AppSettings.INSTANCE.setLanguageMode(ctx, AppSettings.LANG_JA);
        assertEquals("日本語", blankTarget.effectiveForGame(ctx, "kawa2").getTargetLanguage());

        AppSettings.INSTANCE.setLanguageMode(ctx, AppSettings.LANG_ZH);
        assertEquals("简体中文", blankTarget.effectiveForGame(ctx, "kawa2").getTargetLanguage());

        // Explicit custom language persists and overrides app language
        AiTranslateConfig.GlobalConfig savedCustom = AiTranslateConfig.INSTANCE.save(
                ctx,
                blankTarget.copy(
                        blankTarget.getRevision(),
                        blankTarget.getApiBaseUrl(),
                        blankTarget.getApiKey(),
                        blankTarget.getModel(),
                        "Français",
                        blankTarget.getContextTurns(),
                        blankTarget.getTimeoutSeconds(),
                        blankTarget.getTemperature(),
                        blankTarget.getShowOriginalText(),
                        blankTarget.getOverlayTransparent(),
                        blankTarget.getOverlayFontSizeSp(),
                        blankTarget.getOverlayAlphaPercent(),
                        blankTarget.getOverlayPosXFraction(),
                        blankTarget.getOverlayPosYFraction(),
                        blankTarget.getGames(),
                        blankTarget.getPrefetchCount(),
                        blankTarget.getOverlayLocked()
                )
        );
        assertEquals("Français", savedCustom.getTargetLanguage());
        AiTranslateConfig.GlobalConfig reloaded = AiTranslateConfig.INSTANCE.load(ctx);
        assertEquals("Français", reloaded.effectiveForGame(ctx, "kawa2").getTargetLanguage());
    }

    @Test
    public void openAiClientRejectsTruncatedFinishReasonAndHonorsRetryAfterCooldown() {
        String okJson = "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"你好\"}}]}";
        assertEquals("你好", OpenAiTranslateClient.INSTANCE.extractTranslatedText(okJson));

        for (String badReason : new String[]{"length", "content_filter"}) {
            String truncJson = "{\"choices\":[{\"finish_reason\":\"" + badReason
                    + "\",\"message\":{\"content\":\"半截\"}}]}";
            try {
                OpenAiTranslateClient.INSTANCE.extractTranslatedText(truncJson);
                fail("Expected truncation rejection for finish_reason=" + badReason);
            } catch (Exception expected) {
                assertTrue(expected instanceof OpenAiTranslateClient.TranslateException);
                assertTrue(expected.getMessage().contains(badReason));
            }
        }

        // Retry-After parsing: numeric seconds + RFC 1123 GMT HTTP-date
        long fixedNow = 1_700_000_000_000L; // Tue, 14 Nov 2023 22:13:20 GMT
        assertEquals(Long.valueOf(7_000L), OpenAiTranslateClient.parseRetryAfterMs("7", fixedNow));
        assertEquals(Long.valueOf(1_500L), OpenAiTranslateClient.parseRetryAfterMs("1.5", fixedNow));
        assertEquals(Long.valueOf(40_000L),
                OpenAiTranslateClient.parseRetryAfterMs("Tue, 14 Nov 2023 22:14:00 GMT", fixedNow));
        assertNull(OpenAiTranslateClient.parseRetryAfterMs("not-a-date", fixedNow));

        // 429 cooldown records Retry-After and preserves longer active cooldown
        String endpoint = OpenAiTranslateClient.INSTANCE.resolveCompletionsEndpoint("https://api.example.com/v1");
        long d1 = OpenAiTranslateClient.INSTANCE.recordRateLimitFailure$app_debug(
                endpoint, "gpt-test", "15", fixedNow);
        assertEquals(15_000L, d1);
        assertEquals(15_000L, OpenAiTranslateClient.remainingCooldownMs$app_debug(
                "https://api.example.com/v1", "gpt-test", fixedNow));

        // Shorter subsequent Retry-After must NOT shorten an active longer cooldown
        long d2 = OpenAiTranslateClient.INSTANCE.recordRateLimitFailure$app_debug(
                endpoint, "gpt-test", "3", fixedNow + 2_000L);
        assertEquals(13_000L, d2);
        assertEquals(13_000L, OpenAiTranslateClient.remainingCooldownMs$app_debug(
                "https://api.example.com/v1", "gpt-test", fixedNow + 2_000L));
    }
}
