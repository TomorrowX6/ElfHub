package io.github.elfhub;

import android.content.Context;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.annotation.Config;

import java.io.File;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Collections;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertNotNull;

@RunWith(RobolectricTestRunner.class)
@Config(sdk = {33})
public class LocalImportEditionTest {
    @Rule public TemporaryFolder temporary = new TemporaryFolder();

    @Test
    public void promotionPreservesEditionsRecognizedOnlyBySourceFolder() throws Exception {
        checkPromotion("kisaku", "kisaku-anim", "kisaku-anim");
        checkPromotion("yuno", "yuno eng", "yuno-eng");
        checkPromotion("shangrlia", "shangrlia2", "shangrlia2");
        checkPromotion("doukyuusei2", "doukyuusei2 dl", "doukyuusei2-dl");
    }

    @Test
    public void wrapperNameDoesNotChangeEditionOfInnerGameFolder() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File source = temporary.newFolder("DL", "doukyuusei2");
        writeSyntheticGame(source);
        File gameRoot = new File(AppStorage.INSTANCE.gamesDir(context), "doukyuusei2");
        promoteArchive(source, gameRoot);
        assertEquals("doukyuusei2", GameList.INSTANCE.findInstalledById(context, "doukyuusei2").getAi5GameId());
    }

    @Test
    public void exactEditionWrapperNameSurvivesPromotion() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File source = temporary.newFolder("kisaku-anim", "Game");
        writeSyntheticGame(source);
        File gameRoot = new File(AppStorage.INSTANCE.gamesDir(context), "kisaku");
        promoteArchive(source, gameRoot);
        assertEquals("kisaku-anim", GameList.INSTANCE.findInstalledById(context, "kisaku").getAi5GameId());
    }

    @Test
    public void originalKisakuArchivesOverrideAnimationFolderNames() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        ElfCatalogEntry entry = GameCatalog.INSTANCE.findById("kisaku");
        File gameRoot = new File(AppStorage.INSTANCE.gamesDir(context), "kisaku");
        File wrapper = temporary.newFolder("kisaku-anim");
        File child = new File(wrapper, "Game");
        Files.createDirectory(child.toPath());
        for (File source : new File[]{child, wrapper}) {
            writeAiwinDat(new File(source, "mes.dat"), "STARTUP.MES");
            writeAiwinDat(new File(source, "pic.dat"), "TEST.GP8");
            Files.write(new File(source, ".elfhub-ai5-edition").toPath(),
                    "kisaku-anim".getBytes(StandardCharsets.US_ASCII));
            assertEquals("kisaku", GameCatalog.INSTANCE.detectAi5GameId(source, entry));
            promoteArchive(source, gameRoot);
            assertEquals("kisaku", GameList.INSTANCE.findInstalledById(context, "kisaku").getAi5GameId());
            assertEquals(false, new File(gameRoot, ".elfhub-ai5-edition").exists());
        }
    }

    @Test
    public void originalEditionIniTitleOverridesAnimationFolderName() throws Exception {
        File source = temporary.newFolder("kisaku-anim");
        writeSyntheticGame(source);
        Files.write(new File(source, "AI5WIN.INI").toPath(),
                "[CONFIG]\nTITLE=kisaku\n".getBytes(StandardCharsets.US_ASCII));
        assertEquals("kisaku", GameCatalog.INSTANCE.detectAi5GameId(source, GameCatalog.INSTANCE.findById("kisaku")));
    }

    @Test
    public void reimportingAnInstalledFolderKeepsItsEdition() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        checkPromotion("kisaku", "kisaku-anim", "kisaku-anim");
        File gameRoot = new File(AppStorage.INSTANCE.gamesDir(context), "kisaku");
        File copy = temporary.newFolder("backup", "kisaku");
        for (File file : gameRoot.listFiles()) {
            Files.copy(file.toPath(), new File(copy, file.getName()).toPath());
        }
        promoteArchive(copy, gameRoot);
        assertEquals("kisaku-anim", GameList.INSTANCE.findInstalledById(context, "kisaku").getAi5GameId());
    }

    private static void writeEditionTitle(File dir, String ini, String title) throws Exception {
        Files.write(new File(dir, ini).toPath(), ("[CONFIG]\nTITLE=" + title + "\n").getBytes(StandardCharsets.US_ASCII));
    }

    @Test
    public void animationRepackCanUseAiwinIni() throws Exception {
        File source = temporary.newFolder("kisaku");
        Files.write(new File(source, "mes.arc").toPath(), standardArchive());
        writeEditionTitle(source, "AIWIN.INI", "kisaku anim");
        assertEquals("kisaku-anim", detectKisaku(source));
    }

    @Test
    public void setupTitleDoesNotOverrideEditionFolder() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File source = temporary.newFolder("kisaku-anim");
        Files.write(new File(source, "AI5WIN.INI").toPath(), "[FILE]\n".getBytes(StandardCharsets.US_ASCII));
        Files.write(new File(source, "START.MES").toPath(), new byte[]{0});
        writeEditionTitle(source, "SETUP.INI", "kisaku");
        assertEquals("kisaku-anim", detectKisaku(source));

        File gameRoot = new File(AppStorage.INSTANCE.gamesDir(context), "kisaku");
        promoteArchive(source, gameRoot);
        assertEquals("kisaku-anim", GameList.INSTANCE.findInstalledById(context, "kisaku").getAi5GameId());
    }

    @Test
    public void originalEditionIdIniOverridesAnimationFolderName() throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File source = temporary.newFolder("kisaku-anim");
        writeSyntheticGame(source);
        Files.write(new File(source, "ID.INI").toPath(),
                "[CDINFO]\nNAME=kisaku\n".getBytes(StandardCharsets.US_ASCII));
        assertEquals("kisaku", detectKisaku(source));

        File gameRoot = new File(AppStorage.INSTANCE.gamesDir(context), "kisaku");
        promoteArchive(source, gameRoot);
        assertEquals("kisaku", GameList.INSTANCE.findInstalledById(context, "kisaku").getAi5GameId());
    }

    @Test
    public void autorunTitleDoesNotOverrideEditionFolderOrMarker() throws Exception {
        checkNonGameTitle("AUTORUN.INI", "[SYSTEM]\nTITLE=kisaku\n");
    }

    @Test
    public void engineWindowTitleDoesNotOverrideEditionFolderOrMarker() throws Exception {
        checkNonGameTitle("AI5SDL2.INI", "[CONFIG]\nTITLE=kisaku\n");
    }

    private void checkNonGameTitle(String ini, String contents) throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File source = temporary.newFolder("kisaku-anim");
        writeSyntheticGame(source);
        Files.write(new File(source, ini).toPath(), contents.getBytes(StandardCharsets.US_ASCII));
        assertEquals("kisaku-anim", detectKisaku(source));

        File gameRoot = new File(AppStorage.INSTANCE.gamesDir(context), "kisaku");
        promoteArchive(source, gameRoot);
        assertEquals("kisaku-anim", GameList.INSTANCE.findInstalledById(context, "kisaku").getAi5GameId());
    }

    @Test
    public void customGameIniProvidesEditionTitle() throws Exception {
        File source = temporary.newFolder("kisaku");
        Files.write(new File(source, "START.MES").toPath(), new byte[]{0});
        Files.write(new File(source, "game-config.ini").toPath(),
                "[CONFIG]\nTITLE=kisaku-anim\n".getBytes(StandardCharsets.US_ASCII));
        assertEquals("kisaku-anim", detectKisaku(source));
    }

    @Test
    public void rootGameIniWinsOverElfimageIni() throws Exception {
        File source = temporary.newFolder("kisaku");
        writeSyntheticGame(source);
        writeEditionTitle(source, "AI5WIN.INI", "kisaku");
        File nested = new File(source, "ELFIMAGE");
        Files.createDirectory(nested.toPath());
        writeEditionTitle(nested, "AI5WIN.INI", "kisaku-anim");
        assertEquals("kisaku", detectKisaku(source));
    }

    @Test
    public void cdInfoTitleProvidesEditionEvidence() throws Exception {
        File source = temporary.newFolder("kisaku");
        writeSyntheticGame(source);
        Files.write(new File(source, "ID.INI").toPath(),
                "[CDINFO]\nTITLE=kisaku-anim\n".getBytes(StandardCharsets.US_ASCII));
        assertEquals("kisaku-anim", detectKisaku(source));
    }

    @Test
    public void lastGameConfigTitleWins() throws Exception {
        File source = temporary.newFolder("kisaku");
        writeSyntheticGame(source);
        Files.write(new File(source, "AI5WIN.INI").toPath(),
                "[CONFIG]\nTITLE=kisaku\nTITLE=kisaku-anim\n".getBytes(StandardCharsets.US_ASCII));
        assertEquals("kisaku-anim", detectKisaku(source));
    }

    @Test
    public void quotedEnglishYunoMetadataDoesNotSelectEnglishEdition() throws Exception {
        File source = temporary.newFolder("yuno");
        writeSyntheticGame(source);
        Files.write(new File(source, "ID.INI").toPath(),
                ("[CDINFO]\nTITLE=\"YU-NO - The Girl that Chants Love at the Edge of the World\"\n")
                        .getBytes(StandardCharsets.US_ASCII));
        assertEquals("yuno", GameCatalog.INSTANCE.detectAi5GameId(source, GameCatalog.INSTANCE.findById("yuno")));
    }

    @Test
    public void quotedKisakuConfigTitleOverridesAnimationFolder() throws Exception {
        File source = temporary.newFolder("kisaku-anim");
        writeSyntheticGame(source);
        Files.write(new File(source, "AI5WIN.INI").toPath(),
                "[CONFIG]\nTITLE=\"kisaku\"\n".getBytes(StandardCharsets.US_ASCII));
        assertEquals("kisaku", detectKisaku(source));
    }

    @Test
    public void systemAndWindowTitlesDoNotProvideEditionEvidence() throws Exception {
        File source = temporary.newFolder("kisaku-anim");
        writeSyntheticGame(source);
        Files.write(new File(source, "ID.INI").toPath(),
                "[CDINFO]\nNAME=kisaku\n".getBytes(StandardCharsets.US_ASCII));
        for (String windowTitle : new String[]{"", "WINDOWTITLE=\n", "WINDOWTITLE=Unrelated window text\n"}) {
            Files.write(new File(source, "AI5WIN.INI").toPath(),
                    ("[SYSTEM]\nTITLE=kisaku-anim\n" + windowTitle).getBytes(StandardCharsets.US_ASCII));
            assertEquals("kisaku", detectKisaku(source));
        }
    }

    @Test
    public void gameConfigStripsWhitespacePrefixedSemicolonFromLastTitle() throws Exception {
        File source = temporary.newFolder("yuno");
        writeSyntheticGame(source);
        String title = "YU-NO - The Girl that Chants Love at the Edge of the World";
        Files.write(new File(source, "AI5WIN.INI").toPath(),
                ("[CONFIG]\nTITLE=" + title + "\nTITLE=" + title + " ; English\n")
                        .getBytes(StandardCharsets.US_ASCII));
        assertEquals("yuno-eng", GameCatalog.INSTANCE.detectAi5GameId(source, GameCatalog.INSTANCE.findById("yuno")));
    }

    @Test
    public void nativeConfigSectionSyntaxAndContinuationSelectEdition() throws Exception {
        File source = temporary.newFolder("kisaku");
        writeSyntheticGame(source);
        for (String ini : new String[]{
                "[CONFIG] ; Game settings\nTITLE=kisaku-anim\n",
                "[CONFIG]\nTITLE=kisaku\n  kisaku-anim\n"
        }) {
            Files.write(new File(source, "AI5WIN.INI").toPath(), ini.getBytes(StandardCharsets.US_ASCII));
            assertEquals(ini, "kisaku-anim", detectKisaku(source));
        }
    }

    @Test
    public void shiftJisAnimationTitleWinsOverAsciiSubtitle() throws Exception {
        File source = temporary.newFolder("kisaku");
        writeSyntheticGame(source);
        Files.write(new File(source, "AI5WIN.INI").toPath(),
                "[CONFIG]\nTITLE=鬼作アニメ Kisaku\n".getBytes(java.nio.charset.Charset.forName("windows-31j")));
        assertEquals("kisaku-anim", detectKisaku(source));
    }

    @Test
    public void englishYunoTitleMustMatchExactlyAfterNativeParsing() throws Exception {
        File source = temporary.newFolder("yuno");
        writeSyntheticGame(source);
        String title = "YU-NO - The Girl that Chants Love at the Edge of the World";
        File config = new File(source, "AI5WIN.INI");
        File metadata = new File(source, "ID.INI");
        for (String ini : new String[]{"[ CONFIG ]\nTITLE=" + title, "[CONFIG]\nTITLE=yu" + title.substring(2)}) {
            Files.write(config.toPath(), ini.getBytes(StandardCharsets.US_ASCII));
            assertEquals("yuno", detectYuno(source));
        }
        Files.write(config.toPath(), "[FILE]\n".getBytes(StandardCharsets.US_ASCII));
        for (String id : new String[]{"TITLE=" + title + " \n", "TITLE=YU-NO\nNAME=" + title}) {
            Files.write(metadata.toPath(), id.getBytes(StandardCharsets.US_ASCII));
            assertEquals("yuno", detectYuno(source));
        }
    }

    @Test
    public void recognizedYunoConfigTitleWinsOverEnglishSignatureAndMetadata() throws Exception {
        File source = temporary.newFolder("yuno");
        writeSyntheticGame(source);
        Files.write(new File(source, "AI5WIN.INI").toPath(), "[CONFIG]\nTITLE=YU-NO\n".getBytes(StandardCharsets.US_ASCII));
        Files.write(new File(source, "ID.INI").toPath(),
                "TITLE=YU-NO - The Girl that Chants Love at the Edge of the World\n".getBytes(StandardCharsets.US_ASCII));
        assertEquals("yuno", detectYuno(source));
        Files.write(new File(source, "AI5ENG.EXE").toPath(), new byte[]{0});
        assertEquals("yuno", detectYuno(source));
    }

    @Test
    public void autoDecodesUtf8KisakuSubtitleLikeNative() throws Exception {
        File source = temporary.newFolder("kisaku");
        writeSyntheticGame(source);
        Files.write(new File(source, "AI5WIN.INI").toPath(),
                "[CONFIG]\nTITLE=鬼作アニメ Kisaku\n".getBytes(StandardCharsets.UTF_8));
        assertEquals("kisaku", GameCatalog.INSTANCE.detectAi5GameId(
                source, GameCatalog.INSTANCE.findById("kisaku"), AppSettings.ENCODING_AUTO));
    }

    @Test
    public void crlfIdIniTitleOverridesSavedEnglishYunoEdition() throws Exception {
        File source = temporary.newFolder("yuno");
        writeSyntheticGame(source);
        Files.write(new File(source, ".elfhub-ai5-edition").toPath(), "yuno-eng".getBytes(StandardCharsets.US_ASCII));
        assertEquals("yuno-eng", detectYuno(source));

        Files.write(new File(source, "ID.INI").toPath(),
                "[CDINFO]\r\nTITLE=YU-NO\r\n".getBytes(StandardCharsets.US_ASCII));
        assertEquals("yuno", detectYuno(source));
    }

    private static String detectYuno(File source) {
        return GameCatalog.INSTANCE.detectAi5GameId(source, GameCatalog.INSTANCE.findById("yuno"));
    }

    private static String detectKisaku(File source) {
        return GameCatalog.INSTANCE.detectAi5GameId(source, GameCatalog.INSTANCE.findById("kisaku"));
    }

    private static byte[] standardArchive() {
        ByteBuffer data = ByteBuffer.allocate(25).order(ByteOrder.LITTLE_ENDIAN);
        data.putInt(1).put("START.MES".getBytes(StandardCharsets.US_ASCII));
        data.position(16);
        data.putInt(1).putInt(24);
        return data.array();
    }

    private void checkPromotion(String slug, String editionFolder, String nativeId) throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File source = temporary.newFolder(editionFolder);
        writeSyntheticGame(source);
        ElfCatalogEntry entry = GameCatalog.INSTANCE.findById(slug);
        assertEquals(nativeId, GameCatalog.INSTANCE.detectAi5GameId(source, entry));

        File gameRoot = new File(AppStorage.INSTANCE.gamesDir(context), slug);
        promoteArchive(source, gameRoot);
        InstalledGame game = GameList.INSTANCE.findInstalledById(context, slug);
        assertNotNull(game);
        assertEquals(nativeId, game.getAi5GameId());
    }

    private void promoteArchive(File source, File gameRoot) {
        InstallManager.INSTANCE.promoteLocalImport$app_debug(
                source, gameRoot, temporary.getRoot(), null, Collections.emptyList()
        );
    }

    private static void writeSyntheticGame(File dir) throws Exception {
        Files.write(new File(dir, "AI5WIN.INI").toPath(), new byte[0]);
        Files.write(new File(dir, "START.MES").toPath(), new byte[]{0});
    }

    private static void writeAiwinDat(File file, String entryName) throws Exception {
        ByteBuffer data = ByteBuffer.allocate(37).order(ByteOrder.LITTLE_ENDIAN);
        data.putInt(1).putInt(0).putInt(1).putInt(36);
        data.put(entryName.getBytes(StandardCharsets.US_ASCII));
        Files.write(file.toPath(), data.array());
    }
}
