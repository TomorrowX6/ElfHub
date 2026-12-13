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

    private void checkPromotion(String slug, String editionFolder, String nativeId) throws Exception {
        Context context = RuntimeEnvironment.getApplication();
        File source = temporary.newFolder(editionFolder);
        Files.write(new File(source, "AI5WIN.INI").toPath(), new byte[0]);
        Files.write(new File(source, "START.MES").toPath(), new byte[]{0});
        ElfCatalogEntry entry = GameCatalog.INSTANCE.findById(slug);
        assertEquals(nativeId, GameCatalog.INSTANCE.detectAi5GameId(source, entry));

        File gameRoot = new File(AppStorage.INSTANCE.gamesDir(context), slug);
        InstallManager.INSTANCE.promoteLocalImport$app_debug(source, gameRoot, Collections.singletonList(editionFolder));
        InstalledGame game = GameList.INSTANCE.findInstalledById(context, slug);
        assertNotNull(game);
        assertEquals(nativeId, game.getAi5GameId());
    }
}
