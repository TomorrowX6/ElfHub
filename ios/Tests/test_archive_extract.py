#!/usr/bin/env python3
"""Host regression tests for ios/App/ArchiveExtract.c containment & symlink handling."""

import ctypes
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

ENTRY_CB = ctypes.CFUNCTYPE(
    ctypes.c_int,
    ctypes.c_void_p,
    ctypes.POINTER(ctypes.c_ubyte),
    ctypes.c_size_t,
    ctypes.c_int,
    ctypes.c_int64,
    ctypes.POINTER(ctypes.c_void_p),
)
PROGRESS_CB = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_int64)
PASSWORD_CB = ctypes.CFUNCTYPE(ctypes.c_char_p, ctypes.c_void_p)


class ArchiveExtractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory()
        cls.addClassCleanup(scratch.cleanup)
        lib_path = Path(scratch.name) / "archive_extract.so"
        src = Path(__file__).resolve().parents[1] / "App" / "ArchiveExtract.c"
        cmd = [
            "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC",
            str(src), "-o", str(lib_path), "-larchive",
        ]
        if sys.platform == "darwin":
            cmd.append("-liconv")
        subprocess.run(cmd, check=True)
        cls.lib = ctypes.CDLL(str(lib_path))
        cls.libc = ctypes.CDLL(None)
        cls.libc.strdup.argtypes = [ctypes.c_char_p]
        cls.libc.strdup.restype = ctypes.c_void_p
        cls.extract_fd = cls.lib.elfhub_extract_archive_fd
        cls.extract_fd.argtypes = [
            ctypes.c_int,
            ctypes.c_char_p,
            ctypes.c_char_p,
            ctypes.c_void_p,
            ENTRY_CB,
            PROGRESS_CB,
            PASSWORD_CB,
            ctypes.c_char_p,
            ctypes.c_size_t,
        ]
        cls.extract_fd.restype = ctypes.c_int

    def _run_extract(self, archive_path: Path, root_arg: Path, callback_dest: Path):
        err = ctypes.create_string_buffer(512)

        def on_entry(_ctx, raw_ptr, raw_len, is_dir, _size, out_path_ptr):
            rel = bytes(raw_ptr[:raw_len]).decode("utf-8", errors="replace").lstrip("/")
            if not rel:
                return 0
            target = callback_dest / rel
            if is_dir:
                target.mkdir(parents=True, exist_ok=True)
                return 0
            target.parent.mkdir(parents=True, exist_ok=True)
            out_path_ptr[0] = self.libc.strdup(str(target).encode("utf-8"))
            return 1

        fd = os.open(archive_path, os.O_RDONLY)
        try:
            rc = self.extract_fd(
                fd,
                str(root_arg).encode("utf-8"),
                None,
                None,
                ENTRY_CB(on_entry),
                PROGRESS_CB(lambda _c, _b: 1),
                PASSWORD_CB(),
                err,
                len(err),
            )
        finally:
            os.close(fd)
        return rc, err.value.decode("utf-8", errors="replace")

    def test_allows_symlinked_root_alias_like_ios_var_private_var(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            real_root = base / "private_var" / "staging"
            real_root.mkdir(parents=True)
            alias_var = base / "var"
            alias_var.symlink_to(base / "private_var", target_is_directory=True)
            alias_root = alias_var / "staging"

            archive = base / "nonomura_pack.zip"
            with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                zf.writestr("EDP3.dll", b"dll")
                zf.writestr("data/n_main.jpg", b"jpeg-bytes")

            # Mirrors iOS where destination_root resolves to /private/var/... while callback
            # emits /var/... paths: must succeed instead of failing with escaped-root error.
            rc, msg = self._run_extract(archive, real_root, alias_root)
            self.assertEqual(rc, 2, msg)
            self.assertEqual((real_root / "EDP3.dll").read_bytes(), b"dll")
            self.assertEqual((real_root / "data" / "n_main.jpg").read_bytes(), b"jpeg-bytes")

    def test_rejects_escape_outside_root(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            real_root = base / "staging"
            real_root.mkdir()
            outside = base / "outside"
            outside.mkdir()

            archive = base / "evil.zip"
            with zipfile.ZipFile(archive, "w") as zf:
                zf.writestr("pwn.txt", b"bad")

            rc, msg = self._run_extract(archive, real_root, outside)
            self.assertLess(rc, 0)
            self.assertIn("escaped destination directory", msg)
            self.assertFalse((outside / "pwn.txt").exists())

    def test_rejects_symlink_escape_inside_destination(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            real_root = base / "staging"
            real_root.mkdir()
            outside = base / "outside"
            outside.mkdir()
            (real_root / "escape").symlink_to(outside, target_is_directory=True)

            archive = base / "sym.zip"
            with zipfile.ZipFile(archive, "w") as zf:
                zf.writestr("escape/pwn.txt", b"bad")

            rc, msg = self._run_extract(archive, real_root, real_root)
            self.assertLess(rc, 0)
            self.assertIn("escaped destination directory", msg)
            self.assertFalse((outside / "pwn.txt").exists())


if __name__ == "__main__":
    unittest.main()
