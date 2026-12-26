#!/usr/bin/env python3
"""Validate all 3 SDL2 UIKit patch scripts and EnginePlatform lifecycle hooks offline."""

from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
IOS_DIR = ROOT / "ios"


class SdlPatchAndLifecycleChecks(unittest.TestCase):
    def _run_cmake_patch(self, patch_file: Path, source_dir: Path) -> subprocess.CompletedProcess:
        return subprocess.run(
            ["cmake", f"-DSOURCE_DIR={source_dir}", "-P", str(patch_file)],
            capture_output=True,
            text=True,
        )

    def test_lifecycle_patch_apply_idempotent_and_rejects_mismatch(self):
        patch = IOS_DIR / "patch-sdl-lifecycle.cmake"
        recipe = patch.read_text(encoding="utf-8")
        old = re.search(r"set\(old \[=\[(.*?)\]=\]\)", recipe, re.S).group(1)
        new = re.search(r"set\(new \[=\[(.*?)\]=\]\)", recipe, re.S).group(1)

        with tempfile.TemporaryDirectory() as tmp:
            src_dir = Path(tmp)
            target = src_dir / "src/video/uikit/SDL_uikitevents.m"
            target.parent.mkdir(parents=True)
            target.write_text(f"void UIKit_PumpEvents(void) {{\n{old}\n}}\n", encoding="utf-8")

            r1 = self._run_cmake_patch(patch, src_dir)
            self.assertEqual(r1.returncode, 0, r1.stderr)
            patched = target.read_text(encoding="utf-8")
            self.assertIn(new, patched)

            # Idempotent second run
            r2 = self._run_cmake_patch(patch, src_dir)
            self.assertEqual(r2.returncode, 0, r2.stderr)
            self.assertEqual(target.read_text(encoding="utf-8"), patched)

            # Rejects mismatched source
            target.write_text("unrelated SDL source", encoding="utf-8")
            r3 = self._run_cmake_patch(patch, src_dir)
            self.assertNotEqual(r3.returncode, 0)
            self.assertIn("Unexpected SDL UIKit event pump source", r3.stderr)

    def test_messagebox_patch_apply_idempotent_and_rejects_mismatch(self):
        patch = IOS_DIR / "patch-sdl-messagebox.cmake"
        recipe = patch.read_text(encoding="utf-8")
        old_wait = re.search(r"set\(old_wait \[=\[(.*?)\]=\]\)", recipe, re.S).group(1)
        new_wait = re.search(r"set\(new_wait \[=\[(.*?)\]=\]\)", recipe, re.S).group(1)
        old_present = re.search(r"set\(old_present \[=\[(.*?)\]=\]\)", recipe, re.S).group(1)
        new_present = re.search(r"set\(new_present \[=\[(.*?)\]=\]\)", recipe, re.S).group(1)

        with tempfile.TemporaryDirectory() as tmp:
            src_dir = Path(tmp)
            target = src_dir / "src/video/uikit/SDL_uikitmessagebox.m"
            target.parent.mkdir(parents=True)
            target.write_text(f"{old_wait}\n\nstatic BOOL show(void) {{\n{old_present}\n}}\n", encoding="utf-8")

            r1 = self._run_cmake_patch(patch, src_dir)
            self.assertEqual(r1.returncode, 0, r1.stderr)
            patched = target.read_text(encoding="utf-8")
            self.assertIn(new_wait, patched)
            self.assertIn(new_present, patched)
            self.assertIn("alertwindow.windowScene = nil;", patched)

            r2 = self._run_cmake_patch(patch, src_dir)
            self.assertEqual(r2.returncode, 0, r2.stderr)
            self.assertEqual(target.read_text(encoding="utf-8"), patched)

            target.write_text("corrupted messagebox file", encoding="utf-8")
            r3 = self._run_cmake_patch(patch, src_dir)
            self.assertNotEqual(r3.returncode, 0)

    def test_uikit_resize_patch_apply_idempotent_and_rejects_mismatch(self):
        patch = IOS_DIR / "patch-sdl-uikit-resize.cmake"
        recipe = patch.read_text(encoding="utf-8")

        def grab(var: str) -> str:
            return re.search(rf"set\({var} \[=\[(.*?)\]=\]\)", recipe, re.S).group(1)

        fixtures = {
            "src/video/SDL_video.c": grab("video_old"),
            "src/video/uikit/SDL_uikitwindow.m": "\n".join([grab("layout_old"), grab("view_old"), grab("uikit_old")]),
            "src/video/uikit/SDL_uikitmodes.m": grab("disconnect_old"),
            "src/video/uikit/SDL_uikitviewcontroller.m": "\n".join([grab("keyboard_old"), grab("start_old")]),
        }

        with tempfile.TemporaryDirectory() as tmp:
            src_dir = Path(tmp)
            for rel, content in fixtures.items():
                p = src_dir / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text(content + "\n", encoding="utf-8")

            r1 = self._run_cmake_patch(patch, src_dir)
            self.assertEqual(r1.returncode, 0, r1.stderr)
            after_first = {rel: (src_dir / rel).read_text(encoding="utf-8") for rel in fixtures}

            r2 = self._run_cmake_patch(patch, src_dir)
            self.assertEqual(r2.returncode, 0, r2.stderr)
            for rel, expected_text in after_first.items():
                self.assertEqual((src_dir / rel).read_text(encoding="utf-8"), expected_text)

            (src_dir / "src/video/SDL_video.c").write_text("mismatch", encoding="utf-8")
            r3 = self._run_cmake_patch(patch, src_dir)
            self.assertNotEqual(r3.returncode, 0)

    def test_lifecycle_loop_blocks_until_active_in_c(self):
        recipe = (IOS_DIR / "patch-sdl-lifecycle.cmake").read_text(encoding="utf-8")
        new = re.search(r"set\(new \[=\[(.*?)\]=\]\)", recipe, re.S).group(1)
        body = new.replace("UIApplication.sharedApplication.applicationState", "state")
        body = body.replace("#if defined(SDL_VIDEO_OPENGL_ES) || defined(SDL_VIDEO_OPENGL_ES2)", "")

        code = r"""
#include <assert.h>
enum { UIApplicationStateActive, kInactive, kBackground, kCFRunLoopDefaultMode, TRUE };
static int state, pumps, restores;
static void CFRunLoopRunInMode(int mode, double delay, int once) {
    assert(mode == kCFRunLoopDefaultMode && delay == 0.05 && once == TRUE);
    assert(restores == 0);
    if (++pumps == 3) state = UIApplicationStateActive;
}
static void UIKit_GL_RestoreCurrentContext(void) {
    assert(state == UIApplicationStateActive);
    restores++;
}
static void pump(void) {
""" + body + r"""
}
int main(void) {
    state = UIApplicationStateActive;
    pump();
    assert(pumps == 0 && restores == 1);
    for (int s = kInactive; s <= kBackground; s++) {
        pumps = restores = 0;
        state = s;
        pump();
        assert(pumps == 3 && restores == 1);
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "lifecycle_test.c"
            exe = Path(tmp) / "lifecycle_test"
            src.write_text(code, encoding="utf-8")
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_engine_platform_implements_all_locked_hooks(self):
        platform_m = (IOS_DIR / "App/EnginePlatform.m").read_text(encoding="utf-8")
        required_symbols = [
            "void elfhub_ios_begin_window(struct SDL_Window *window)",
            "void elfhub_ios_end_window(struct SDL_Window *window)",
            "void elfhub_ios_set_background_hook(void (*hook)(int background))",
            "void elfhub_ios_set_audio_retry_hook(void (*hook)(void))",
            "void elfhub_ios_tick(void)",
            "void elfhub_ios_set_runtime_state(int skip_active, int auto_active, int speed, int movie_playing)",
        ]
        for sig in required_symbols:
            self.assertIn(sig, platform_m, f"Missing locked C contract implementation: {sig}")
        self.assertIn("UISceneWillDeactivateNotification", platform_m)
        self.assertIn("UISceneDidEnterBackgroundNotification", platform_m)
        self.assertIn("UISceneWillEnterForegroundNotification", platform_m)
        self.assertIn("UISceneDidActivateNotification", platform_m)
        self.assertIn("SDL_OnApplicationWillResignActive();", platform_m)
        self.assertIn("SDL_OnApplicationDidEnterBackground();", platform_m)
        self.assertIn("SDL_OnApplicationWillEnterForeground();", platform_m)
        self.assertIn("SDL_OnApplicationDidBecomeActive();", platform_m)
        self.assertIn("AVAudioSessionInterruptionNotification", platform_m)
        self.assertIn("AVAudioSessionRouteChangeNotification", platform_m)
        self.assertIn("AVAudioSessionMediaServicesWereResetNotification", platform_m)
        self.assertIn("closing.windowScene = nil;", platform_m)
        self.assertIn("glFinish();", platform_m)

    def test_ios_launches_sdl_outside_main_dispatch_queue_and_after_renderer(self):
        game_lib = (IOS_DIR / "App/GameLibrary.swift").read_text(encoding="utf-8")
        app_swift = (IOS_DIR / "App/ElfHubApp.swift").read_text(encoding="utf-8")
        ai5_gfx = (ROOT / "ai5_engine/ai5-sdl2/src/gfx.c").read_text(encoding="utf-8")
        ai6_main = (ROOT / "engine/ai6_main.c").read_text(encoding="utf-8")

        self.assertIn("RunLoop.main.add(timer, forMode: .common)", game_lib)
        self.assertIn("MainActor.assumeIsolated", game_lib)
        self.assertIn("RunLoop.main.add(timer, forMode: .common)", app_swift)
        self.assertIn("MainActor.assumeIsolated", app_swift)

        # Runtime overlay attaches inside elfhub_ios_begin_window, which must run AFTER
        # SDL_CreateRenderer so SDL's Metal/GL view cannot cover the overlay buttons.
        ai5_ren_pos = ai5_gfx.index("SDL_CTOR(SDL_CreateRenderer, gfx.renderer")
        ai5_win_pos = ai5_gfx.index("elfhub_ios_begin_window(gfx.window);")
        self.assertGreater(ai5_win_pos, ai5_ren_pos)

        ai6_ren_pos = ai6_main.index("SDL_Renderer *ren = SDL_CreateRenderer(win,")
        ai6_win_pos = ai6_main.index("elfhub_ios_begin_window(win);", ai6_ren_pos)
        self.assertGreater(ai6_win_pos, ai6_ren_pos)


if __name__ == "__main__":
    unittest.main()
