package io.github.elfhub;

import android.content.Context;
import android.content.Intent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.Switch;

import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.Robolectric;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.Shadows;
import org.robolectric.android.controller.ActivityController;
import org.robolectric.annotation.Config;
import org.robolectric.annotation.ConscryptMode;

import java.io.BufferedReader;
import java.io.File;
import java.io.StringReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertTrue;

@RunWith(RobolectricTestRunner.class)
@Config(sdk = 34)
@ConscryptMode(ConscryptMode.Mode.OFF)
public class DeveloperSettingsTest {

    @Test
    public void configPersistsNormalizesAndParsesExtraArgs() {
        Context context = RuntimeEnvironment.getApplication();
        DeveloperConfig.INSTANCE.reset(context);

        DeveloperConfig.Config saved = DeveloperConfig.INSTANCE.save(
                context,
                new DeveloperConfig.Config(
                        true,
                        true,
                        true,
                        true,
                        "OFF",
                        "opensles",
                        "  --speed 2 --label \"hello world\" 'single arg'  "
                )
        );
        assertEquals(DeveloperConfig.VSYNC_OFF, saved.getVsyncOverride());
        assertEquals(DeveloperConfig.AUDIO_OPENSLES, saved.getAudioDriverOverride());

        DeveloperConfig.Config reloaded = DeveloperConfig.INSTANCE.load(context);
        assertEquals(saved, reloaded);
        assertTrue(reloaded.hasAnyNonDefaultOption());
        assertTrue(reloaded.activeOverrideTags().contains("FULL_LOG"));
        assertTrue(reloaded.activeOverrideTags().contains("SDL_VERBOSE"));
        assertTrue(reloaded.activeOverrideTags().contains("VSYNC=off"));
        assertTrue(reloaded.activeOverrideTags().contains("AUDIO=openslES"));

        List<String> tokens = DeveloperConfig.INSTANCE.parseExtraArgs(reloaded.getExtraEngineArgs());
        assertEquals(
                Arrays.asList("--speed", "2", "--label", "hello world", "single arg"),
                tokens
        );

        DeveloperConfig.INSTANCE.reset(context);
        assertFalse(DeveloperConfig.INSTANCE.load(context).hasAnyNonDefaultOption());
    }

    @Test
    public void launchArgBuilderAppliesExtraEngineArgs() {
        DeveloperConfig.Config cfg = new DeveloperConfig.Config(
                true,
                true,
                true,
                false,
                DeveloperConfig.VSYNC_OFF,
                DeveloperConfig.AUDIO_ANDROID,
                "--speed 3 --debug \"quoted val\""
        );

        List<String> args = new ArrayList<>();
        ElfGameActivity.appendDeveloperEngineArgs(args, cfg);
        assertEquals(Arrays.asList("--speed", "3", "--debug", "quoted val"), args);
    }

    @Test
    public void loggerAppendsReadsClearsAndBuildsDiagnosticBundle() {
        Context context = RuntimeEnvironment.getApplication();
        DeveloperLogger.INSTANCE.clearDebugLogs(context);
        assertFalse(DeveloperLogger.INSTANCE.stats(context).getExists());

        DeveloperLogger.INSTANCE.appendLine(context, "TestTag", "INFO", "hello full log line 1");
        DeveloperLogger.INSTANCE.appendLine(context, "TestTag", "WARN", "second line");

        DeveloperLogger.LogStats stats = DeveloperLogger.INSTANCE.stats(context);
        assertTrue(stats.getExists());
        assertEquals(2, stats.getActiveLines());

        String text = DeveloperLogger.INSTANCE.readFullLogText(context, 64 * 1024);
        assertTrue(text.contains("[INFO/TestTag]"));
        assertTrue(text.contains("hello full log line 1"));
        assertTrue(text.contains("second line"));

        String bundle = DeveloperLogger.INSTANCE.buildDiagnosticBundleText(context, false);
        assertTrue(bundle.contains("ElfHub Diagnostic Bundle"));
        assertTrue(bundle.contains("hello full log line 1"));

        int deleted = DeveloperLogger.INSTANCE.clearDebugLogs(context);
        assertEquals(1, deleted);
        assertFalse(DeveloperLogger.INSTANCE.stats(context).getExists());
    }

    @Test
    public void settingsActivityPlacesDeveloperSettingsBelowErrorLogAndLaunchesActivity() {
        try (ActivityController<SettingsActivity> controller =
                     Robolectric.buildActivity(SettingsActivity.class).setup()) {
            SettingsActivity activity = controller.get();
            ViewGroup aboutCard = activity.findViewById(R.id.settings_about_card);
            View errBtn = activity.findViewById(R.id.btn_settings_error_log);
            View devBtn = activity.findViewById(R.id.btn_settings_developer);
            assertNotNull(devBtn);
            assertEquals(aboutCard.indexOfChild(errBtn) + 1, aboutCard.indexOfChild(devBtn));

            devBtn.performClick();
            Intent started = Shadows.shadowOf(activity).getNextStartedActivity();
            assertNotNull(started);
            assertEquals(DeveloperSettingsActivity.class.getName(), started.getComponent().getClassName());
        }
    }

    @Test
    public void developerSettingsActivityTogglesOptionsAndRendersEnvRows() {
        Context context = RuntimeEnvironment.getApplication();
        DeveloperConfig.INSTANCE.reset(context);
        try (ActivityController<DeveloperSettingsActivity> controller =
                     Robolectric.buildActivity(DeveloperSettingsActivity.class).setup()) {
            DeveloperSettingsActivity activity = controller.get();
            assertNotNull(activity.findViewById(R.id.dev_scroll_view));

            Switch fullLog = activity.findViewById(R.id.switch_dev_full_log);
            Switch perfHud = activity.findViewById(R.id.switch_dev_perf_hud);
            assertFalse(fullLog.isChecked());
            assertFalse(perfHud.isChecked());

            activity.findViewById(R.id.row_dev_full_log).performClick();
            activity.findViewById(R.id.row_dev_perf_hud).performClick();
            assertTrue(fullLog.isChecked());
            assertTrue(perfHud.isChecked());

            DeveloperConfig.Config persisted = DeveloperConfig.INSTANCE.load(context);
            assertTrue(persisted.getFullLogEnabled());
            assertTrue(persisted.getShowPerfHud());

            LinearLayout envContainer = activity.findViewById(R.id.dev_env_snapshot);
            assertNotNull(envContainer);
            assertEquals(5, envContainer.getChildCount());
        } finally {
            DeveloperConfig.INSTANCE.reset(context);
            DeveloperLogger.INSTANCE.clearDebugLogs(context);
        }
    }

    @Test
    public void fullLogUsesPrivateFilesDirAndLogcatKeepsNewestLines() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File logFile = DeveloperLogger.INSTANCE.fullLogFile(context);
        assertEquals(context.getFilesDir().getCanonicalFile(), logFile.getParentFile().getCanonicalFile());

        StringBuilder fakeLogcat = new StringBuilder();
        for (int i = 1; i <= 50; i++) {
            fakeLogcat.append("line-").append(i).append("-payload-0123456789\n");
        }
        BufferedReader reader = new BufferedReader(new StringReader(fakeLogcat.toString()));
        String tail = DeveloperLogger.INSTANCE.readTailLinesBounded$app_debug(reader, 120);
        assertFalse("Oldest line must be evicted", tail.contains("line-1-"));
        assertTrue("Newest line must be preserved", tail.contains("line-50-"));
    }

    @Test
    public void developerTestErrorDoesNotOverwriteRealLastErrorLog() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File realLog = new File(context.getFilesDir(), "last_error.log");
        String sentinel = "REAL CRASH LOG SENTINEL 12345\n";
        Files.write(realLog.toPath(), sentinel.getBytes(StandardCharsets.UTF_8));
        try {
            ErrorReportKit.ReportData testReport = ErrorReportKit.INSTANCE.buildDeveloperTestReport(context);
            assertTrue(testReport.getExportText().contains("DEVELOPER DIAGNOSTIC TEST"));
            String after = new String(
                    Files.readAllBytes(realLog.toPath()),
                    StandardCharsets.UTF_8
            );
            assertEquals("Existing last_error.log must remain untouched", sentinel, after);
        } finally {
            realLog.delete();
        }
    }

    @Test
    public void renderTestCubeGeometryHasValidOutwardCcwWindingAndPresets() {
        float[] verts = RenderTestCube.CUBE_VERTICES;
        assertEquals(RenderTestCube.CUBE_VERTEX_COUNT * RenderTestCube.FLOATS_PER_VERTEX, verts.length);
        assertEquals(
                RenderTestCube.EDGE_VERTEX_COUNT * RenderTestCube.FLOATS_PER_VERTEX,
                RenderTestCube.EDGE_VERTICES.length
        );

        int stride = RenderTestCube.FLOATS_PER_VERTEX;
        for (int tri = 0; tri < RenderTestCube.CUBE_TRIANGLE_COUNT; tri++) {
            int i0 = (tri * 3) * stride;
            int i1 = (tri * 3 + 1) * stride;
            int i2 = (tri * 3 + 2) * stride;

            float e1x = verts[i1] - verts[i0];
            float e1y = verts[i1 + 1] - verts[i0 + 1];
            float e1z = verts[i1 + 2] - verts[i0 + 2];

            float e2x = verts[i2] - verts[i0];
            float e2y = verts[i2 + 1] - verts[i0 + 1];
            float e2z = verts[i2 + 2] - verts[i0 + 2];

            float cx = e1y * e2z - e1z * e2y;
            float cy = e1z * e2x - e1x * e2z;
            float cz = e1x * e2y - e1y * e2x;

            float nx = verts[i0 + 3];
            float ny = verts[i0 + 4];
            float nz = verts[i0 + 5];
            float nLen = (float) Math.sqrt(nx * nx + ny * ny + nz * nz);
            assertEquals("Unit normal length", 1.0f, nLen, 1e-4f);

            float dot = cx * nx + cy * ny + cz * nz;
            assertTrue("Triangle " + tri + " must be CCW outward-facing, dot=" + dot, dot > 0.99f);
        }

        List<RenderTestCube.StressPreset> presets = RenderTestCube.STRESS_PRESETS;
        assertEquals(4, presets.size());
        assertEquals(1, presets.get(0).getCubeCount());
        assertEquals(64, presets.get(1).getCubeCount());
        assertEquals(512, presets.get(2).getCubeCount());
        assertEquals(1728, presets.get(3).getCubeCount());
        assertEquals(1728 * 12, presets.get(3).getTriangleCount());

        float portraitDist = RenderTestCube.computeCameraDistance(1080, 2400);
        float landscapeDist = RenderTestCube.computeCameraDistance(2400, 1080);
        assertTrue(Float.isFinite(portraitDist) && Float.isFinite(landscapeDist));
        assertTrue("Portrait camera should pull back farther than landscape", portraitDist > landscapeDist);
    }

    @Test
    public void developerSettingsLaunchesRenderTestActivityAndControlsWork() {
        try (ActivityController<DeveloperSettingsActivity> controller =
                     Robolectric.buildActivity(DeveloperSettingsActivity.class).setup()) {
            DeveloperSettingsActivity activity = controller.get();
            View renderRow = activity.findViewById(R.id.row_dev_render_test);
            assertNotNull(renderRow);
            renderRow.performClick();
            Intent started = Shadows.shadowOf(activity).getNextStartedActivity();
            assertNotNull(started);
            assertEquals(RenderTestActivity.class.getName(), started.getComponent().getClassName());
        }

        try (ActivityController<RenderTestActivity> controller =
                     Robolectric.buildActivity(RenderTestActivity.class).setup()) {
            RenderTestActivity activity = controller.get();
            assertNotNull(activity.findViewById(R.id.render_test_surface));
            android.widget.TextView btnPause = activity.findViewById(R.id.btn_render_pause);
            android.widget.TextView btnWire = activity.findViewById(R.id.btn_render_wireframe);
            View btnPreset512 = activity.findViewById(R.id.btn_render_preset_512);
            View btnReset = activity.findViewById(R.id.btn_render_reset);

            assertEquals(activity.getString(R.string.dev_render_test_pause), btnPause.getText().toString());
            btnPause.performClick();
            assertEquals(activity.getString(R.string.dev_render_test_resume), btnPause.getText().toString());

            assertEquals(activity.getString(R.string.dev_render_test_wireframe), btnWire.getText().toString());
            btnWire.performClick();
            assertEquals(activity.getString(R.string.dev_render_test_solid), btnWire.getText().toString());

            btnPreset512.performClick();
            btnReset.performClick();
            assertEquals(activity.getString(R.string.dev_render_test_pause), btnPause.getText().toString());
            assertEquals(activity.getString(R.string.dev_render_test_wireframe), btnWire.getText().toString());
        }
    }
}
