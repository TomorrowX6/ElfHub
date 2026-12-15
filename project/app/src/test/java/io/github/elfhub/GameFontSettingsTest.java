package io.github.elfhub;

import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.view.View;
import android.widget.ListView;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;
import org.junit.runner.RunWith;
import org.robolectric.Robolectric;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.Shadows;
import org.robolectric.annotation.Config;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

@RunWith(RobolectricTestRunner.class)
@Config(sdk = 34)
public class GameFontSettingsTest {
    @Rule
    public final TemporaryFolder tmp = new TemporaryFolder();

    private static void write(File file, String content) throws Exception {
        File parent = file.getParentFile();
        if (parent != null && !parent.exists()) {
            assertTrue(parent.mkdirs());
        }
        Files.write(file.toPath(), content.getBytes(StandardCharsets.UTF_8));
    }

    @Test
    public void acceptsOnlySupportedFontFiles() {
        assertTrue(GameFontSettings.INSTANCE.isSupportedFontName("font.ttf"));
        assertTrue(GameFontSettings.INSTANCE.isSupportedFontName("FONT.OTF"));
        assertTrue(GameFontSettings.INSTANCE.isSupportedFontName("collection.ttc"));
        assertTrue(GameFontSettings.INSTANCE.isSupportedFontName("collection.otc"));
        assertFalse(GameFontSettings.INSTANCE.isSupportedFontName("font.woff"));
        assertFalse(GameFontSettings.INSTANCE.isSupportedFontName("font.zip"));
        assertFalse(GameFontSettings.INSTANCE.isSupportedFontName("font"));
        assertFalse(GameFontSettings.INSTANCE.isSupportedFontName(".ttf"));
        assertFalse(GameFontSettings.INSTANCE.isSupportedFontName(null));
    }

    @Test
    public void sanitizesImportedNamesAgainstPathTraversal() {
        assertEquals("font.ttf", GameFontSettings.INSTANCE.sanitizeFontFileName("font.ttf"));
        assertEquals("font.otf", GameFontSettings.INSTANCE.sanitizeFontFileName("dir/font.otf"));
        assertEquals("font.ttf", GameFontSettings.INSTANCE.sanitizeFontFileName("C:\\fonts\\font.ttf"));
        assertEquals("Font (1).ttf", GameFontSettings.INSTANCE.sanitizeFontFileName("Font (1).ttf"));
        assertEquals("escape.ttf", GameFontSettings.INSTANCE.sanitizeFontFileName("../escape.ttf"));
        assertNull(GameFontSettings.INSTANCE.sanitizeFontFileName("font.txt"));
        assertNull(GameFontSettings.INSTANCE.sanitizeFontFileName(".hidden.ttf"));
        assertNull(GameFontSettings.INSTANCE.sanitizeFontFileName("   "));
        assertNull(GameFontSettings.INSTANCE.sanitizeFontFileName(null));
    }

    @Test
    public void storesSelectionPerGameId() {
        Context context = RuntimeEnvironment.getApplication();
        GameFontSettings.INSTANCE.setSelectedFont(context, "biniku", "A.ttf");
        GameFontSettings.INSTANCE.setSelectedFont(context, "doukyuusei", "B.otf");

        assertEquals("A.ttf", GameFontSettings.INSTANCE.getSelectedFontName(context, "biniku"));
        assertEquals("B.otf", GameFontSettings.INSTANCE.getSelectedFontName(context, "doukyuusei"));
        assertNull(GameFontSettings.INSTANCE.getSelectedFontName(context, "yuno"));

        GameFontSettings.INSTANCE.setSelectedFont(context, "biniku", null);
        assertNull(GameFontSettings.INSTANCE.getSelectedFontName(context, "biniku"));

        GameFontSettings.INSTANCE.setSelectedFont(context, "biniku", "A.ttf");
        GameFontSettings.INSTANCE.setSelectedFont(context, "biniku", "bad.txt");
        assertNull(GameFontSettings.INSTANCE.getSelectedFontName(context, "biniku"));
    }

    @Test
    public void libraryLivesNextToGamesAndSaves() {
        Context context = RuntimeEnvironment.getApplication();
        File root = GameFontSettings.INSTANCE.fontsRoot(context);
        assertNotNull(root);
        assertTrue(root.isDirectory());
        assertEquals(GameFontSettings.FONTS_DIR_NAME, root.getName());
        assertEquals(AppStorage.INSTANCE.rootDir(context), root.getParentFile());
    }

    @Test
    public void importsFontsAndDeduplicatesIdenticalFiles() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File source = tmp.newFile("My Font.ttf");
        write(source, "fake-font-data");

        File first = GameFontSettings.INSTANCE.importFont(context, Uri.fromFile(source));
        assertEquals("My Font.ttf", first.getName());
        assertTrue(first.isFile());
        assertEquals(GameFontSettings.INSTANCE.fontsRoot(context), first.getParentFile());

        File second = GameFontSettings.INSTANCE.importFont(context, Uri.fromFile(source));
        assertEquals(first.getAbsolutePath(), second.getAbsolutePath());
        assertEquals(1, GameFontSettings.INSTANCE.listFonts(context).size());

        File sameLenDir = tmp.newFolder("sameLen");
        File sameLen = new File(sameLenDir, "My Font.ttf");
        write(sameLen, "FAKE-FONT-DATA");
        assertEquals(source.length(), sameLen.length());
        File sameLenImported = GameFontSettings.INSTANCE.importFont(context, Uri.fromFile(sameLen));
        assertEquals("My Font (1).ttf", sameLenImported.getName());
        assertEquals("FAKE-FONT-DATA", new String(Files.readAllBytes(sameLenImported.toPath()), StandardCharsets.UTF_8));
        assertEquals("fake-font-data", new String(Files.readAllBytes(first.toPath()), StandardCharsets.UTF_8));
        assertEquals(2, GameFontSettings.INSTANCE.listFonts(context).size());

        File otherDir = tmp.newFolder("other");
        File other = new File(otherDir, "My Font.ttf");
        write(other, "different-font-data-longer");
        File renamed = GameFontSettings.INSTANCE.importFont(context, Uri.fromFile(other));
        assertEquals("My Font (2).ttf", renamed.getName());
        assertEquals(3, GameFontSettings.INSTANCE.listFonts(context).size());
    }

    @Test
    public void runningFontMarkerTracksDefaultAndCustomPaths() {
        assertEquals("default", GameFontSettings.INSTANCE.runningMarkerValue(null));
        assertEquals("default", GameFontSettings.INSTANCE.runningMarkerValue("   "));
        assertEquals("/fonts/a.ttf", GameFontSettings.INSTANCE.runningMarkerValue("/fonts/a.ttf"));
    }

    @Test(expected = IllegalArgumentException.class)
    public void rejectsUnsupportedImport() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File source = tmp.newFile("notes.txt");
        write(source, "not a font");
        GameFontSettings.INSTANCE.importFont(context, Uri.fromFile(source));
    }

    @Test
    public void deletesOnlyLibraryFonts() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File libraryFont = new File(GameFontSettings.INSTANCE.fontsRoot(context), "Lib.ttf");
        write(libraryFont, "data");
        File outside = tmp.newFile("Outside.ttf");
        write(outside, "data");

        GameFontSettings.INSTANCE.setSelectedFont(context, "biniku", "Lib.ttf");
        assertTrue(GameFontSettings.INSTANCE.deleteFont(context, libraryFont));
        assertFalse(libraryFont.exists());
        assertFalse(GameFontSettings.INSTANCE.deleteFont(context, outside));
        assertTrue(outside.exists());
    }

    @Test
    public void resolveFontPathUsesCustomFontAndPrefersSystemDefaultOverStrayUserFonts() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File fakeSysDir = tmp.newFolder("fake_system_fonts");
        File sysCjk = new File(fakeSysDir, "NotoSansCJK-Regular.ttc");
        write(sysCjk, "sys-cjk");
        File customFont = new File(GameFontSettings.INSTANCE.fontsRoot(context), "StrayUser.ttf");
        write(customFont, "user-font");

        // 1. Explicit custom font takes precedence
        String resolvedCustom = ElfRuntimeUtils.INSTANCE.resolveFontPath(
                context,
                customFont.getAbsolutePath(),
                new String[]{sysCjk.getAbsolutePath()},
                fakeSysDir
        );
        assertEquals(customFont.getAbsolutePath(), resolvedCustom);

        // 2. System Default (null or "") prefers system CJK font rather than arbitrary user font
        String resolvedDefaultNull = ElfRuntimeUtils.INSTANCE.resolveFontPath(
                context,
                null,
                new String[]{sysCjk.getAbsolutePath()},
                fakeSysDir
        );
        assertEquals(sysCjk.getAbsolutePath(), resolvedDefaultNull);

        String resolvedDefaultEmpty = ElfRuntimeUtils.INSTANCE.resolveFontPath(
                context,
                "",
                new String[]{sysCjk.getAbsolutePath()},
                fakeSysDir
        );
        assertEquals(sysCjk.getAbsolutePath(), resolvedDefaultEmpty);
    }

    @Test
    public void passesSelectedFontAndDefaultFontToGameActivity() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File gameDir = tmp.newFolder("biniku_font_test");
        File font = new File(GameFontSettings.INSTANCE.fontsRoot(context), "Chosen.ttf");
        write(font, "font");

        ElfCatalogEntry entry = ElfRuntimeUtils.INSTANCE.entryFor(context, "biniku");
        InstalledGame installed = new InstalledGame(
                entry, gameDir, ElfEngine.AI6WIN, false, null, null, false, null
        );
        GameHubActivity activity = Robolectric.buildActivity(GameHubActivity.class).create().get();

        // Selected font
        GameFontSettings.INSTANCE.setSelectedFont(context, "biniku", "Chosen.ttf");
        Intent launchedCustom = activity.buildGameLaunchIntent$app_debug(installed, gameDir);
        assertEquals(font.getAbsolutePath(), launchedCustom.getStringExtra(ElfGameActivity.EXTRA_GAME_FONT));

        // System default
        GameFontSettings.INSTANCE.setSelectedFont(context, "biniku", null);
        Intent launchedDefault = activity.buildGameLaunchIntent$app_debug(installed, gameDir);
        assertTrue(launchedDefault.hasExtra(ElfGameActivity.EXTRA_GAME_FONT));
        assertEquals("", launchedDefault.getStringExtra(ElfGameActivity.EXTRA_GAME_FONT));
    }

    @Test
    public void fontScreenListsLibraryAndAppliesSelection() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File font = new File(GameFontSettings.INSTANCE.fontsRoot(context), "Ui.ttf");
        write(font, "data");
        GameFontSettings.INSTANCE.setSelectedFont(context, "FontUiGame", null);

        Intent intent = new Intent(context, FontSettingsActivity.class);
        intent.putExtra(FontSettingsActivity.EXTRA_GAME_KEY, "FontUiGame");
        intent.putExtra(FontSettingsActivity.EXTRA_GAME_TITLE, "Font UI Test");
        FontSettingsActivity activity = Robolectric
                .buildActivity(FontSettingsActivity.class, intent).create().resume().get();
        ListView list = activity.findViewById(R.id.font_file_list);
        assertNotNull(list);
        long deadline = System.nanoTime() + java.util.concurrent.TimeUnit.SECONDS.toNanos(5);
        while (list.getAdapter().getCount() < 3 && System.nanoTime() < deadline) {
            Shadows.shadowOf(android.os.Looper.getMainLooper()).idle();
            Thread.yield();
        }
        // Header card + system default entry + the imported font.
        assertEquals(3, list.getAdapter().getCount());

        View fontRow = list.getAdapter().getView(2, null, list);
        list.performItemClick(fontRow, 2, list.getAdapter().getItemId(2));
        assertEquals("Ui.ttf", GameFontSettings.INSTANCE.getSelectedFontName(context, "FontUiGame"));

        View defaultRow = list.getAdapter().getView(1, null, list);
        list.performItemClick(defaultRow, 1, list.getAdapter().getItemId(1));
        assertNull(GameFontSettings.INSTANCE.getSelectedFontName(context, "FontUiGame"));
    }
}
