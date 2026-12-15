package io.github.elfhub;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.Set;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

public class TouchControlsGuideTest {
    @Rule
    public final TemporaryFolder tmp = new TemporaryFolder();

    private static void writeFile(File file, byte[] bytes) throws Exception {
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(bytes);
        }
    }

    @Test
    public void resolvesEngineFromGameDirectoryAndCatalogId() throws Exception {
        File ai6Dir = tmp.newFolder("Biniku");
        writeFile(new File(ai6Dir, "AI6WIN.exe"), new byte[]{0x4D, 0x5A, (byte) 0x90, 0x00});
        writeFile(new File(ai6Dir, "AI6WIN.INI"), "[Script]\nStartUp=start.mes\n".getBytes(StandardCharsets.UTF_8));
        writeFile(new File(ai6Dir, "mes.arc"), new byte[64]);
        assertEquals(
                TouchGuideEngine.AI6WIN,
                TouchControlsGuide.resolveEngine(ai6Dir, null, null)
        );

        File ai5Dir = tmp.newFolder("Doukyuusei");
        writeFile(new File(ai5Dir, "AI5WIN.exe"), new byte[]{0x4D, 0x5A, (byte) 0x90, 0x00});
        writeFile(new File(ai5Dir, "AI5WIN.INI"), "[FILE]\nMesArc=1\nMesName=mes.arc\n".getBytes(StandardCharsets.UTF_8));
        writeFile(new File(ai5Dir, "mes.arc"), new byte[64]);
        assertEquals(
                TouchGuideEngine.AI5WIN,
                TouchControlsGuide.resolveEngine(ai5Dir, null, null)
        );

        assertEquals(
                TouchGuideEngine.AI6WIN,
                TouchControlsGuide.resolveEngine(null, "biniku", null)
        );
        assertEquals(
                TouchGuideEngine.AI5WIN,
                TouchControlsGuide.resolveEngine(null, "doukyuusei", null)
        );
        // Explicit engine override takes precedence
        assertEquals(
                TouchGuideEngine.AI5WIN,
                TouchControlsGuide.resolveEngine(ai6Dir, "biniku", ElfEngine.AI5WIN)
        );
        // Installed game directory overrides catalog ID fallback
        assertEquals(
                TouchGuideEngine.AI6WIN,
                TouchControlsGuide.resolveEngine(ai6Dir, "doukyuusei", null)
        );
    }

    @Test
    public void allEnginesAndLanguagesExposeConciseAnimatedCards() {
        boolean[][] locales = new boolean[][]{
                {true, false},  // zh
                {false, true},  // ja
                {false, false}  // en
        };
        for (boolean[] loc : locales) {
            boolean isZh = loc[0];
            boolean isJa = loc[1];
            assertFalse(TouchControlsGuide.dialogTitle(isZh, isJa).trim().isEmpty());
            for (TouchGuideEngine engine : TouchGuideEngine.values()) {
                TouchGuideSection section = TouchControlsGuide.sectionFor(engine, isZh, isJa);
                assertFalse(section.getTabLabel().trim().isEmpty());
                assertTrue(section.getItems().size() >= 4);
                boolean hasEmphasized = false;
                Set<TouchGestureAnimation> seenAnimations = new HashSet<>();
                for (TouchControlMapping item : section.getItems()) {
                    assertFalse(item.getAction().trim().isEmpty());
                    assertFalse(item.getGesture().trim().isEmpty());
                    assertTrue("Action too long: " + item.getAction(), item.getAction().length() <= 14);
                    assertTrue("Gesture too long: " + item.getGesture(), item.getGesture().length() <= 16);
                    assertTrue(item.getAnimation().getStaticPhase() > 0f && item.getAnimation().getStaticPhase() < 1f);
                    assertTrue(seenAnimations.add(item.getAnimation()));
                    if (item.getEmphasized()) {
                        hasEmphasized = true;
                    }
                }
                assertTrue(hasEmphasized);
            }
        }
    }

    @Test
    public void ai6winAndAi5winSectionsMatchRealNativeGestures() {
        TouchGuideSection ai6Zh = TouchControlsGuide.sectionFor(TouchGuideEngine.AI6WIN, true, false);
        boolean hasTwoFingerRight = false;
        boolean hasBacklogSwipe = false;
        boolean hasFloatingTools = false;
        for (TouchControlMapping item : ai6Zh.getItems()) {
            if (item.getAnimation() == TouchGestureAnimation.TWO_FINGER_TAP && item.getAction().contains("右键")) {
                hasTwoFingerRight = true;
            }
            if (item.getAnimation() == TouchGestureAnimation.BACKLOG_SWIPE && item.getAction().contains("回看")) {
                hasBacklogSwipe = true;
            }
            if (item.getAnimation() == TouchGestureAnimation.FLOATING_TOOLS) {
                hasFloatingTools = true;
            }
        }
        assertTrue(hasTwoFingerRight);
        assertTrue(hasBacklogSwipe);
        assertTrue(hasFloatingTools);

        TouchGuideSection ai5Zh = TouchControlsGuide.sectionFor(TouchGuideEngine.AI5WIN, true, false);
        boolean hasAi5Right = false;
        boolean hasAi5Pad = false;
        boolean hasAi5Back = false;
        for (TouchControlMapping item : ai5Zh.getItems()) {
            if (item.getAnimation() == TouchGestureAnimation.TWO_FINGER_TAP && item.getAction().contains("右键")) {
                hasAi5Right = true;
            }
            if (item.getAnimation() == TouchGestureAnimation.FLOATING_TOOLS) {
                hasAi5Pad = true;
            }
            if (item.getAnimation() == TouchGestureAnimation.SYSTEM_BACK) {
                hasAi5Back = true;
            }
        }
        assertTrue(hasAi5Right);
        assertTrue(hasAi5Pad);
        assertTrue(hasAi5Back);
    }
}
