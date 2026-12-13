import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest


ENGINE = Path(os.environ.get(
    "AI5_ENGINE_HOST",
    Path(__file__).resolve().parents[2] / "build/host-ai5/ai5_engine_host",
)).resolve()
JAPANESE = "　" * 15 + "日本語のテスト"
CHINESE = "中文"


def write_archive(path, line, encoding):
    # AIWIN: text opcode, 0xff-terminated dialogue, a one-tick wait, then end.
    mes = b"\x00" + line.encode(encoding) + b"\xff\x20\x01\xff\xff\xff"
    # Bitwise LZSS with literal tokens only and a zero end marker.
    bits = "".join(f"1{byte:08b}" for byte in mes) + "0" * 13
    bits += "0" * (-len(bits) % 8)
    data = bytes(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8))
    path.write_bytes(struct.pack("<I16sII", 1, b"START.MES", 28, len(data)) + data)


class ShuusakuEncodingTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.game = Path(temp.name)
        self.original_ini = self.game / "syuusaku.ini"
        self.original_ini.write_text("[FILE]\nMES=MESSAGE.ARC\n", encoding="ascii")
        write_archive(self.game / "MESSAGE.ARC", JAPANESE, "cp932")
        self.patch = self.game / "msg2chs.arc"
        write_archive(self.patch, CHINESE, "gbk")

    def run_game(self, encoding="auto", target=None):
        cmd = [str(ENGINE), "--game-id", "shuusaku", "--encoding", encoding,
               "--texthook-stdout", str(target or self.game)]
        result = subprocess.run(
            cmd, env={**os.environ, "SDL_AUDIODRIVER": "dummy",
                      "SDL_VIDEODRIVER": "dummy", "SDL_RENDER_DRIVER": "software"},
            encoding="utf-8", errors="replace", stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, timeout=10,
        )
        self.assertEqual(result.returncode, 0, result.stdout)
        return result.stdout

    def test_auto_prefers_chinese_archive_without_patch_ini(self):
        output = self.run_game()
        self.assertIn(CHINESE, output)
        self.assertNotIn(JAPANESE, output)
        self.assertNotIn("丂", output)

    def test_auto_decodes_short_dialogue_with_patch_ini(self):
        (self.game / "syuusak2.ini").write_text("[FILE]\nMES=msg2chs.arc\n", encoding="ascii")
        self.assertIn(CHINESE, self.run_game())

    def test_gbk_prefers_chinese_archive(self):
        self.assertIn(CHINESE, self.run_game("cp936"))

    def test_explicit_shift_jis_preserves_japanese(self):
        self.assertIn(JAPANESE, self.run_game("cp932"))

    def test_explicit_original_ini_preserves_japanese(self):
        self.assertIn(JAPANESE, self.run_game(target=self.original_ini))

    def test_invalid_chinese_archive_falls_back_to_japanese(self):
        self.patch.write_bytes(b"invalid")
        self.assertIn(JAPANESE, self.run_game())


if __name__ == "__main__":
    unittest.main()
