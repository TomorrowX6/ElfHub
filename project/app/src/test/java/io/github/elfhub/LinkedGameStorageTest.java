package io.github.elfhub;

import android.content.Context;
import android.net.Uri;
import android.os.Environment;

import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.annotation.Config;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotEquals;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

@RunWith(RobolectricTestRunner.class)
@Config(sdk = {33})
public class LinkedGameStorageTest {
    private Context context;
    private File tempRoot;
    private File managedGamesRoot;
    private File sdCardRoot;

    @Before
    public void setUp() throws Exception {
        context = RuntimeEnvironment.getApplication();
        LinkedGameStorage.clearAllForTest(context);
        GameList.INSTANCE.invalidateScanCache(context);
        tempRoot = Files.createTempDirectory("elfhub_linked_test").toFile();
        managedGamesRoot = new File(tempRoot, "managed/games");
        assertTrue(managedGamesRoot.mkdirs());
        sdCardRoot = new File(tempRoot, "sd_card_1234");
        assertTrue(sdCardRoot.mkdirs());
    }

    @After
    public void tearDown() {
        LinkedGameStorage.clearAllForTest(context);
        GameList.INSTANCE.invalidateScanCache(context);
        deleteRecursively(tempRoot);
    }

    private static void deleteRecursively(File f) {
        if (f == null || !f.exists()) return;
        File[] children = f.listFiles();
        if (children != null) {
            for (File c : children) {
                if (Files.isSymbolicLink(c.toPath())) {
                    c.delete();
                } else {
                    deleteRecursively(c);
                }
            }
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

    private static void writeText(File f, String text) throws Exception {
        writeBytes(f, text.getBytes(StandardCharsets.UTF_8));
    }

    private static void createAi6Game(File dir, String iniTitle) throws Exception {
        dir.mkdirs();
        writeBytes(new File(dir, "AI6WIN.exe"), new byte[]{0x4D, 0x5A, (byte) 0x90, 0x00});
        writeBytes(new File(dir, "mes.arc"), new byte[64]);
        if (iniTitle != null) {
            writeText(new File(dir, "AI6WIN.INI"), "[Script]\nStartUp=start.mes\nTITLE=" + iniTitle + "\n");
        }
    }

    private static void createAi5Game(File dir, String iniTitle) throws Exception {
        dir.mkdirs();
        writeBytes(new File(dir, "AI5WIN.exe"), new byte[]{0x4D, 0x5A, (byte) 0x90, 0x00});
        StringBuilder sb = new StringBuilder("[FILE]\nMesArc=1\nMesName=mes.arc\n");
        if (iniTitle != null) {
            sb.append("[SYSTEM]\nTITLE=").append(iniTitle).append("\n");
        }
        writeText(new File(dir, "AI5WIN.INI"), sb.toString());
        writeBytes(new File(dir, "mes.arc"), new byte[64]);
    }

    @Test
    public void resolveDocumentId_supportsPrimaryHomeSdCardRawAndBlocksTraversal() {
        File primary = new File(tempRoot, "primary");
        assertTrue(primary.mkdirs());
        Map<String, File> volumes = new HashMap<>();
        volumes.put("1A2B-3C4D", sdCardRoot);
        String auth = "com.android.externalstorage.documents";

        assertEquals(
                new File(primary, "Games/yuno").getPath(),
                LinkedGameStorage.resolveDocumentIdToFile(context, auth, "primary:Games/yuno", primary, volumes).getPath()
        );
        assertEquals(
                new File(new File(primary, Environment.DIRECTORY_DOCUMENTS), "Elf/biniku").getPath(),
                LinkedGameStorage.resolveDocumentIdToFile(context, auth, "home:Elf/biniku", primary, volumes).getPath()
        );
        assertEquals(
                new File(sdCardRoot, "ElfGames/datsuijan3").getPath(),
                LinkedGameStorage.resolveDocumentIdToFile(context, auth, "1A2B-3C4D:ElfGames/datsuijan3", primary, volumes).getPath()
        );
        assertEquals(
                "/storage/1A2B-3C4D/Games",
                LinkedGameStorage.resolveDocumentIdToFile(
                        context, "com.android.providers.downloads.documents", "raw:/storage/1A2B-3C4D/Games", primary, volumes
                ).getPath()
        );
        assertEquals(
                "/storage/emulated/0/Games",
                LinkedGameStorage.resolveTreeUriToFile(
                        context, Uri.parse("file:///storage/emulated/0/Games"), primary, volumes
                ).getPath()
        );

        // Security checks: traversal, NUL byte, unknown authority
        assertNull(LinkedGameStorage.resolveDocumentIdToFile(context, auth, "primary:Games/../../etc", primary, volumes));
        assertNull(LinkedGameStorage.resolveDocumentIdToFile(context, auth, "primary:Games/\u0000evil", primary, volumes));
        assertNull(LinkedGameStorage.resolveDocumentIdToFile(context, "com.example.other", "primary:Games/yuno", primary, volumes));
    }

    @Test
    public void resolveManualPath_normalizesQuotesAndSdcardShortcut() {
        File primaryRoot = android.os.Environment.getExternalStorageDirectory();
        assertEquals("/storage/1A2B-3C4D/Games", LinkedGameStorage.resolveManualPath("  \"/storage/1A2B-3C4D/Games\"  ").getPath());
        assertEquals(new File(primaryRoot, "Games/yuno").getPath(), LinkedGameStorage.resolveManualPath("sdcard/Games/yuno").getPath());
        assertEquals(new File(primaryRoot, "Games/yuno").getPath(), LinkedGameStorage.resolveManualPath("/sdcard/Games/yuno").getPath());
        assertEquals(primaryRoot.getPath(), LinkedGameStorage.resolveManualPath("sdcard").getPath());
        assertNull(LinkedGameStorage.resolveManualPath("relative/path"));
        assertNull(LinkedGameStorage.resolveManualPath("   "));
        assertNull(LinkedGameStorage.resolveManualPath("/bad/\u0000path"));
    }

    @Test
    public void extractVolumeRootFromAppExternalDir_parsesRemovableVolumeRoot() {
        assertEquals(
                "/storage/1A2B-3C4D",
                LinkedGameStorage.extractVolumeRootFromAppExternalDir(
                        new File("/storage/1A2B-3C4D/Android/data/io.github.elfhub/files")
                ).getPath()
        );
        assertNull(LinkedGameStorage.extractVolumeRootFromAppExternalDir(new File("/data/user/0/io.github.elfhub/files")));
    }

    @Test
    public void inspectAndLink_singleDirectGame_andElfimageWrapper() throws Exception {
        File yunoDir = new File(sdCardRoot, "YU-NO");
        createAi5Game(new File(yunoDir, "ELFIMAGE"), null);
        List<File> managed = Collections.singletonList(managedGamesRoot);

        LinkInspectResult inspected = LinkedGameStorage.inspectLinkTarget(context, yunoDir, null, managed);
        assertTrue("Expected SingleGame keeping outer YU-NO dir, got " + inspected, inspected instanceof LinkInspectResult.SingleGame);
        assertEquals(
                LinkedGameStorage.normalizePath(yunoDir),
                LinkedGameStorage.normalizePath(((LinkInspectResult.SingleGame) inspected).getGameDir())
        );

        LinkApplyResult applyRes = LinkedGameStorage.linkDirectory(context, yunoDir, null, managed);
        assertNull(applyRes.getError());
        assertFalse(applyRes.getAlreadyLinked());
        assertEquals(1, applyRes.getAddedGames().size());

        List<LinkedGameStorage.ResolvedLinkedGame> resolved = LinkedGameStorage.INSTANCE.resolveLinkedGames$app_debug(context, managed);
        assertEquals(1, resolved.size());
        assertEquals(LinkedGameStorage.normalizePath(yunoDir), LinkedGameStorage.normalizePath(resolved.get(0).getEntryDir()));
        assertEquals(LinkedGameStorage.normalizePath(new File(yunoDir, "ELFIMAGE")), LinkedGameStorage.normalizePath(resolved.get(0).getCandidate().getRoot()));
        assertEquals(ElfEngine.AI5WIN, resolved.get(0).getCandidate().getEngine());
    }

    @Test
    public void inspectAndLink_libraryFolder_discoversMultipleGamesAndUnlinksSingleWithoutDeletingFiles() throws Exception {
        File libDir = new File(sdCardRoot, "ElfCollection");
        assertTrue(libDir.mkdirs());
        File binikuDir = new File(libDir, "biniku");
        File dj3Dir = new File(libDir, "datsuijan3");
        File ignoredDir = new File(libDir, "directx9c");
        File hiddenDir = new File(libDir, ".hidden");
        createAi6Game(binikuDir, null);
        createAi5Game(dj3Dir, null);
        assertTrue(new File(dj3Dir, "savedatsui3").mkdirs());
        assertTrue(ignoredDir.mkdirs());
        writeBytes(new File(ignoredDir, "DXSETUP.exe"), new byte[8]);
        createAi6Game(hiddenDir, null);
        List<File> managed = Collections.singletonList(managedGamesRoot);

        LinkApplyResult res = LinkedGameStorage.linkDirectory(context, libDir, null, managed);
        assertNull(res.getError());
        assertTrue(res.getLibraryAdded());
        assertEquals(2, res.getAddedGames().size());

        List<File> resolvedBefore = LinkedGameStorage.resolveLinkedGameDirs(context, managed);
        assertEquals(2, resolvedBefore.size());

        // Unlink ONLY biniku from library: sibling datsuijan3 remains linked, and NO files are deleted.
        assertTrue(LinkedGameStorage.unlinkGamePath(context, binikuDir));
        assertTrue("Original biniku directory must NEVER be deleted", binikuDir.isDirectory());
        assertTrue("Original biniku exe must NEVER be deleted", new File(binikuDir, "AI6WIN.exe").isFile());

        List<File> resolvedAfter = LinkedGameStorage.resolveLinkedGameDirs(context, managed);
        assertEquals(1, resolvedAfter.size());
        assertEquals(LinkedGameStorage.normalizePath(dj3Dir), LinkedGameStorage.normalizePath(resolvedAfter.get(0)));

        // Re-linking biniku clears its exclusion cleanly.
        assertTrue(LinkedGameStorage.addGameEntry(context, binikuDir));
        assertEquals(2, LinkedGameStorage.resolveLinkedGameDirs(context, managed).size());
    }

    @Test
    public void inspectAndLink_rejectsManagedRootMissingEmptyAndWrongGame() throws Exception {
        List<File> managed = Collections.singletonList(managedGamesRoot);

        File managedGame = new File(managedGamesRoot, "biniku");
        createAi6Game(managedGame, null);
        assertEquals(
                LinkError.ALREADY_MANAGED,
                LinkedGameStorage.linkDirectory(context, managedGame, null, managed).getError()
        );

        assertEquals(
                LinkError.NOT_FOUND,
                LinkedGameStorage.linkDirectory(context, new File(sdCardRoot, "does_not_exist"), null, managed).getError()
        );

        File emptyDir = new File(sdCardRoot, "empty");
        assertTrue(emptyDir.mkdirs());
        assertEquals(
                LinkError.NO_GAME_FOUND,
                LinkedGameStorage.linkDirectory(context, emptyDir, null, managed).getError()
        );

        File binikuDir = new File(sdCardRoot, "biniku");
        createAi6Game(binikuDir, null);
        assertEquals(
                LinkError.WRONG_GAME,
                LinkedGameStorage.linkDirectory(context, binikuDir, "yuno", managed).getError()
        );

        // words_worth <-> words_worth_classic compatibility
        File wwDir = new File(sdCardRoot, "Words Worth");
        createAi5Game(wwDir, null);
        assertNull(
                LinkedGameStorage.linkDirectory(context, wwDir, "words_worth_classic", managed).getError()
        );
    }

    @Test
    public void gameList_integratesLinkedBuiltInAndCustomGames_andDeleteGameNeverDeletesExternalFiles() throws Exception {
        File customA = new File(sdCardRoot, "vol1/MysteryElfGame");
        File customB = new File(sdCardRoot, "vol2/MysteryElfGame");
        File yunoExt = new File(sdCardRoot, "yuno_tf");
        createAi6Game(customA, null);
        createAi5Game(customB, null);
        createAi5Game(yunoExt, null);
        writeText(new File(yunoExt, "AI5ENG.INI"), "[FILE]\nMesArc=1\n");

        assertNull(LinkedGameStorage.linkDirectory(context, customA).getError());
        assertNull(LinkedGameStorage.linkDirectory(context, customB).getError());
        assertNull(LinkedGameStorage.linkDirectory(context, yunoExt, "yuno").getError());

        List<InstalledGame> scanned = GameList.INSTANCE.scanAll(context, GameSortMode.CATALOG);
        InstalledGame yuno = null;
        int customCount = 0;
        String firstCustomId = null;
        String secondCustomId = null;
        for (InstalledGame g : scanned) {
            if ("yuno".equals(g.getEntry().getId())) {
                yuno = g;
            } else if (g.isLinked() && g.getEntry().getId().startsWith("custom_")) {
                customCount++;
                if (firstCustomId == null) firstCustomId = g.getEntry().getId();
                else secondCustomId = g.getEntry().getId();
            }
        }
        assertNotNull(yuno);
        assertTrue(yuno.isInstalled());
        assertTrue(yuno.isLinked());
        assertEquals(LinkedGameStorage.normalizePath(yunoExt), LinkedGameStorage.normalizePath(yuno.getGameRoot()));

        // Two distinct external folders with identical basenames must receive distinct custom IDs
        assertEquals(2, customCount);
        assertNotEquals(firstCustomId, secondCustomId);

        // findInstalledById resolves linked built-in game
        InstalledGame byId = GameList.INSTANCE.findInstalledById(context, "yuno");
        assertNotNull(byId);
        assertTrue(byId.isLinked());

        // Safety invariant: GameList.deleteGame on a linked game ONLY unlinks and preserves all files!
        assertTrue(GameList.INSTANCE.deleteGame(context, yuno));
        assertTrue("yuno external dir must still exist", yunoExt.isDirectory());
        assertTrue("yuno external AI5WIN.exe must still exist", new File(yunoExt, "AI5WIN.exe").isFile());
        InstalledGame afterUnlink = GameList.INSTANCE.findInstalledById(context, "yuno");
        assertNotNull(afterUnlink);
        assertFalse(afterUnlink.isInstalled());
    }

    @Test
    public void symlinkChildInLibrary_canonicalizesAndUnlinksCleanly() throws Exception {
        File realGame = new File(sdCardRoot, "real_storage/datsuijan3");
        createAi5Game(realGame, null);
        assertTrue(new File(realGame, "savedatsui3").mkdirs());

        File libDir = new File(sdCardRoot, "symlink_lib");
        assertTrue(libDir.mkdirs());
        File linkPath = new File(libDir, "dj3_link");
        Files.createSymbolicLink(linkPath.toPath(), realGame.toPath());
        List<File> managed = Collections.singletonList(managedGamesRoot);

        LinkApplyResult res = LinkedGameStorage.linkDirectory(context, libDir, null, managed);
        assertNull(res.getError());
        List<File> resolved = LinkedGameStorage.resolveLinkedGameDirs(context, managed);
        assertEquals(1, resolved.size());
        assertEquals(LinkedGameStorage.normalizePath(realGame), LinkedGameStorage.normalizePath(resolved.get(0)));

        assertTrue(LinkedGameStorage.unlinkGamePath(context, realGame));
        assertTrue(LinkedGameStorage.resolveLinkedGameDirs(context, managed).isEmpty());
        assertTrue("Symlink target files must remain untouched", new File(realGame, "AI5WIN.exe").isFile());
    }
}
