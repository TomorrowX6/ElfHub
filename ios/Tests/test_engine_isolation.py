#!/usr/bin/env python3
"""Audit staged Mach-O isolated AI5WIN & AI6WIN engine archives after iOS native build."""

from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]

EXPECTED_EXPORTS = {
    "ai6_engine": {
        "_ai6_engine_main",
        "_ai6_cmd_toggle_skip",
        "_ai6_cmd_toggle_auto",
        "_ai6_cmd_set_skip",
        "_ai6_cmd_set_auto",
        "_ai6_cmd_get_skip_auto_state",
        "_ai6_cmd_open_backlog",
        "_ai6_cmd_open_save",
        "_ai6_cmd_open_load",
        "_ai6_cmd_open_config",
        "_ai6_cmd_quick_save",
        "_ai6_cmd_quick_load",
        "_ai6_cmd_set_speed",
        "_ai6_cmd_return_title",
        "_ai6_cmd_save_screenshot",
        "_ai6_cmd_send_key",
        "_ai6_cmd_quit",
        "_ai6_inject_pointer_move",
        "_ai6_inject_mouse_button",
        "_ai6_inject_mouse_wheel",
        "_ai6_inject_key",
        "_ai6_get_canvas_size",
        "_ai6_audio_set_user_bus",
        "_ai6_audio_get_user_bus",
    },
    "ai5_engine": {
        "_ai5_engine_main",
        "_ai5_cmd_send_key",
        "_ai5_cmd_toggle_skip",
        "_ai5_cmd_set_skip",
        "_ai5_cmd_get_skip_state",
        "_ai5_cmd_quit",
        "_ai5_cmd_set_encoding",
        "_ai5_cmd_save_screenshot",
        "_ai5_inject_pointer_move",
        "_ai5_inject_mouse_button",
        "_ai5_inject_mouse_wheel",
        "_ai5_get_canvas_size",
        "_ai5_audio_set_paused",
        "_ai5_audio_retry_device",
        "_mixer_set_user_bus",
        "_mixer_get_user_bus",
    },
}

FORBIDDEN_SYMBOLS = {
    "_main",
    "_SDL_main",
}


class EngineIsolationChecks(unittest.TestCase):
    def test_isolated_archives_export_only_allowlisted_symbols(self):
        built_sdks = [
            sdk for sdk in ("iphonesimulator", "iphoneos")
            if (ROOT / "ios/build" / sdk / "stage/lib").is_dir()
        ]
        self.assertTrue(built_sdks, "Build native dependencies first with ios/build-native.sh")

        for sdk in built_sdks:
            lib = ROOT / "ios/build" / sdk / "stage/lib"
            for engine, expected in EXPECTED_EXPORTS.items():
                with self.subTest(sdk=sdk, engine=engine):
                    obj = lib / f"{engine}_isolated.o"
                    archive = lib / f"lib{engine}_isolated.a"
                    self.assertTrue(obj.is_file(), f"Missing isolated object: {obj}")
                    self.assertTrue(archive.is_file(), f"Missing isolated archive: {archive}")

                    defined_out = subprocess.check_output(["nm", "-gU", str(obj)], text=True)
                    actual = {line.split()[-1] for line in defined_out.splitlines() if line.strip()}

                    missing = expected - actual
                    extra = actual - expected
                    self.assertEqual(missing, set(), f"{engine} missing expected exports: {sorted(missing)}")
                    self.assertEqual(extra, set(), f"{engine} leaked unexpected exports: {sorted(extra)}")
                    self.assertTrue(actual.isdisjoint(FORBIDDEN_SYMBOLS), f"{engine} exported forbidden symbols")
                    self.assertFalse(
                        any("xmesh" in sym for sym in actual),
                        f"{engine} leaked shared ai6_xmesh symbols into global namespace",
                    )

                    undef_out = subprocess.check_output(["nm", "-u", str(obj)], text=True)
                    undef = {line.split()[-1] for line in undef_out.splitlines() if line.strip()}
                    self.assertIn("_SDL_Init", undef)
                    self.assertIn("_FT_Init_FreeType", undef)
                    self.assertIn("_elfhub_ios_begin_window", undef)
                    self.assertIn("_elfhub_ios_end_window", undef)

                    members = subprocess.check_output(["ar", "-t", str(archive)], text=True)
                    objects = [m for m in members.splitlines() if m and not m.startswith("__.SYMDEF")]
                    self.assertEqual(objects, [obj.name])


if __name__ == "__main__":
    unittest.main()
