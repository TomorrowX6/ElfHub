#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "$0")" && pwd)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../.." && pwd)"
SW_DIR="$REPO_ROOT/cmake/switch"
HUB_DIR="$SW_DIR/hub"
ANDROID_DIR="$REPO_ROOT/project/app/src/main"

TMP="$(mktemp -d "${TMPDIR:-/tmp}/elfhub-switch-test.XXXXXX")"
trap 'rm -rf -- "$TMP"' EXIT

echo "================================================================"
echo " ElfHub Switch Port — Host Verification & Stability Test Suite"
echo "================================================================"

# ------------------------------------------------------------------
# 1. Verify Artwork & Online Catalog Generators
# ------------------------------------------------------------------
echo "[1/5] Testing artwork & online catalog generators..."
mkdir -p "$TMP/gen" "$TMP/romfs"
python3 "$SW_DIR/generate_artwork.py" "$ANDROID_DIR" "$TMP/gen" "$TMP/romfs"
python3 "$HUB_DIR/generate_online_catalog.py" "$REPO_ROOT" "$TMP/gen/online_catalog.inc"

python3 - "$TMP/gen" "$TMP/romfs" <<'PYEOF'
import sys
from pathlib import Path
from PIL import Image

gen = Path(sys.argv[1])
romfs = Path(sys.argv[2])

covers = sorted((romfs / "artwork").glob("*.jpg"))
assert len(covers) == 44, f"Expected 44 covers, got {len(covers)}"
for c in covers:
    with Image.open(c) as img:
        assert img.size == (200, 156), f"{c.name}: expected 200x156, got {img.size}"

icon = gen / "elfhub-icon.jpg"
assert icon.is_file(), "Missing elfhub-icon.jpg"
with Image.open(icon) as img:
    assert img.size == (256, 256), f"elfhub-icon.jpg: expected 256x256, got {img.size}"

art_inc = (gen / "artwork_index.inc").read_text(encoding="utf-8")
assert len(art_inc.strip().splitlines()) >= 100, "artwork_index.inc unexpectedly small"

cat_inc = (gen / "online_catalog.inc").read_text(encoding="utf-8")
assert "elf_catalog_items[]" in cat_inc
assert "online_games[]" in cat_inc
assert "online_slug_aliases[]" in cat_inc
assert cat_inc.count('{"id":') == 0  # must be C initializers, not JSON
cat_block = cat_inc.split("elf_catalog_items[]", 1)[1].split("};", 1)[0]
cat_rows = [ln for ln in cat_block.splitlines() if "HUB_AI5WIN" in ln or "HUB_AI6WIN" in ln]
assert len(cat_rows) == 44, f"Expected 44 catalog rows, got {len(cat_rows)}"
onl_block = cat_inc.split("online_games[]", 1)[1].split("};", 1)[0]
onl_rows = [ln for ln in onl_block.splitlines() if "HUB_AI5WIN" in ln or "HUB_AI6WIN" in ln]
assert len(onl_rows) == 41, f"Expected 41 online rows, got {len(onl_rows)}"
print(f"  OK: 44/44 covers (200x156), 256x256 NRO icon, 44 catalog + 41 online entries verified.")
PYEOF

# ------------------------------------------------------------------
# 2. Static Switch Stability Invariants Check
# ------------------------------------------------------------------
echo "[2/5] Checking mandatory Nintendo Switch stability invariants..."
if grep -rn "__libnx_exception_stack" "$SW_DIR" --exclude="test-switch-hub.sh"; then
    echo "FAIL: Found misspelled __libnx_exception_stack!" >&2
    exit 1
fi
grep -q "__nx_exception_stack\[0x10000\]" "$SW_DIR/switch_crash.c"
grep -q "__nx_exception_stack_size = sizeof(__nx_exception_stack)" "$SW_DIR/switch_crash.c"
grep -q "fsdevGetDeviceFileSystem(\"sdmc\")" "$SW_DIR/switch_crash.c"
grep -q "svcOutputDebugString" "$SW_DIR/switch_crash.c"
grep -q "AppletType_Application" "$SW_DIR/switch_crash.c"
grep -q "AppletHookType_OnFocusState" "$HUB_DIR/controller_runtime.c"
grep -q "AppletHookType_OnResume" "$HUB_DIR/controller_runtime.c"
grep -q "AppletHookType_OnExitRequest" "$HUB_DIR/controller_runtime.c"
grep -q "AppletFocusState_Background" "$HUB_DIR/controller_runtime.c"
grep -q "envSetNextLoad" "$SW_DIR/launcher.c"
grep -q "elfhub_switch_runtime_fini" "$SW_DIR/launcher.c"
grep -q "SDL_WasInit" "$SW_DIR/launcher.c"
grep -q "romfsExit" "$SW_DIR/launcher.c"
if grep -rn "pthread_detach" "$SW_DIR" --exclude="test-switch-hub.sh"; then
    echo "FAIL: Found detached worker thread (pthread_detach)!" >&2
    exit 1
fi
grep -q "elfhub_switch_runtime_overlay_dirty" "$HUB_DIR/controller_runtime.c"
grep -q "hub_thread_create" "$HUB_DIR/platform_switch.c"
grep -q "devkitpro/devkita64:20260219@sha256:1fc388c3a0d34bd2045a6dadcb1020e069d5f876a187fd705de14b4440c00282" "$SW_DIR/build.sh"
echo "  OK: All Switch stability invariants verified."

# ------------------------------------------------------------------
# 3. Compile & Run Pure-C Host Unit Test Harness
# ------------------------------------------------------------------
echo "[3/5] Compiling and executing pure-C Hub unit tests (-std=c11 -Wall -Wextra -Werror)..."

# Create synthetic ZIP + ISO test fixtures via Python
python3 - "$TMP" <<'PYEOF'
import struct, sys, zipfile
from pathlib import Path

tmp = Path(sys.argv[1])

# 1) Synthetic AI6WIN ZIP archive
zpath = tmp / "sample_ai6.zip"
with zipfile.ZipFile(zpath, "w", compression=zipfile.ZIP_DEFLATED) as zf:
    zf.writestr("SampleAI6/ai6win.ini", "[Game]\nTitle=SampleAI6\n")
    zf.writestr("SampleAI6/data.arc", b"\x01\x00\x00\x00" + b"test.mes\x00" + b"\x00" * 24 + b"\x04\x00\x00\x00\x30\x00\x00\x00" + b"DATA")

# 1b) Synthetic CN patch ZIP archive
pzip = tmp / "cn_patch.zip"
with zipfile.ZipFile(pzip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
    zf.writestr("script.mes", b"ZH_PATCHED")

# 1c) Synthetic DOS/Windows ZIP (external_attr == 0 => libarchive ftype == 0) + tar with symlink/hardlink
dos_zip = tmp / "dos_ftype0.zip"
with zipfile.ZipFile(dos_zip, "w", compression=zipfile.ZIP_DEFLATED) as zf:
    di = zipfile.ZipInfo("DOSDIR/")
    di.create_system = 0
    di.external_attr = 0
    zf.writestr(di, b"")
    fi = zipfile.ZipInfo("DOSDIR/hello.txt")
    fi.create_system = 0
    fi.external_attr = 0
    zf.writestr(fi, b"DOS_OK")

import tarfile, io
link_tar = tmp / "links_test.tar"
with tarfile.open(link_tar, "w") as tf:
    reg = tarfile.TarInfo("good.txt")
    reg_bytes = b"GOOD"
    reg.size = len(reg_bytes)
    tf.addfile(reg, io.BytesIO(reg_bytes))
    sym = tarfile.TarInfo("evil_sym.txt")
    sym.type = tarfile.SYMTYPE
    sym.linkname = "/etc/passwd"
    tf.addfile(sym)
    hl = tarfile.TarInfo("evil_hard.txt")
    hl.type = tarfile.LNKTYPE
    hl.linkname = "good.txt"
    tf.addfile(hl)

# 2) Minimal valid ISO-9660 image containing an AI5WIN game (AI5WIN.EXE + MES.ARC)
iso_path = tmp / "sample_ai5.iso"
SECTOR = 2048
img = bytearray(SECTOR * 22)

def both16(v):
    return struct.pack("<H", v) + struct.pack(">H", v)

def both32(v):
    return struct.pack("<I", v) + struct.pack(">I", v)

def dir_rec(name_bytes, lba, size, is_dir):
    rec_len = 33 + len(name_bytes)
    if rec_len % 2:
        rec_len += 1
    rec = bytearray(rec_len)
    rec[0] = rec_len
    rec[2:10] = both32(lba)
    rec[10:18] = both32(size)
    rec[25] = 0x02 if is_dir else 0x00
    rec[28:32] = both16(1)
    rec[32] = len(name_bytes)
    rec[33:33 + len(name_bytes)] = name_bytes
    return bytes(rec)

# Root directory at sector 18
exe_data = b"MZ" + b"\x00" * 62
mes_data = b"AI5_MES_STUB_DATA"
img[19 * SECTOR : 19 * SECTOR + len(exe_data)] = exe_data
img[20 * SECTOR : 20 * SECTOR + len(mes_data)] = mes_data

root_dir = (
    dir_rec(b"\x00", 18, SECTOR, True)
    + dir_rec(b"\x01", 18, SECTOR, True)
    + dir_rec(b"AI5WIN.EXE;1", 19, len(exe_data), False)
    + dir_rec(b"MES.ARC;1", 20, len(mes_data), False)
)
img[18 * SECTOR : 18 * SECTOR + len(root_dir)] = root_dir

# Primary Volume Descriptor at sector 16
pvd = bytearray(SECTOR)
pvd[0] = 1
pvd[1:6] = b"CD001"
pvd[6] = 1
pvd[40:72] = b"AI5_SAMPLE_DISC".ljust(32, b" ")
pvd[80:88] = both32(22)
pvd[128:132] = both16(SECTOR)
root_entry = dir_rec(b"\x00", 18, SECTOR, True)
pvd[156 : 156 + len(root_entry)] = root_entry
img[16 * SECTOR : 17 * SECTOR] = pvd

# Terminator at sector 17
term = bytearray(SECTOR)
term[0] = 255
term[1:6] = b"CD001"
term[6] = 1
img[17 * SECTOR : 18 * SECTOR] = term

iso_path.write_bytes(img)
PYEOF

cat > "$TMP/test_hub.c" <<'CEOF'
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "hub/controller_profile.h"
#include "hub/fs_util.h"
#include "hub/hub_json.h"
#include "hub/install_transaction.h"
#include "hub/local_import.h"
#include "hub/model.h"
#include "hub/online_manifest.h"
#include "hub/platform.h"
#include "hub/runtime_capture.h"
#include "hub/runtime_menu.h"
#include "hub/save_store.h"
#include "hub/support_files.h"
#include "hub/support_text.h"
#include "hub/update_check.h"
#include "hub/webdav_sync.h"
#include "picker_art.h"

/* Declarations from mods_install.c */
bool hub_mod_apply_archive(const char *game_dir, const char *patch_zip, char error[160]);
bool hub_mod_restore_backup(const char *game_dir, char error[160]);

static void write_bytes(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    assert(fwrite(data, 1, len, f) == len);
    assert(fclose(f) == 0);
}

static void read_text(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    size_t n = fread(out, 1, cap - 1, f);
    out[n] = '\0';
    fclose(f);
}

static bool dummy_capture_cb(void *ctx, const char *path)
{
    (void)ctx;
    write_bytes(path, "BM", 2);
    return true;
}

typedef struct {
    HubAudioMixerConfig audio;
    int action_calls;
} MockMenuCtx;

static bool mock_menu_action(void *ctx, RuntimeMenuAction action, int delta, char status[96], bool *request_exit)
{
    MockMenuCtx *m = (MockMenuCtx *)ctx;
    m->action_calls++;
    (void)request_exit;
    switch (action) {
    case RT_ACT_AUDIO_MASTER:
    case RT_ACT_AUDIO_BGM:
    case RT_ACT_AUDIO_SE:
    case RT_ACT_AUDIO_VOICE: {
        int bus = (action == RT_ACT_AUDIO_MASTER) ? HUB_AUDIO_BUS_MASTER
                : (action == RT_ACT_AUDIO_BGM)    ? HUB_AUDIO_BUS_BGM
                : (action == RT_ACT_AUDIO_SE)     ? HUB_AUDIO_BUS_SE
                : HUB_AUDIO_BUS_VOICE;
        if (delta == 0)
            m->audio.mute_mask ^= (1u << bus);
        else {
            m->audio.volume_pct[bus] += delta;
            if (m->audio.volume_pct[bus] < 0) m->audio.volume_pct[bus] = 0;
            if (m->audio.volume_pct[bus] > 100) m->audio.volume_pct[bus] = 100;
        }
        if (status) snprintf(status, 96, "bus %d = %d", bus, m->audio.volume_pct[bus]);
        return true;
    }
    case RT_ACT_AUDIO_RESET:
        hub_audio_mixer_defaults(&m->audio);
        if (status) snprintf(status, 96, "reset");
        return true;
    default:
        return true;
    }
}

int main(int argc, char **argv)
{
    assert(argc == 4);
    const char *tmp = argv[1];
    const char *romfs = argv[2];
    const char *gen = argv[3];

    char root[HUB_PATH_SIZE];
    assert(hub_join(root, sizeof(root), tmp, "elfhub_root"));
    assert(hub_mkdir_p(root));
    hub_platform_set_root_for_test(root, romfs);

    /* 1. JSON parser tests */
    {
        HubJson *j = hub_json_parse("{\"a\":123,\"b\":\"hello\\nworld\",\"c\":[true,false,null]}", 0);
        assert(hub_json_is_object(j));
        double a = 0;
        assert(hub_json_number(hub_json_get(j, "a"), &a) && a == 123.0);
        const char *b = hub_json_get_string(j, "b");
        assert(b && strcmp(b, "hello\nworld") == 0);
        const HubJson *c = hub_json_get(j, "c");
        assert(hub_json_is_array(c) && hub_json_len(c) == 3);
        assert(hub_json_is_bool(hub_json_at(c, 0)) && hub_json_bool(hub_json_at(c, 0), false) == true);
        assert(hub_json_is_bool(hub_json_at(c, 1)) && hub_json_bool(hub_json_at(c, 1), true) == false);
        assert(hub_json_type(hub_json_at(c, 2)) == HUB_JSON_NULL);
        hub_json_free(j);
    }

    /* 2. Theme + 6 palettes + settings round-trip */
    {
        for (int t = 0; t < HUB_THEME_COUNT; ++t) {
            for (int p = 0; p < HUB_PALETTE_COUNT; ++p) {
                HubThemeColors c = hub_theme_colors((HubTheme)t, (HubPalette)p);
                assert(c.bg_top != c.ink);
                assert(c.primary != c.on_primary);
            }
        }
        HubSettings s;
        hub_settings_defaults(&s);
        s.language = HUB_LANG_ZH;
        s.theme = HUB_THEME_LIGHT;
        s.palette = HUB_PALETTE_SAKURA;
        s.sort = HUB_SORT_ENGINE;
        s.default_encoding = HUB_ENCODING_CP936;
        assert(hub_settings_save(root, &s));
        HubSettings loaded;
        assert(hub_settings_load(root, &loaded));
        assert(loaded.language == HUB_LANG_ZH);
        assert(loaded.theme == HUB_THEME_LIGHT);
        assert(loaded.palette == HUB_PALETTE_SAKURA);
        assert(loaded.sort == HUB_SORT_ENGINE);
        assert(loaded.default_encoding == HUB_ENCODING_CP936);

        /* 2b. VSync, Target FPS, Filter, and Audio Mixer settings round-trip */
        s.filter = HUB_FILTER_FAVORITES;
        s.vsync_mode = HUB_VSYNC_OFF;
        s.target_fps = 30;
        s.audio.volume_pct[HUB_AUDIO_BUS_MASTER] = 85;
        s.audio.volume_pct[HUB_AUDIO_BUS_BGM] = 60;
        s.audio.volume_pct[HUB_AUDIO_BUS_SE] = 75;
        s.audio.volume_pct[HUB_AUDIO_BUS_VOICE] = 95;
        s.audio.mute_mask = (1u << HUB_AUDIO_BUS_BGM) | (1u << HUB_AUDIO_BUS_SE);
        assert(hub_settings_save(root, &s));
        assert(hub_settings_load(root, &loaded));
        assert(loaded.filter == HUB_FILTER_FAVORITES);
        assert(loaded.vsync_mode == HUB_VSYNC_OFF);
        assert(loaded.target_fps == 30);
        assert(loaded.audio.volume_pct[HUB_AUDIO_BUS_MASTER] == 85);
        assert(loaded.audio.volume_pct[HUB_AUDIO_BUS_BGM] == 60);
        assert(loaded.audio.volume_pct[HUB_AUDIO_BUS_SE] == 75);
        assert(loaded.audio.volume_pct[HUB_AUDIO_BUS_VOICE] == 95);
        assert(loaded.audio.mute_mask == ((1u << HUB_AUDIO_BUS_BGM) | (1u << HUB_AUDIO_BUS_SE)));

        /* Invalid target_fps / audio values must fail and reset to defaults */
        char spath[HUB_PATH_SIZE];
        assert(hub_join(spath, sizeof(spath), root, "settings.ini"));
        write_bytes(spath, "target_fps=144\n", 15);
        HubSettings bad_fps;
        assert(!hub_settings_load(root, &bad_fps));
        assert(bad_fps.target_fps == 0);
        assert(bad_fps.audio.volume_pct[HUB_AUDIO_BUS_MASTER] == 100);

        /* Corrupt settings must fail AND reset all fields to defaults */
        write_bytes(spath, "language=zh\npalette=notanumber\n", 31);
        HubSettings bad;
        assert(!hub_settings_load(root, &bad));
        assert(bad.language == HUB_LANG_AUTO);
        assert(bad.palette == HUB_PALETTE_INDIGO);
        assert(bad.vsync_mode == HUB_VSYNC_AUTO);
        assert(bad.filter == HUB_FILTER_ALL);
        /* Restore valid settings */
        assert(hub_settings_save(root, &s));

        /* 2c. Favorites toggle & persistence */
        HubFavorites favs = {0};
        assert(hub_favorites_load(root, &favs) && favs.count == 0);
        assert(hub_favorites_toggle(root, &favs, "ai6win:TestAI6"));
        assert(hub_favorites_contains(&favs, "ai6win:TestAI6"));
        assert(hub_favorites_toggle(root, &favs, "ai5win:TestAI5"));
        assert(favs.count == 2);
        HubFavorites favs2 = {0};
        assert(hub_favorites_load(root, &favs2));
        assert(favs2.count == 2);
        assert(hub_favorites_contains(&favs2, "ai6win:TestAI6"));
        assert(hub_favorites_contains(&favs2, "ai5win:TestAI5"));
        assert(hub_favorites_toggle(root, &favs2, "ai6win:TestAI6"));
        assert(!hub_favorites_contains(&favs2, "ai6win:TestAI6"));
        assert(favs2.count == 1);
        hub_favorites_free(&favs);
        hub_favorites_free(&favs2);
    }

    /* 3. Engine detection (AI5WIN vs AI6WIN) + per-game prefs */
    {
        char g_ai6[HUB_PATH_SIZE], g_ai5[HUB_PATH_SIZE], g_empty[HUB_PATH_SIZE], f[HUB_PATH_SIZE];
        assert(hub_join(g_ai6, sizeof(g_ai6), root, "ai6win/games/TestAI6"));
        assert(hub_join(g_ai5, sizeof(g_ai5), root, "ai5win/games/TestAI5"));
        assert(hub_join(g_empty, sizeof(g_empty), tmp, "empty_dir"));
        assert(hub_mkdir_p(g_ai6) && hub_mkdir_p(g_ai5) && hub_mkdir_p(g_empty));

        HubEngine det = HUB_AI5WIN;
        assert(hub_join(f, sizeof(f), g_ai6, "ai6win.ini"));
        write_bytes(f, "[AI6]\n", 6);
        assert(hub_detect_elf_engine(g_ai6, &det) && det == HUB_AI6WIN);
        assert(hub_validate_engine_dir(g_ai6, HUB_AI6WIN, NULL, 0));
        assert(!hub_validate_engine_dir(g_ai6, HUB_AI5WIN, NULL, 0));

        assert(hub_join(f, sizeof(f), g_ai5, "AI5WIN.EXE"));
        write_bytes(f, "MZ", 2);
        assert(hub_detect_elf_engine(g_ai5, &det) && det == HUB_AI5WIN);
        assert(hub_validate_engine_dir(g_ai5, HUB_AI5WIN, NULL, 0));
        assert(!hub_validate_engine_dir(g_ai5, HUB_AI6WIN, NULL, 0));

        assert(!hub_detect_elf_engine(g_empty, &det));

        /* UTF-16LE AI6 INI detection */
        char g_u16[HUB_PATH_SIZE];
        assert(hub_join(g_u16, sizeof(g_u16), tmp, "utf16_ai6"));
        assert(hub_mkdir_p(g_u16));
        const char *u16_src = "[Script]\r\nStartUp=START.MES\r\n";
        unsigned char u16_buf[2 + 64];
        u16_buf[0] = 0xFF; u16_buf[1] = 0xFE;
        size_t u16_n = strlen(u16_src);
        for (size_t i = 0; i < u16_n; ++i) {
            u16_buf[2 + i * 2] = (unsigned char)u16_src[i];
            u16_buf[2 + i * 2 + 1] = 0;
        }
        assert(hub_join(f, sizeof(f), g_u16, "custom.ini"));
        write_bytes(f, u16_buf, 2 + u16_n * 2);
        assert(hub_detect_elf_engine(g_u16, &det) && det == HUB_AI6WIN);

        /* rapidfire.arc exclusion (music.arc + effect.arc + rapidfire.arc must NOT match AI6) */
        char g_rf[HUB_PATH_SIZE];
        assert(hub_join(g_rf, sizeof(g_rf), tmp, "rf_game"));
        assert(hub_mkdir_p(g_rf));
        assert(hub_join(f, sizeof(f), g_rf, "music.arc")); write_bytes(f, "NOPE", 4);
        assert(hub_join(f, sizeof(f), g_rf, "effect.arc")); write_bytes(f, "NOPE", 4);
        assert(hub_join(f, sizeof(f), g_rf, "rapidfire.arc")); write_bytes(f, "NOPE", 4);
        assert(!hub_detect_elf_engine(g_rf, &det));

        /* AI5 game ID heuristics: ai5eng.ini, shuusaku, kakyuusei, refrain_blue, datsuijan3 */
        char g_h[HUB_PATH_SIZE], id_buf[64];
        assert(hub_join(g_h, sizeof(g_h), tmp, "h_yuno_eng")); assert(hub_mkdir_p(g_h));
        assert(hub_join(f, sizeof(f), g_h, "ai5eng.ini")); write_bytes(f, "[CONFIG]\n", 9);
        assert(hub_detect_ai5_game_id(g_h, "random_name", id_buf) && strcmp(id_buf, "yuno-eng") == 0);

        assert(hub_join(g_h, sizeof(g_h), tmp, "h_kakyu")); assert(hub_mkdir_p(g_h));
        assert(hub_join(f, sizeof(f), g_h, "event.arc")); write_bytes(f, "X", 1);
        assert(hub_join(f, sizeof(f), g_h, "every.arc")); write_bytes(f, "X", 1);
        assert(hub_detect_ai5_game_id(g_h, "random_name", id_buf) && strcmp(id_buf, "kakyuusei") == 0);

        assert(hub_join(g_h, sizeof(g_h), tmp, "h_refrain")); assert(hub_mkdir_p(g_h));
        assert(hub_join(f, sizeof(f), g_h, "voicemen.arc")); write_bytes(f, "X", 1);
        assert(hub_detect_ai5_game_id(g_h, "random_name", id_buf) && strcmp(id_buf, "refrain_blue") == 0);

        assert(hub_join(g_h, sizeof(g_h), tmp, "h_datsui3")); assert(hub_mkdir_p(g_h));
        assert(hub_join(f, sizeof(f), g_h, "savedatsui3")); assert(hub_mkdir_p(f));
        assert(hub_detect_ai5_game_id(g_h, "random_name", id_buf) && strcmp(id_buf, "datsuijan3") == 0);

        /* Binary AI5 fixed-entry .arc detection (32-byte name + 8-byte meta) */
        char g_arc5[HUB_PATH_SIZE];
        assert(hub_join(g_arc5, sizeof(g_arc5), tmp, "bin_ai5"));
        assert(hub_mkdir_p(g_arc5));
        unsigned char arc5[4 + 32 + 8 + 16];
        memset(arc5, 0, sizeof(arc5));
        arc5[0] = 1;
        memcpy(arc5 + 4, "START.MES", 9);
        arc5[36] = 16;
        arc5[40] = 44;
        assert(hub_join(f, sizeof(f), g_arc5, "mes.arc"));
        write_bytes(f, arc5, sizeof(arc5));
        assert(hub_detect_elf_engine(g_arc5, &det) && det == HUB_AI5WIN);

        /* Binary AI6 fixed-entry .arc detection (260-byte name + 12-byte meta) */
        char g_arc6[HUB_PATH_SIZE];
        assert(hub_join(g_arc6, sizeof(g_arc6), tmp, "bin_ai6"));
        assert(hub_mkdir_p(g_arc6));
        unsigned char arc6[4 + 272 + 16];
        memset(arc6, 0, sizeof(arc6));
        arc6[0] = 1;
        memcpy(arc6 + 4, "START.MES", 9);
        arc6[4 + 260] = 16;  /* packed = 16 */
        arc6[4 + 264] = 16;  /* unpacked = 16 */
        arc6[4 + 268] = (unsigned char)(276 & 0xFF); /* offset = 276 (0x114) */
        arc6[4 + 269] = (unsigned char)((276 >> 8) & 0xFF);
        assert(hub_join(f, sizeof(f), g_arc6, "mes.arc"));
        write_bytes(f, arc6, sizeof(arc6));
        assert(hub_detect_elf_engine(g_arc6, &det) && det == HUB_AI6WIN);

        /* Per-game encoding, speed, AI5 edition */
        assert(hub_game_encoding_set(g_ai6, HUB_ENCODING_CP936));
        assert(hub_game_encoding_get(g_ai6) == HUB_ENCODING_CP936);
        assert(hub_game_speed_set(g_ai6, 3));
        assert(hub_game_speed_get(g_ai6) == 3);
        assert(hub_game_ai5_edition_set(g_ai5, "doukyuusei"));
        char ed[64];
        assert(hub_game_ai5_edition_get(g_ai5, ed) && strcmp(ed, "doukyuusei") == 0);
    }

    /* 4. 44-game catalog verification */
    {
        assert(hub_catalog_count() == 44);
        const ElfCatalogItem *it = hub_catalog_find("doukyuusei");
        assert(it != NULL && it->engine == HUB_AI5WIN);
        assert(hub_catalog_at(0) != NULL);
        const ElfCatalogItem *matched = hub_catalog_match_name("同级生");
        assert(matched != NULL && strcmp(matched->id, "doukyuusei") == 0);
        /* Verify 147-byte gatenkei titleJa is NOT truncated */
        const char *gatenkei_ja =
            "ボクの彼女はガテン系/彼女がした事、僕がされた事/巨乳妻完全捕獲計画/ボクの妻がアイツに寝取られました。";
        const ElfCatalogItem *gat = hub_catalog_match_name(gatenkei_ja);
        assert(gat != NULL && strcmp(gat->id, "gatenkei") == 0);
        uint16_t *gat_art = picker_art_catalog(gatenkei_ja, 200, 156);
        assert(gat_art != NULL);
        free(gat_art);

        /* Dynamic NRO directory resolution from argv[0] */
        hub_set_nro_dir_from_argv0("sdmc:/switch/ElfHub/ElfHub.nro");
        char nro_p[HUB_PATH_SIZE];
        assert(strcmp(hub_nro_dir(), "sdmc:/switch/ElfHub") == 0);
        assert(hub_nro_path(nro_p, "ai6win.nro") && strcmp(nro_p, "sdmc:/switch/ElfHub/ai6win.nro") == 0);
    }

    /* 5. Library scan & handoff round-trip */
    {
        HubLibrary lib = {0};
        assert(hub_library_scan(&lib, root));
        assert(lib.count == 2);
        HubHandoff req = {.game = lib.games[0], .error = ""};
        assert(hub_handoff_write(root, false, &req));
        HubHandoff got = {0};
        assert(hub_handoff_take(root, false, &got));
        assert(strcmp(got.game.name, req.game.name) == 0);
        assert(got.game.engine == req.game.engine);
        assert(!hub_handoff_take(root, false, &got));

        /* Return handoff with error message */
        HubHandoff ret = {.game = lib.games[1]};
        snprintf(ret.error, sizeof(ret.error), "Simulated launch failure");
        assert(hub_handoff_write(root, true, &ret));
        HubHandoff ret_got = {0};
        assert(hub_handoff_take(root, true, &ret_got));
        assert(strcmp(ret_got.error, "Simulated launch failure") == 0);
        hub_library_free(&lib);
    }

    /* 6. Local import: ZIP (AI6WIN) + ISO-9660 (AI5WIN) + interrupted install recovery */
    {
        char zip_src[HUB_PATH_SIZE], iso_src[HUB_PATH_SIZE];
        assert(hub_join(zip_src, sizeof(zip_src), tmp, "sample_ai6.zip"));
        assert(hub_join(iso_src, sizeof(iso_src), tmp, "sample_ai5.iso"));
        assert(local_import_classify(zip_src) == IMPORT_KIND_ARCHIVE);
        assert(local_import_classify(iso_src) == IMPORT_KIND_ISO);

        ImportResult res = {0};
        assert(local_import_install(root, zip_src, NULL, &res));
        assert(res.game.engine == HUB_AI6WIN);
        assert(strcmp(res.game.name, "sample_ai6") == 0);

        ImportResult res_iso = {0};
        assert(local_import_install(root, iso_src, NULL, &res_iso));
        assert(res_iso.game.engine == HUB_AI5WIN);

        /* Simulate interrupted staging transaction + orphaned .import-work and recover */
        char imp_work[HUB_PATH_SIZE];
        assert(hub_join(imp_work, sizeof(imp_work), root, ".import-work"));
        assert(hub_mkdir_p(imp_work));
        HubInstallTx tx = {0};
        assert(hub_install_begin(&tx, root, HUB_AI6WIN, "AbortedGame"));
        assert(hub_install_recover(root));
        struct stat iw_st;
        assert(stat(imp_work, &iw_st) != 0);

        /* FAT32 illegal character & trailing dot/space checks */
        assert(!hub_install_relative_path("bad:name.mes"));
        assert(!hub_install_relative_path("dir/bad*.arc"));
        assert(!hub_install_relative_path("trailing_dot."));
        assert(!hub_install_relative_path("trailing_space "));
        assert(hub_install_relative_path("valid_dir/script.mes"));
    }

    /* 7. Save store: backup, restore, export, import */
    {
        HubLibrary lib = {0};
        assert(hub_library_scan(&lib, root));
        assert(lib.count >= 1);
        const HubGame *g = &lib.games[0];
        char save_dir[HUB_PATH_SIZE], sf[HUB_PATH_SIZE];
        assert(hub_game_save_path(root, g, save_dir));
        assert(hub_mkdir_p(save_dir));
        assert(hub_join(sf, sizeof(sf), save_dir, "slot01.sav"));
        write_bytes(sf, "SAVE_V1", 7);

        char bname[128] = {0};
        assert(save_store_backup_create(root, g, bname));
        SaveBackupList blist = {0};
        assert(save_store_backup_list(root, g, &blist));
        assert(blist.count == 1);

        /* Mutate save, then restore backup */
        write_bytes(sf, "SAVE_V2_MODIFIED", 16);
        assert(save_store_backup_restore(root, g, blist.items[0].name));
        char buf[64] = {0};
        read_text(sf, buf, sizeof(buf));
        assert(strcmp(buf, "SAVE_V1") == 0);

        /* Export & re-import directory */
        char exp_root[HUB_PATH_SIZE], exp_out[HUB_PATH_SIZE];
        assert(hub_join(exp_root, sizeof(exp_root), tmp, "save_export"));
        assert(save_store_export_dir(root, g, exp_root, exp_out));
        write_bytes(sf, "CORRUPTED", 9);
        assert(save_store_import_dir(root, g, exp_out));
        read_text(sf, buf, sizeof(buf));
        assert(strcmp(buf, "SAVE_V1") == 0);

        /* Cross-platform Save ZIP export, discovery & re-import */
        char sub_dir[HUB_PATH_SIZE], sub_sf[HUB_PATH_SIZE], hidden_f[HUB_PATH_SIZE];
        assert(hub_join(sub_dir, sizeof(sub_dir), save_dir, "nested"));
        assert(hub_mkdir_p(sub_dir));
        assert(hub_join(sub_sf, sizeof(sub_sf), sub_dir, "flag.dat"));
        write_bytes(sub_sf, "FLAG_OK", 7);
        assert(hub_join(hidden_f, sizeof(hidden_f), save_dir, ".webdav_sync_state.json"));
        write_bytes(hidden_f, "{}", 2);

        char zip_out[HUB_PATH_SIZE] = {0}, found_zip[HUB_PATH_SIZE] = {0};
        assert(save_store_export_zip(root, g, exp_root, zip_out));
        assert(strstr(zip_out, ".zip") != NULL);
        assert(save_store_find_import_zip(exp_root, g, found_zip));
        assert(strcmp(found_zip, zip_out) == 0);

        /* Mutate saves and re-import from ZIP (verifying safety backup + full restore) */
        write_bytes(sf, "OVERWRITTEN", 11);
        write_bytes(sub_sf, "BAD", 3);
        assert(save_store_import_zip(root, g, zip_out));
        read_text(sf, buf, sizeof(buf));
        assert(strcmp(buf, "SAVE_V1") == 0);
        read_text(sub_sf, buf, sizeof(buf));
        assert(strcmp(buf, "FLAG_OK") == 0);

        /* Backup deletion */
        SaveBackupList blist2 = {0};
        assert(save_store_backup_list(root, g, &blist2));
        assert(blist2.count >= 2);
        size_t before_del = blist2.count;
        assert(save_store_backup_delete(root, g, blist2.items[0].name));
        save_store_backup_list_free(&blist2);
        assert(save_store_backup_list(root, g, &blist2));
        assert(blist2.count == before_del - 1);
        save_store_backup_list_free(&blist2);

        save_store_backup_list_free(&blist);
        hub_library_free(&lib);
    }

    /* 8. CN Mods apply + .elfhub_backup restore */
    {
        HubLibrary lib = {0};
        assert(hub_library_scan(&lib, root));
        const HubGame *g = &lib.games[0];
        char game_dir[HUB_PATH_SIZE], orig[HUB_PATH_SIZE], pzip[HUB_PATH_SIZE];
        assert(hub_game_path(root, g, game_dir));
        assert(hub_join(orig, sizeof(orig), game_dir, "script.mes"));
        write_bytes(orig, "JP_ORIG", 7);
        assert(hub_join(pzip, sizeof(pzip), tmp, "cn_patch.zip"));

        char err[160] = {0};
        assert(hub_mod_apply_archive(game_dir, pzip, err));
        assert(hub_dir_has_cn_backup(game_dir));
        char buf[32] = {0};
        read_text(orig, buf, sizeof(buf));
        assert(strcmp(buf, "ZH_PATCHED") == 0);

        assert(hub_mod_restore_backup(game_dir, err));
        assert(!hub_dir_has_cn_backup(game_dir));
        read_text(orig, buf, sizeof(buf));
        assert(strcmp(buf, "JP_ORIG") == 0);
        hub_library_free(&lib);
    }

    /* 9. Controller profile save/load/remap */
    {
        ControllerProfile p;
        controller_profile_defaults(&p);
        p.deadzone_pct = 22;
        p.sensitivity_pct = 140;
        p.binding[CP_X] = CP_R;
        assert(controller_profile_save(root, NULL, &p));
        ControllerProfile q;
        assert(controller_profile_load(root, NULL, &q) == CP_GLOBAL);
        assert(q.deadzone_pct == 22);
        assert(q.sensitivity_pct == 140);
        assert(q.binding[CP_X] == CP_R);
    }

    /* 10. Online manifest + HTTP header parsers */
    {
        const char *mjson =
            "{\"baseName\":\"doukyuusei\",\"gameName\":\"同级生\",\"files\":["
            "{\"path\":\"game.zip\",\"key\":\"doukyuusei/game.zip\","
            "\"size\":1024,\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"extract\":true},"
            "{\"path\":\"cn_patch.zip\",\"key\":\"doukyuusei/cn_patch.zip\","
            "\"size\":256,\"sha256\":\"fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210\",\"extract\":true}"
            "]}";
        OnlineManifest m;
        assert(online_manifest_parse(mjson, &m));
        assert(strcmp(m.folder, "doukyuusei") == 0);
        assert(strcmp(m.game_name, "同级生") == 0);
        assert(m.count == 2);
        /* Sorted alphabetically by path: cn_patch.zip then game.zip */
        assert(online_is_cn_patch_entry(&m.files[0]));
        assert(!online_is_cn_patch_entry(&m.files[1]));
        online_manifest_free(&m);

        assert(online_content_range("bytes 100-199/200", 100, 200));
        assert(!online_content_range("bytes 50-199/200", 100, 200));
        assert(online_strong_etag("\"abc123\""));
        assert(!online_strong_etag("W/\"abc123\""));
        assert(online_resume_matches("bytes 100-199/200", "\"abc123\"", "\"abc123\"", 100, 200));
        assert(!online_resume_matches("bytes 100-199/200", "\"def456\"", "\"abc123\"", 100, 200));
    }

    /* 11. Update check (default-enabled, GitHub release, mirror, SHA256SUMS.txt, semver, NRO0) */
    {
        /* Default must be opt-out true using update-check-disabled-v1 */
        assert(hub_update_enabled(root));
        assert(hub_update_set_enabled(root, false));
        assert(!hub_update_enabled(root));
        char dis_flag[HUB_PATH_SIZE];
        struct stat dis_st;
        assert(hub_join(dis_flag, sizeof(dis_flag), root, "update-check-disabled-v1"));
        assert(stat(dis_flag, &dis_st) == 0);
        assert(hub_update_set_enabled(root, true));
        assert(hub_update_enabled(root));
        assert(stat(dis_flag, &dis_st) != 0);

        assert(hub_update_compare_semver("1.1.25", "1.1.26") < 0);
        assert(hub_update_compare_semver("v1.1.25", "1.1.25") == 0);
        assert(hub_update_version_is_newer("1.1.25", "1.2.0"));
        assert(!hub_update_version_is_newer("1.1.25", "1.1.24"));
        assert(hub_update_valid_commit("a1b2c3d4e5f6"));
        assert(!hub_update_valid_commit("NOT_HEX"));

        const char *gh =
            "{\"tag_name\":\"v1.1.28\",\"body\":\"- Added audio mixer\\n- ZIP saves\","
            "\"html_url\":\"https://github.com/TomorrowX6/ElfHub/releases/tag/v1.1.28\","
            "\"target_commitish\":\"0123456789abcdef0123456789abcdef01234567\","
            "\"assets\":["
            "{\"name\":\"SHA256SUMS.txt\",\"size\":256,"
            "\"browser_download_url\":\"https://github.com/TomorrowX6/ElfHub/releases/download/v1.1.28/SHA256SUMS.txt\"},"
            "{\"name\":\"ElfHub-v1.1.28-switch.zip\",\"size\":12345678,"
            "\"browser_download_url\":\"https://github.com/TomorrowX6/ElfHub/releases/download/v1.1.28/ElfHub-v1.1.28-switch.zip\"}"
            "]}";
        HubUpdateRelease rel;
        assert(hub_update_parse_github_release(gh, &rel));
        assert(strcmp(rel.version, "1.1.28") == 0);
        assert(rel.has_asset && strcmp(rel.asset_name, "ElfHub-v1.1.28-switch.zip") == 0);
        assert(strstr(rel.checksums_url, "SHA256SUMS.txt") != NULL);
        assert(strstr(rel.notes, "audio mixer") != NULL);

        /* SHA256SUMS.txt parsing (standard, binary '*' prefix, path prefix, case-insensitive) */
        const char *sums =
            "# checksums\n"
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa  ElfHub-v1.1.28-arm64-v8a.apk\n"
            "0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef *dist/ElfHub-v1.1.28-switch.zip\n";
        char parsed_sha[65] = {0};
        assert(hub_update_parse_sha256sums(sums, rel.asset_name, parsed_sha));
        assert(strcmp(parsed_sha, "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef") == 0);
        assert(!hub_update_parse_sha256sums(sums, "NonExistent.zip", parsed_sha));

        /* switch/latest.json with standard fields + GitHub-style tag_name fallback */
        const char *mir =
            "{\"tag\":\"v1.1.28\",\"version\":\"1.1.28\","
            "\"download_url\":\"https://elf.000.moe/store/files/switch/ElfHub-v1.1.28-switch.zip\","
            "\"sha256\":\"fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210\","
            "\"size\":9999,\"notes\":\"Mirror release notes\"}";
        assert(hub_update_parse_switch_mirror(mir, &rel));
        assert(strcmp(rel.tag, "v1.1.28") == 0);
        assert(strcmp(rel.version, "1.1.28") == 0 && rel.has_asset);
        assert(strcmp(rel.asset_name, "ElfHub-v1.1.28-switch.zip") == 0);
        assert(strcmp(rel.sha256, "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210") == 0);
        assert(strcmp(rel.notes, "Mirror release notes") == 0);

        const char *mir_gh_tag =
            "{\"tag_name\":\"v1.1.29\",\"download_url\":\"https://elf.000.moe/store/files/switch/ElfHub-Switch.zip\",\"size\":8888}";
        assert(hub_update_parse_switch_mirror(mir_gh_tag, &rel));
        assert(strcmp(rel.tag, "v1.1.29") == 0 && strcmp(rel.version, "1.1.29") == 0 && rel.has_asset);

        uint8_t good_nro[0x20] = {0};
        memcpy(good_nro + 0x10, "NRO0", 4);
        assert(hub_update_valid_nro_header(good_nro, sizeof(good_nro)));
        uint8_t bad_nro[0x20] = {0};
        memcpy(bad_nro + 0x10, "BAD!", 4);
        assert(!hub_update_valid_nro_header(bad_nro, sizeof(bad_nro)));
        assert(!hub_update_valid_nro_header(good_nro, 12));

        char nro_path[HUB_PATH_SIZE];
        assert(hub_join(nro_path, sizeof(nro_path), tmp, "fake.nro"));
        write_bytes(nro_path, good_nro, sizeof(good_nro));
        assert(hub_update_verify_nro_file(nro_path));
    }

    /* 12. Runtime screenshot naming + support logs + SHA-256 + picker artwork */
    {
        char ss_dir[HUB_PATH_SIZE], ss_name[128] = {0}, ss_name2[128] = {0};
        assert(hub_join(ss_dir, sizeof(ss_dir), tmp, "shots"));
        assert(switch_capture_write(ss_dir, "bmp", (time_t)1735689600, dummy_capture_cb, NULL, ss_name, sizeof(ss_name)));
        assert(strstr(ss_name, ".bmp") != NULL);
        assert(switch_capture_write(ss_dir, "bmp", (time_t)1735689600, dummy_capture_cb, NULL, ss_name2, sizeof(ss_name2)));
        assert(strcmp(ss_name, ss_name2) != 0);

        hub_support_record_error(root, NULL, "Unit test error line");
        HubStorageSummary sum;
        assert(hub_support_storage_scan(root, &sum));
        assert(sum.total_bytes > 0);
        HubTextDoc doc = {0};
        char err_log[HUB_PATH_SIZE];
        assert(hub_join(err_log, sizeof(err_log), root, "errors.log"));
        assert(hub_text_doc_load_file(err_log, 4096, &doc) && doc.count >= 1);
        hub_text_doc_free(&doc);

        /* SHA-256("abc") NIST vector */
        HubSha256 sha;
        uint8_t digest[32];
        hub_sha256_init(&sha);
        hub_sha256_update(&sha, "abc", 3);
        hub_sha256_final(&sha, digest);
        char hex[65];
        for (int i = 0; i < 32; ++i)
            snprintf(hex + i * 2, 3, "%02x", digest[i]);
        assert(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);

        /* Decode real generated JPEG icon & bundled catalog cover */
        char icon_jpg[HUB_PATH_SIZE];
        assert(hub_join(icon_jpg, sizeof(icon_jpg), gen, "elfhub-icon.jpg"));
        uint16_t *rgb = picker_art_load(icon_jpg, 64, 64);
        assert(rgb != NULL);
        free(rgb);
        uint16_t *cov = picker_art_catalog("同级生", 200, 156);
        assert(cov != NULL);
        free(cov);
    }

    /* 13. Regression tests for F-02 (WebDAV XML entities + percent-unescaped self-dir match) */
    {
        const char *xml =
            "<D:response>"
            "<D:href>/ElfHub-Saves/ai6win/A%20&amp;%20B&apos;s%20(JP)%20&quot;1&quot;&lt;&gt;/</D:href>"
            "<D:getlastmodified>Wed, 18 Dec 2026 03:00:00 GMT</D:getlastmodified>"
            "</D:response>";
        char href[512];
        assert(hub_webdav_extract_xml_text(xml, xml + strlen(xml), "href", href, sizeof(href)));
        assert(strcmp(href, "/ElfHub-Saves/ai6win/A%20&%20B's%20(JP)%20\"1\"<>/") == 0);

        /* Numeric entity &#39; decoding */
        const char *xml_num = "<href>/dav/foo&#39;bar&#x26;baz/</href>";
        assert(hub_webdav_extract_xml_text(xml_num, xml_num + strlen(xml_num), "href", href, sizeof(href)));
        assert(strcmp(href, "/dav/foo'bar&baz/") == 0);

        /* Percent-encoded remote_url vs unescaped/lowercase/trailing-slash href */
        assert(hub_webdav_href_is_self(
            "https://dav.example.com/ElfHub-Saves/ai6win/My%20Game%20%28JP%29",
            "/ElfHub-Saves/ai6win/My%20Game%20(JP)/"));
        assert(hub_webdav_href_is_self(
            "https://dav.example.com/ElfHub-Saves/ai6win/A%20%26%20B%27s",
            "/ElfHub-Saves/ai6win/A%20&%20B's/"));
        assert(hub_webdav_href_is_self(
            "https://dav.example.com/ElfHub-Saves/ai6win/%E5%AA%9A%E8%82%89",
            "https://dav.example.com/ElfHub-Saves/ai6win/%e5%aa%9a%e8%82%89/"));
        assert(hub_webdav_href_is_self(
            "https://dav.example.com/ElfHub-Saves/ai6win/%E5%AA%9A%E8%82%89",
            "/ElfHub-Saves/ai6win/媚肉/"));
        /* Child path must NOT match self */
        assert(!hub_webdav_href_is_self(
            "https://dav.example.com/ElfHub-Saves/ai6win/My%20Game%20%28JP%29",
            "/ElfHub-Saves/ai6win/My%20Game%20(JP)/slot01.sav"));
        assert(!hub_webdav_href_is_self(
            "https://dav.example.com/ElfHub-Saves/ai6win/My%20Game%20%28JP%29",
            "/ElfHub-Saves/ai6win/My%20Game%20(JP)/sub/"));
    }

    /* 14. Regression tests for F-08 (import_zip hex-escape overflow rejection, ftype==0 DOS ZIP, symlink/hardlink rejection) */
    {
        char out[HUB_PATH_SIZE];
        /* Short non-UTF-8 Shift-JIS bytes must hex-escape cleanly */
        const char short_sjis[] = {(char)0x82, (char)0xA0, '.', 'm', 'e', 's', '\0'};
        assert(import_sanitize_archive_path(short_sjis, out));
        assert(strcmp(out, "_82_A0.mes") == 0);

        /* Oversized non-UTF-8 bytes (200 bytes * 3 = 600 > 511) must be rejected, not silently truncated */
        char long_sjis[210];
        memset(long_sjis, 0x82, 200);
        memcpy(long_sjis + 200, ".mes", 5);
        assert(!import_sanitize_archive_path(long_sjis, out));

        /* DOS ZIP (ftype == 0) must extract both directory and regular file */
        char dos_zip[HUB_PATH_SIZE], dos_dst[HUB_PATH_SIZE], dos_file[HUB_PATH_SIZE];
        assert(hub_join(dos_zip, sizeof(dos_zip), tmp, "dos_ftype0.zip"));
        assert(hub_join(dos_dst, sizeof(dos_dst), tmp, "dos_out"));
        assert(import_archive_extract(dos_zip, dos_dst, NULL));
        assert(hub_join(dos_file, sizeof(dos_file), dos_dst, "DOSDIR/hello.txt"));
        char dos_buf[32] = {0};
        read_text(dos_file, dos_buf, sizeof(dos_buf));
        assert(strcmp(dos_buf, "DOS_OK") == 0);

        /* Symlinks and hardlinks must be skipped while regular files still extract */
        char link_tar[HUB_PATH_SIZE], link_dst[HUB_PATH_SIZE], p[HUB_PATH_SIZE];
        struct stat st;
        assert(hub_join(link_tar, sizeof(link_tar), tmp, "links_test.tar"));
        assert(hub_join(link_dst, sizeof(link_dst), tmp, "links_out"));
        assert(import_archive_extract(link_tar, link_dst, NULL));
        assert(hub_join(p, sizeof(p), link_dst, "good.txt"));
        assert(lstat(p, &st) == 0 && S_ISREG(st.st_mode));
        assert(hub_join(p, sizeof(p), link_dst, "evil_sym.txt"));
        assert(lstat(p, &st) != 0);
        assert(hub_join(p, sizeof(p), link_dst, "evil_hard.txt"));
        assert(lstat(p, &st) != 0);
    }

    /* 15. Runtime Audio Mixer subpage navigation, 5% step, mute toggle, reset, and back */
    {
        MockMenuCtx mctx;
        hub_audio_mixer_defaults(&mctx.audio);
        mctx.action_calls = 0;
        RuntimeMenuHost host = {
            .is_ai6 = false,
            .skip_active = false,
            .auto_active = false,
            .speed = 1,
            .audio = mctx.audio,
            .on_action = mock_menu_action,
            .ctx = &mctx,
        };
        runtime_menu_init("ai5win", "TestGame", &host);
        runtime_menu_open();
        assert(runtime_menu_is_open());
        /* Release initial chord */
        assert(!runtime_menu_step(0, 0, &host));
        /* Main menu (AI5WIN): 0=Resume, 1=Screenshot, 2=Skip, 3=Audio Mixer */
        assert(!runtime_menu_step(0, RT_INPUT_DOWN, &host));
        assert(!runtime_menu_step(0, RT_INPUT_DOWN, &host));
        assert(!runtime_menu_step(0, RT_INPUT_DOWN, &host));
        /* Enter Audio Mixer subpage */
        assert(!runtime_menu_step(0, RT_INPUT_ACCEPT, &host));
        assert(runtime_menu_is_open());
        /* Row 0 = Master: press Left (-5%) -> 95% */
        assert(!runtime_menu_step(0, RT_INPUT_LEFT, &host));
        assert(mctx.audio.volume_pct[HUB_AUDIO_BUS_MASTER] == 95);
        /* Press Accept -> toggle Master mute */
        assert(!runtime_menu_step(0, RT_INPUT_ACCEPT, &host));
        assert((mctx.audio.mute_mask & (1u << HUB_AUDIO_BUS_MASTER)) != 0);
        /* Move down to BGM (row 1), press Left twice -> 90% */
        assert(!runtime_menu_step(0, RT_INPUT_DOWN, &host));
        assert(!runtime_menu_step(0, RT_INPUT_LEFT, &host));
        assert(!runtime_menu_step(0, RT_INPUT_LEFT, &host));
        assert(mctx.audio.volume_pct[HUB_AUDIO_BUS_BGM] == 90);
        /* Move down to Reset (row 4: BGM -> SE -> Voice -> Reset) */
        assert(!runtime_menu_step(0, RT_INPUT_DOWN, &host));
        assert(!runtime_menu_step(0, RT_INPUT_DOWN, &host));
        assert(!runtime_menu_step(0, RT_INPUT_DOWN, &host));
        assert(!runtime_menu_step(0, RT_INPUT_ACCEPT, &host));
        assert(mctx.audio.volume_pct[HUB_AUDIO_BUS_MASTER] == 100);
        assert(mctx.audio.volume_pct[HUB_AUDIO_BUS_BGM] == 100);
        assert(mctx.audio.mute_mask == 0);
        /* Press Back -> returns to Main Menu (menu remains open) */
        assert(!runtime_menu_step(0, RT_INPUT_BACK, &host));
        assert(runtime_menu_is_open());
        /* Press Back again -> closes Main Menu */
        assert(!runtime_menu_step(0, RT_INPUT_BACK, &host));
        assert(!runtime_menu_is_open());
        runtime_menu_fini();
    }

    printf("  OK: All 15 pure-C Hub unit test suites passed!\n");
    return 0;
}
CEOF

HOST_CFLAGS=(-std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O2
    -DELFHUB_LINUX=1 -DELFHUB_HAS_CATALOG=1 -DELFHUB_BUNDLED_ARTWORK=1
    -DELFHUB_APP_VERSION=\"1.1.25\" -DELFHUB_GIT_COMMIT=\"test\"
    -I"$SW_DIR" -I"$HUB_DIR" -I"$TMP/gen")
PKG_CFLAGS=($(pkg-config --cflags sdl2 freetype2 libarchive libcurl libpng libjpeg zlib))
PKG_LIBS=($(pkg-config --libs sdl2 freetype2 libarchive libcurl libpng libjpeg zlib))

cc "${HOST_CFLAGS[@]}" "${PKG_CFLAGS[@]}" \
    "$TMP/test_hub.c" \
    "$HUB_DIR/progress.c" \
    "$HUB_DIR/hub_json.c" \
    "$HUB_DIR/fs_util.c" \
    "$HUB_DIR/model.c" \
    "$HUB_DIR/install_transaction.c" \
    "$HUB_DIR/local_import.c" \
    "$HUB_DIR/import_zip.c" \
    "$HUB_DIR/import_iso.c" \
    "$HUB_DIR/controller_profile.c" \
    "$HUB_DIR/save_store.c" \
    "$HUB_DIR/mods_install.c" \
    "$HUB_DIR/online_manifest.c" \
    "$HUB_DIR/update_check.c" \
    "$HUB_DIR/webdav_sync.c" \
    "$HUB_DIR/runtime_capture.c" \
    "$HUB_DIR/runtime_menu.c" \
    "$HUB_DIR/support_files.c" \
    "$HUB_DIR/support_text.c" \
    "$SW_DIR/picker_art.c" \
    "$HUB_DIR/platform_linux.c" \
    "${PKG_LIBS[@]}" -lm -lpthread \
    -o "$TMP/test_hub"

"$TMP/test_hub" "$TMP" "$TMP/romfs" "$TMP/gen"

python3 - "$TMP/save_export" <<'PYEOF'
import sys, zipfile
from pathlib import Path

zips = sorted(Path(sys.argv[1]).glob("*.zip"))
assert len(zips) == 1, f"Expected 1 exported save ZIP, found {zips}"
with zipfile.ZipFile(zips[0], "r") as zf:
    names = sorted(zf.namelist())
    assert names == ["nested/flag.dat", "slot01.sav"], f"Unexpected ZIP entries: {names}"
    assert zf.read("slot01.sav") == b"SAVE_V1"
    assert zf.read("nested/flag.dat") == b"FLAG_OK"
print(f"  OK: Cross-platform Save ZIP verified ({zips[0].name}: {names}).")
PYEOF

# ------------------------------------------------------------------
# 4. Strict Switch C11 Syntax & Warning Check (-D__SWITCH__ -Werror)
# ------------------------------------------------------------------
echo "[4/5] Running strict -D__SWITCH__ -Wall -Wextra -Werror syntax checks..."
mkdir -p "$TMP/stub"
cat > "$TMP/stub/switch.h" <<'STUBEOF'
#ifndef STUB_SWITCH_H
#define STUB_SWITCH_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;
typedef u32 Result;

#define R_SUCCEEDED(r) ((r) == 0)
#define R_FAILED(r)    ((r) != 0)
#define BIT(n)         (1ULL << (n))
#define RGB565_FROM_RGB8(r, g, b) ((u16)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))

typedef enum {
    AppletType_None = -2,
    AppletType_Default = -1,
    AppletType_Application = 0,
    AppletType_SystemApplet = 1,
    AppletType_LibraryApplet = 2,
    AppletType_OverlayApplet = 3,
    AppletType_SystemApplication = 4,
} AppletType;

typedef enum {
    AppletFocusState_InFocus = 1,
    AppletFocusState_OutOfFocus = 2,
    AppletFocusState_Background = 3,
} AppletFocusState;

typedef enum {
    AppletHookType_OnFocusState = 0,
    AppletHookType_OnOperationMode = 1,
    AppletHookType_OnPerformanceMode = 2,
    AppletHookType_OnExitRequest = 3,
    AppletHookType_OnResume = 4,
    AppletHookType_OnCaptureButtonShortPressed = 5,
} AppletHookType;

typedef struct { int unused; } AppletHookCookie;
typedef void (*AppletHookFn)(AppletHookType hook, void *param);

AppletType appletGetAppletType(void);
AppletFocusState appletGetFocusState(void);
bool appletMainLoop(void);
void appletHook(AppletHookCookie *cookie, AppletHookFn callback, void *param);
void appletUnhook(AppletHookCookie *cookie);
Result appletLockExit(void);
void appletUnlockExit(void);

typedef struct { u64 x[29]; } CpuRegister29;
typedef struct { u64 x; } CpuRegister;
typedef struct {
    u32 error_desc;
    CpuRegister cpu_gprs[29];
    CpuRegister fp;
    CpuRegister lr;
    CpuRegister sp;
    CpuRegister pc;
    u32 pstate;
    u32 afsr0;
    u32 afsr1;
    u32 esr;
    CpuRegister far;
} ThreadExceptionDump;

void svcOutputDebugString(const char *str, u64 size);
void svcSleepThread(s64 nano);

typedef struct { int unused; } FsFileSystem;
typedef struct { int unused; } FsFile;
enum {
    FsOpenMode_Read = 1,
    FsOpenMode_Write = 2,
    FsOpenMode_Append = 4,
    FsWriteOption_Flush = 1,
};
FsFileSystem *fsdevGetDeviceFileSystem(const char *name);
Result fsdevDeleteDirectoryRecursively(const char *path);
Result fsdevCommitDevice(const char *name);
Result fsFsCreateDirectory(FsFileSystem *fs, const char *path);
Result fsFsCreateFile(FsFileSystem *fs, const char *path, s64 size, u32 option);
Result fsFsOpenFile(FsFileSystem *fs, const char *path, u32 mode, FsFile *out);
Result fsFileGetSize(FsFile *f, s64 *out_size);
Result fsFileSetSize(FsFile *f, s64 size);
Result fsFileWrite(FsFile *f, s64 offset, const void *buf, u64 size, u32 option);
void fsFileClose(FsFile *f);

typedef struct { int unused; } ErrorApplicationConfig;
Result errorApplicationCreate(ErrorApplicationConfig *c, const char *dialog_msg, const char *fullscreen_msg);
Result errorApplicationShow(ErrorApplicationConfig *c);
typedef struct { bool consoleInitialised; } PrintConsole;
PrintConsole *consoleInit(PrintConsole *con);
void consoleUpdate(PrintConsole *con);
void consoleExit(PrintConsole *con);

typedef enum {
    HidNpadIdType_No1 = 0, HidNpadIdType_No8 = 7, HidNpadIdType_Handheld = 0x20
} HidNpadIdType;
enum {
    HidNpadStyleTag_NpadFullKey = BIT(0),
    HidNpadStyleTag_NpadHandheld = BIT(1),
    HidNpadStyleTag_NpadJoyDual = BIT(2),
    HidNpadStyleTag_NpadJoyLeft = BIT(3),
    HidNpadStyleTag_NpadJoyRight = BIT(4),
    HidDeviceTypeBits_JoyRight = BIT(2),
    HidDeviceTypeBits_JoyLeft = BIT(3),
};
u32 hidGetNpadStyleSet(HidNpadIdType id);
u32 hidGetNpadDeviceType(HidNpadIdType id);

typedef struct { u64 unused; } PadState;
u32 padGetStyleSet(const PadState *pad);
typedef struct { u64 unused; } PadRepeater;
enum { HidNpadStyleSet_NpadStandard = 1 };
enum {
    HidNpadButton_A = BIT(0), HidNpadButton_B = BIT(1),
    HidNpadButton_X = BIT(2), HidNpadButton_Y = BIT(3),
    HidNpadButton_StickL = BIT(4), HidNpadButton_StickR = BIT(5),
    HidNpadButton_L = BIT(6), HidNpadButton_R = BIT(7),
    HidNpadButton_ZL = BIT(8), HidNpadButton_ZR = BIT(9),
    HidNpadButton_Plus = BIT(10), HidNpadButton_Minus = BIT(11),
    HidNpadButton_Left = BIT(12), HidNpadButton_Up = BIT(13),
    HidNpadButton_Right = BIT(14), HidNpadButton_Down = BIT(15),
    HidNpadButton_StickLLeft = BIT(16), HidNpadButton_StickLUp = BIT(17),
    HidNpadButton_StickLRight = BIT(18), HidNpadButton_StickLDown = BIT(19),
    HidNpadButton_LeftSL = BIT(24), HidNpadButton_LeftSR = BIT(25),
    HidNpadButton_RightSL = BIT(26), HidNpadButton_RightSR = BIT(27),
};
void padConfigureInput(u32 max_players, u32 style_set);
void padInitializeDefault(PadState *pad);
void padInitializeAny(PadState *pad);
void padUpdate(PadState *pad);
u64 padGetButtons(const PadState *pad);
u64 padGetButtonsDown(const PadState *pad);
void padRepeaterInitialize(PadRepeater *r, u16 delay, u16 repeat);
void padRepeaterUpdate(PadRepeater *r, u64 mask);
u64 padRepeaterGetButtons(const PadRepeater *r);

typedef struct { int unused; } NWindow;
typedef struct { int unused; } Framebuffer;
enum { PIXEL_FORMAT_RGB_565 = 4 };
NWindow *nwindowGetDefault(void);
Result nwindowSetDimensions(NWindow *nw, u32 w, u32 h);
Result framebufferCreate(Framebuffer *fb, NWindow *win, u32 w, u32 h, u32 format, u32 num_fbs);
Result framebufferMakeLinear(Framebuffer *fb);
void *framebufferBegin(Framebuffer *fb, u32 *out_stride);
void framebufferEnd(Framebuffer *fb);
void framebufferClose(Framebuffer *fb);

typedef enum {
    PlSharedFontType_Standard = 0,
    PlSharedFontType_ChineseSimplified = 1,
    PlSharedFontType_ExtChineseSimplified = 2,
    PlSharedFontType_ChineseTraditional = 3,
    PlSharedFontType_KO = 4,
    PlSharedFontType_NintendoExt = 5,
    PlSharedFontType_Total = 6,
} PlSharedFontType;
typedef enum { PlServiceType_User = 0 } PlServiceType;
typedef struct { void *address; u32 size; } PlFontData;
Result plInitialize(PlServiceType service_type);
void plExit(void);
Result plGetSharedFontByType(PlFontData *font, PlSharedFontType type);

typedef enum { ColorSetId_Light = 0, ColorSetId_Dark = 1 } ColorSetId;
Result setsysInitialize(void);
void setsysExit(void);
Result setsysGetColorSetId(ColorSetId *out);

typedef enum {
    SetLanguage_JA = 0, SetLanguage_ENUS = 1, SetLanguage_ZHCN = 6,
    SetLanguage_ZHTW = 11, SetLanguage_ZHHANS = 15, SetLanguage_ZHHANT = 16,
} SetLanguage;
Result setInitialize(void);
void setExit(void);
Result setGetSystemLanguage(u64 *out);
Result setMakeLanguage(u64 code, SetLanguage *out);

Result romfsInit(void);
Result romfsExit(void);
Result nvInitialize(void);
void nvExit(void);
bool envHasNextLoad(void);
Result envSetNextLoad(const char *path, const char *argv);
Result socketInitializeDefault(void);
void socketExit(void);

typedef struct { u32 state[8]; } Sha256Context;
void sha256ContextCreate(Sha256Context *ctx);
void sha256ContextUpdate(Sha256Context *ctx, const void *src, size_t size);
void sha256ContextGetHash(Sha256Context *ctx, void *dst);

typedef struct { int unused; } WebCommonConfig;
typedef struct { int unused; } WebCommonReply;
typedef enum {
    WebExitReason_ExitButton = 0,
    WebExitReason_BackButton = 1,
    WebExitReason_ErrorDialog = 7,
} WebExitReason;
typedef enum { WebShimKind_Web = 2 } WebShimKind;
Result webPageCreate(WebCommonConfig *cfg, const char *url);
Result webConfigSetWhitelist(WebCommonConfig *cfg, const char *wl);
Result webConfigShow(WebCommonConfig *cfg, WebCommonReply *reply);
Result webReplyGetExitReason(WebCommonReply *reply, WebExitReason *out);

typedef struct { int unused; } SwkbdConfig;
typedef enum { SwkbdType_Normal = 0, SwkbdType_NumPad = 1 } SwkbdType;
Result swkbdCreate(SwkbdConfig *c, s32 max_return_buffers);
void swkbdConfigMakePresetDefault(SwkbdConfig *c);
void swkbdConfigSetType(SwkbdConfig *c, SwkbdType type);
void swkbdConfigSetHeaderText(SwkbdConfig *c, const char *str);
void swkbdConfigSetGuideText(SwkbdConfig *c, const char *str);
void swkbdConfigSetInitialText(SwkbdConfig *c, const char *str);
void swkbdConfigSetStringLenMax(SwkbdConfig *c, u32 max);
Result swkbdShow(SwkbdConfig *c, char *out_str, size_t out_size);
void swkbdClose(SwkbdConfig *c);

ssize_t decode_utf8(u32 *out, const u8 *in);
u64 armGetSystemTick(void);
u64 armTicksToNs(u64 tick);
#endif
STUBEOF

SW_CFLAGS=(-std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O2 -fsyntax-only
    -D__SWITCH__=1 -DELFHUB_SWITCH=1 -DELFHUB_HAS_CATALOG=1 -DELFHUB_BUNDLED_ARTWORK=1
    -DELFHUB_APP_VERSION=\"1.1.25\" -DELFHUB_GIT_COMMIT=\"test\" -DELFHUB_GIT_TIMESTAMP=\"2026-01-01\"
    -DELFHUB_PICKER_COMPRESSED_FONT_SIZE=2288824
    -I"$TMP/stub" -I"$SW_DIR" -I"$HUB_DIR" -I"$TMP/gen"
    -I"$REPO_ROOT/engine" -I"$REPO_ROOT/ai5_engine/compat")
ALL_PKG_CFLAGS=($(pkg-config --cflags sdl2 freetype2 libcurl libarchive libpng libjpeg zlib))

ENG_SW_CFLAGS=(-std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O2 -fsyntax-only
    -D__SWITCH__=1 -DELFHUB_SWITCH=1 -DELFHUB_HAS_CATALOG=1 -DSDL_MAIN_HANDLED
    -DELFHUB_APP_VERSION=\"1.1.25\" -DELFHUB_GIT_COMMIT=\"test\"
    -I"$TMP/stub" -I"$SW_DIR" -I"$HUB_DIR" -I"$TMP/gen"
    -I"$REPO_ROOT/engine" -I"$REPO_ROOT/ai5_engine/compat" -I"$REPO_ROOT/ai5_engine/ai5-sdl2/include")

for ENG_MACRO in ELFHUB_SWITCH_AI5 ELFHUB_SWITCH_AI6; do
    for eng_src in \
        "$SW_DIR/switch_crash.c" \
        "$SW_DIR/launcher.c" \
        "$SW_DIR/picker_art.c" \
        "$HUB_DIR/hub_json.c" \
        "$HUB_DIR/fs_util.c" \
        "$HUB_DIR/model.c" \
        "$HUB_DIR/controller_profile.c" \
        "$HUB_DIR/controller_runtime.c" \
        "$HUB_DIR/runtime_capture.c" \
        "$HUB_DIR/runtime_menu.c"; do
        cc "${ENG_SW_CFLAGS[@]}" "${ALL_PKG_CFLAGS[@]}" -D"${ENG_MACRO}=1" -DELFHUB_ENGINE=\"${ENG_MACRO}\" "$eng_src"
    done
done

cc "${SW_CFLAGS[@]}" "${ALL_PKG_CFLAGS[@]}" "$SW_DIR/switch_crash.c"
cc "${SW_CFLAGS[@]}" "${ALL_PKG_CFLAGS[@]}" "$HUB_DIR/platform_switch.c"

for src in \
    "$SW_DIR/picker_art.c" \
    "$HUB_DIR/app.c" \
    "$HUB_DIR/features.c" \
    "$HUB_DIR/progress.c" \
    "$HUB_DIR/hub_json.c" \
    "$HUB_DIR/fs_util.c" \
    "$HUB_DIR/model.c" \
    "$HUB_DIR/library.c" \
    "$HUB_DIR/details.c" \
    "$HUB_DIR/settings.c" \
    "$HUB_DIR/install_transaction.c" \
    "$HUB_DIR/local_import.c" \
    "$HUB_DIR/import_zip.c" \
    "$HUB_DIR/import_iso.c" \
    "$HUB_DIR/import_screen.c" \
    "$HUB_DIR/save_store.c" \
    "$HUB_DIR/save_manager.c" \
    "$HUB_DIR/webdav_sync.c" \
    "$HUB_DIR/webdav_screen.c" \
    "$HUB_DIR/mods_install.c" \
    "$HUB_DIR/mods_screen.c" \
    "$HUB_DIR/controller_profile.c" \
    "$HUB_DIR/controller_editor.c" \
    "$HUB_DIR/online_manifest.c" \
    "$HUB_DIR/online_download.c" \
    "$HUB_DIR/online_install.c" \
    "$HUB_DIR/online.c" \
    "$HUB_DIR/support_files.c" \
    "$HUB_DIR/support_text.c" \
    "$HUB_DIR/support_storage.c" \
    "$HUB_DIR/support_ui.c" \
    "$HUB_DIR/update_check.c" \
    "$HUB_DIR/update_screen.c"; do
    cc "${SW_CFLAGS[@]}" "${ALL_PKG_CFLAGS[@]}" "$src"
done
echo "  OK: All 55 Switch compilation passes (Hub + AI5WIN + AI6WIN NROs) succeeded with zero warnings!"

# ------------------------------------------------------------------
# 5. Full Linux Host Hub Link Check (verifies zero missing/duplicate symbols)
# ------------------------------------------------------------------
echo "[5/5] Full link verification of all Hub translation units..."
LINK_LIBS=($(pkg-config --libs sdl2 freetype2 libcurl libarchive libpng libjpeg zlib))
cc -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O2 \
    -DELFHUB_LINUX=1 -DELFHUB_HUB_APP=1 -DELFHUB_HAS_CATALOG=1 -DELFHUB_BUNDLED_ARTWORK=1 \
    -DELFHUB_APP_VERSION=\"1.1.25\" -DELFHUB_GIT_COMMIT=\"test\" -DELFHUB_GIT_TIMESTAMP=\"2026-01-01\" \
    -I"$SW_DIR" -I"$HUB_DIR" -I"$TMP/gen" "${ALL_PKG_CFLAGS[@]}" \
    "$SW_DIR/switch_crash.c" \
    "$SW_DIR/picker_art.c" \
    "$HUB_DIR/platform_linux.c" \
    "$HUB_DIR/app.c" \
    "$HUB_DIR/features.c" \
    "$HUB_DIR/progress.c" \
    "$HUB_DIR/hub_json.c" \
    "$HUB_DIR/fs_util.c" \
    "$HUB_DIR/model.c" \
    "$HUB_DIR/library.c" \
    "$HUB_DIR/details.c" \
    "$HUB_DIR/settings.c" \
    "$HUB_DIR/install_transaction.c" \
    "$HUB_DIR/local_import.c" \
    "$HUB_DIR/import_zip.c" \
    "$HUB_DIR/import_iso.c" \
    "$HUB_DIR/import_screen.c" \
    "$HUB_DIR/save_store.c" \
    "$HUB_DIR/save_manager.c" \
    "$HUB_DIR/webdav_sync.c" \
    "$HUB_DIR/webdav_screen.c" \
    "$HUB_DIR/mods_install.c" \
    "$HUB_DIR/mods_screen.c" \
    "$HUB_DIR/controller_profile.c" \
    "$HUB_DIR/controller_editor.c" \
    "$HUB_DIR/online_manifest.c" \
    "$HUB_DIR/online_download.c" \
    "$HUB_DIR/online_install.c" \
    "$HUB_DIR/online.c" \
    "$HUB_DIR/support_files.c" \
    "$HUB_DIR/support_text.c" \
    "$HUB_DIR/support_storage.c" \
    "$HUB_DIR/support_ui.c" \
    "$HUB_DIR/update_check.c" \
    "$HUB_DIR/update_screen.c" \
    "${LINK_LIBS[@]}" -lm -lpthread \
    -o "$TMP/ElfHub_link_check"
test -x "$TMP/ElfHub_link_check"
echo "  OK: Full ElfHub Hub binary compiled and linked cleanly!"

echo "================================================================"
echo " ALL ELFHUB SWITCH VERIFICATION TESTS PASSED (100%)"
echo "================================================================"
