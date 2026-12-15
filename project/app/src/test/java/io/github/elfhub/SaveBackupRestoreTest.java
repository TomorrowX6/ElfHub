package io.github.elfhub;

import java.io.File;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.HashSet;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;
import kotlin.Unit;
import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import static org.junit.Assert.*;

public class SaveBackupRestoreTest {
    @Rule public TemporaryFolder temporary = new TemporaryFolder();

    private File live() throws IOException {
        File live = temporary.newFolder("saves");
        write(new File(live, "original.sav"), "original");
        write(new File(live, ".hidden"), "hidden");
        assertTrue(new File(live, ".settings").mkdir());
        write(new File(live, ".settings/config"), "settings");
        return live;
    }

    private static void write(File file, String value) throws IOException {
        File parent = file.getParentFile();
        if (parent != null && !parent.exists()) {
            assertTrue(parent.mkdirs());
        }
        Files.write(file.toPath(), value.getBytes(StandardCharsets.UTF_8));
    }

    private static String read(File file) throws IOException {
        return new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8);
    }

    private File archive(String... names) throws IOException {
        File archive = temporary.newFile("backup.zip");
        try (ZipOutputStream zip = new ZipOutputStream(Files.newOutputStream(archive.toPath()))) {
            for (String name : names) {
                byte[] bytes = "replacement".getBytes(StandardCharsets.UTF_8);
                ZipEntry entry = new ZipEntry(name);
                entry.setMethod(ZipEntry.STORED);
                entry.setSize(bytes.length);
                entry.setCompressedSize(bytes.length);
                CRC32 crc = new CRC32();
                crc.update(bytes);
                entry.setCrc(crc.getValue());
                zip.putNextEntry(entry);
                zip.write(bytes);
                zip.closeEntry();
            }
        }
        return archive;
    }

    private int restore(File zip, File live) {
        return SaveBackupRestore.INSTANCE.restore(zip, live, () -> Unit.INSTANCE, File::renameTo);
    }

    private void assertNoTemporaryDirectories() {
        assertFalse(Arrays.stream(temporary.getRoot().listFiles())
                .anyMatch(file -> file.getName().startsWith(".restore_")));
    }

    private void assertOriginal(File live) throws IOException {
        assertEquals("original", read(new File(live, "original.sav")));
        assertEquals("hidden", read(new File(live, ".hidden")));
        assertEquals("settings", read(new File(live, ".settings/config")));
        assertEquals(3, live.listFiles().length);
        assertNoTemporaryDirectories();
    }

    @Test public void corruptCrcDoesNotTouchLiveSaves() throws IOException {
        File live = live();
        File zip = archive("SaveData/new.sav");
        byte[] bytes = Files.readAllBytes(zip.toPath());
        int offset = new String(bytes, StandardCharsets.ISO_8859_1).indexOf("replacement");
        assertTrue(offset >= 0);
        bytes[offset] ^= 1;
        Files.write(zip.toPath(), bytes);
        IOException error = assertThrows(IOException.class, () -> restore(zip, live));
        assertTrue(error.getMessage().contains("Corrupt entry"));
        assertOriginal(live);
    }

    @Test public void successfulRestoreReplacesWholeSaveSet() throws IOException {
        File live = live();
        assertEquals(2, restore(archive("SaveData/new.sav", "SaveData/sub/slot.sav"), live));
        assertEquals("replacement", read(new File(live, "new.sav")));
        assertEquals("replacement", read(new File(live, "sub/slot.sav")));
        assertEquals("hidden", read(new File(live, ".hidden")));
        assertEquals("settings", read(new File(live, ".settings/config")));
        assertFalse(new File(live, "original.sav").exists());
        assertNoTemporaryDirectories();
    }

    @Test public void extractionFailureAfterFirstFilePreservesOriginal() throws IOException {
        File live = live();
        File zip = archive("SaveData/new.sav", "SaveData/new.sav/child");
        assertThrows(IOException.class, () -> restore(zip, live));
        assertOriginal(live);
    }

    @Test public void failedInstallRollsBackDirectorySwap() throws IOException {
        File live = live();
        File zip = archive("SaveData/new.sav");
        int[] moves = {0};
        assertThrows(IOException.class, () -> SaveBackupRestore.INSTANCE.restore(
                zip, live, () -> Unit.INSTANCE, (from, to) -> {
                    moves[0]++;
                    return moves[0] != 2 && from.renameTo(to);
                }));
        assertEquals(3, moves[0]);
        assertOriginal(live);
    }

    @Test public void hiddenDirectoryCreationFailurePreservesOriginal() throws IOException {
        File live = live();
        File emptyHidden = new File(live, ".empty");
        assertTrue(emptyHidden.mkdir());
        File zip = archive("SaveData/new.sav");
        int[] moves = {0};
        int[] failedCreations = {0};
        IOException error = assertThrows(IOException.class, () -> SaveBackupRestore.INSTANCE.restore(
                zip, live, () -> Unit.INSTANCE, (from, to) -> {
                    moves[0]++;
                    return from.renameTo(to);
                }, directory -> {
                    if (directory.getName().equals(".empty")) {
                        failedCreations[0]++;
                        return false;
                    }
                    return directory.mkdir();
                }));
        assertTrue(error.getMessage().contains("Cannot create hidden save directory"));
        assertEquals(1, failedCreations[0]);
        assertEquals(0, moves[0]);
        assertTrue(emptyHidden.isDirectory());
        assertEquals(0, emptyHidden.list().length);
        assertEquals("original", read(new File(live, "original.sav")));
        assertEquals("hidden", read(new File(live, ".hidden")));
        assertEquals("settings", read(new File(live, ".settings/config")));
        assertEquals(4, live.listFiles().length);
        assertNoTemporaryDirectories();
    }

    @Test public void emptyArchivePreservesOnlyHiddenEntries() throws IOException {
        File live = live();
        assertEquals(0, restore(archive(), live));
        assertTrue(live.isDirectory());
        assertEquals(new HashSet<>(Arrays.asList(".hidden", ".settings")),
                new HashSet<>(Arrays.asList(live.list())));
        assertEquals("hidden", read(new File(live, ".hidden")));
        assertEquals("settings", read(new File(live, ".settings/config")));
    }

    @Test public void beforeSwapFailurePreservesOriginal() throws IOException {
        File live = live();
        File zip = archive("SaveData/new.sav");
        assertThrows(UncheckedIOException.class, () -> SaveBackupRestore.INSTANCE.restore(
                zip, live, () -> { throw new UncheckedIOException(new IOException("Backup failed")); },
                File::renameTo));
        assertOriginal(live);
    }

    @Test public void restoreSkipsDiagnosticLogsAndPreservesTimestamps() throws IOException {
        File live = live();
        long oldTime = ((System.currentTimeMillis() - 3L * 24L * 60L * 60L * 1000L) / 2000L) * 2000L;
        File zip = temporary.newFile("backup_with_logs.zip");
        try (ZipOutputStream zos = new ZipOutputStream(Files.newOutputStream(zip.toPath()))) {
            for (String name : new String[]{
                    "SaveData/new.sav",
                    "SaveData/crash.log",
                    "SaveData/crash_history.log",
                    "SaveData/last_error.log"
            }) {
                byte[] bytes = "replacement".getBytes(StandardCharsets.UTF_8);
                ZipEntry entry = new ZipEntry(name);
                entry.setMethod(ZipEntry.STORED);
                entry.setSize(bytes.length);
                entry.setCompressedSize(bytes.length);
                entry.setTime(oldTime);
                CRC32 crc = new CRC32();
                crc.update(bytes);
                entry.setCrc(crc.getValue());
                zos.putNextEntry(entry);
                zos.write(bytes);
                zos.closeEntry();
            }
        }

        assertEquals(1, restore(zip, live));
        File restored = new File(live, "new.sav");
        assertTrue(restored.isFile());
        assertTrue(Math.abs(restored.lastModified() - oldTime) <= 2000L);
        assertFalse(new File(live, "crash.log").exists());
        assertFalse(new File(live, "crash_history.log").exists());
        assertFalse(new File(live, "last_error.log").exists());
        assertEquals("hidden", read(new File(live, ".hidden")));
        assertEquals("settings", read(new File(live, ".settings/config")));
        assertNoTemporaryDirectories();
    }

    @Test public void restorePreservesLiveDiagnosticLogsAndModificationTimes() throws IOException {
        File live = live();
        long oldLogTime = ((System.currentTimeMillis() - 5L * 24L * 60L * 60L * 1000L) / 1000L) * 1000L;
        File liveCrash = new File(live, "crash.log");
        File liveHistory = new File(live, "crash_history.log");
        File nestedDir = new File(live, "nested");
        assertTrue(nestedDir.mkdir());
        File nestedCrash = new File(nestedDir, "crash.log");
        write(liveCrash, "live-crash");
        write(liveHistory, "live-history");
        write(nestedCrash, "nested-live-crash");
        assertTrue(liveCrash.setLastModified(oldLogTime));
        assertTrue(liveHistory.setLastModified(oldLogTime));
        assertTrue(nestedCrash.setLastModified(oldLogTime));

        File zip = archive("SaveData/new.sav", "SaveData/crash.log");
        assertEquals(1, restore(zip, live));

        assertEquals("replacement", read(new File(live, "new.sav")));
        assertFalse(new File(live, "original.sav").exists());
        assertEquals("live-crash", read(liveCrash));
        assertEquals("live-history", read(liveHistory));
        assertEquals("nested-live-crash", read(nestedCrash));
        assertEquals(oldLogTime, liveCrash.lastModified());
        assertEquals(oldLogTime, liveHistory.lastModified());
        assertEquals(oldLogTime, nestedCrash.lastModified());
        assertNoTemporaryDirectories();
    }

    @Test public void clearSaveFilesPreservesHiddenAndDiagnosticLogs() throws IOException {
        File live = live();
        long oldLogTime = ((System.currentTimeMillis() - 4L * 24L * 60L * 60L * 1000L) / 1000L) * 1000L;
        File history = new File(live, "crash_history.log");
        write(history, "history-entry");
        assertTrue(history.setLastModified(oldLogTime));

        File emptySub = new File(live, "emptySub");
        assertTrue(emptySub.mkdir());
        write(new File(emptySub, "slot02.sav"), "slot02");

        File logSub = new File(live, "logSub");
        assertTrue(logSub.mkdir());
        write(new File(logSub, "slot03.sav"), "slot03");
        File nestedCrash = new File(logSub, "crash.log");
        write(nestedCrash, "nested-entry");
        assertTrue(nestedCrash.setLastModified(oldLogTime));

        SaveBackupRestore.INSTANCE.clearSaveFiles(live);

        assertFalse(new File(live, "original.sav").exists());
        assertFalse(emptySub.exists());
        assertFalse(new File(logSub, "slot03.sav").exists());
        assertEquals("history-entry", read(history));
        assertEquals(oldLogTime, history.lastModified());
        assertEquals("nested-entry", read(nestedCrash));
        assertEquals(oldLogTime, nestedCrash.lastModified());
        assertEquals("hidden", read(new File(live, ".hidden")));
        assertEquals("settings", read(new File(live, ".settings/config")));
    }

    @Test public void screenshotsDirectoryIsPreservedAcrossRestoreAndClear() throws IOException {
        File live = live();
        long shotTime = ((System.currentTimeMillis() - 2L * 24L * 60L * 60L * 1000L) / 1000L) * 1000L;
        File shotsDir = new File(live, "Screenshots");
        assertTrue(shotsDir.mkdir());
        File shotFile = new File(shotsDir, "shot001.bmp");
        write(shotFile, "live-screenshot-bytes");
        assertTrue(shotFile.setLastModified(shotTime));

        // Restore must preserve live Screenshots/ and ignore any Screenshots/ entries in the backup zip
        File zip = archive("SaveData/new.sav", "SaveData/Screenshots/shot001.bmp", "SaveData/Screenshots/stale.bmp");
        assertEquals(1, restore(zip, live));
        assertEquals("replacement", read(new File(live, "new.sav")));
        assertEquals("live-screenshot-bytes", read(shotFile));
        assertEquals(shotTime, shotFile.lastModified());
        assertFalse(new File(shotsDir, "stale.bmp").exists());

        // Clear must also preserve Screenshots/ intact while wiping save files
        SaveBackupRestore.INSTANCE.clearSaveFiles(live);
        assertFalse(new File(live, "new.sav").exists());
        assertTrue(shotsDir.isDirectory());
        assertEquals("live-screenshot-bytes", read(shotFile));
        assertEquals(shotTime, shotFile.lastModified());
        assertNoTemporaryDirectories();
    }
}
