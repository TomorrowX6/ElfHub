/* Regression unit tests for AI6WIN engine audit findings (AI6-01 .. AI6-06) */
#include "ai6_runtime.h"
#include "ai6_save.h"
#include "ai6_vm.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_failures = 0;

#define CHECK(cond, msg)                                                              \
    do {                                                                              \
        if (!(cond)) {                                                                \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));         \
            g_failures++;                                                             \
            return;                                                                   \
        }                                                                             \
    } while (0)

typedef struct {
    uint8_t buf[1024];
    size_t  len;
} ByteBuilder;

static void bb_u8(ByteBuilder *b, uint8_t v) {
    if (b->len < sizeof(b->buf)) b->buf[b->len++] = v;
}

static void bb_le32(ByteBuilder *b, uint32_t v) {
    bb_u8(b, (uint8_t)(v & 0xFFu));
    bb_u8(b, (uint8_t)((v >> 8) & 0xFFu));
    bb_u8(b, (uint8_t)((v >> 16) & 0xFFu));
    bb_u8(b, (uint8_t)((v >> 24) & 0xFFu));
}

static void bb_be32(ByteBuilder *b, uint32_t v) {
    bb_u8(b, (uint8_t)((v >> 24) & 0xFFu));
    bb_u8(b, (uint8_t)((v >> 16) & 0xFFu));
    bb_u8(b, (uint8_t)((v >> 8) & 0xFFu));
    bb_u8(b, (uint8_t)(v & 0xFFu));
}

static void bb_push_int(ByteBuilder *b, int32_t v) {
    bb_u8(b, 0x32);
    bb_be32(b, (uint32_t)v);
}

static void bb_push_str(ByteBuilder *b, const char *s) {
    bb_u8(b, 0x33);
    size_t n = strlen(s) + 1u;
    for (size_t i = 0; i < n; i++) bb_u8(b, (uint8_t)s[i]);
}

static void bb_text(ByteBuilder *b, const char *s) {
    bb_u8(b, 0x0a);
    size_t n = strlen(s) + 1u;
    for (size_t i = 0; i < n; i++) bb_u8(b, (uint8_t)s[i]);
}

static void bb_store_byte(ByteBuilder *b, int32_t idx, int32_t val) {
    bb_push_int(b, val);
    bb_push_int(b, idx);
    bb_u8(b, 0x0c);
}

static int write_file_bytes(const char *path, const uint8_t *data, size_t len) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    int ok = (len == 0 || fwrite(data, 1, len, fp) == len);
    if (fclose(fp) != 0) ok = 0;
    return ok ? 0 : -1;
}

static size_t lzss_encode_literals(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap) {
    size_t si = 0, di = 0;
    while (si < src_len && di < dst_cap) {
        size_t chunk = src_len - si;
        if (chunk > 8u) chunk = 8u;
        if (di + 1u + chunk > dst_cap) break;
        dst[di++] = 0xFFu; /* all 8 bits = literal */
        memcpy(dst + di, src + si, chunk);
        di += chunk;
        si += chunk;
    }
    return di;
}

static void rm_rf_tmp(const char *dir) {
    if (!dir || strncmp(dir, "/tmp/ai6-regtest-", 17) != 0) return;
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "rm -rf \"%s\"", dir);
    (void)system(cmd);
}

static int make_temp_pair(char game_dir[128], char save_dir[128]) {
    snprintf(game_dir, 128, "/tmp/ai6-regtest-game-XXXXXX");
    if (!mkdtemp(game_dir)) return -1;
    snprintf(save_dir, 128, "/tmp/ai6-regtest-save-XXXXXX");
    if (!mkdtemp(save_dir)) {
        rm_rf_tmp(game_dir);
        return -1;
    }
    return 0;
}

static int write_raw_pc_flag(const char *save_dir, int slot, const char *script_name,
                             uint32_t ckpt_id, const uint8_t *bytes, uint32_t bc) {
    char path[320];
    snprintf(path, sizeof(path), "%s/FLAG%03d", save_dir, slot);

    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    char name_buf[260];
    memset(name_buf, 0, sizeof(name_buf));
    snprintf(name_buf, sizeof(name_buf), "%s", script_name);
    fwrite(name_buf, 1, 260, fp);

    /* g0[0..50] */
    uint32_t g0_cnt = 51u;
    fwrite(&g0_cnt, 4, 1, fp);
    for (uint32_t i = 0; i < g0_cnt; i++) {
        uint32_t type = 0, num = (i == 48u) ? ckpt_id : 0u, sl = 0;
        fwrite(&type, 4, 1, fp);
        fwrite(&num, 4, 1, fp);
        fwrite(&sl, 4, 1, fp);
    }
    /* bytes */
    fwrite(&bc, 4, 1, fp);
    fwrite(bytes, 1, bc, fp);
    /* words */
    uint32_t wc = 16u;
    uint16_t words[16] = {0};
    fwrite(&wc, 4, 1, fp);
    fwrite(words, 2, wc, fp);
    /* g1 */
    uint32_t g1_cnt = 10u;
    fwrite(&g1_cnt, 4, 1, fp);
    for (uint32_t i = 0; i < g1_cnt; i++) {
        uint32_t z[3] = {0, 0, 0};
        fwrite(z, 4, 3, fp);
    }
    /* gbytes (NO AI6E trailer!) */
    uint32_t gbc = 32u;
    uint8_t gbytes[32] = {0};
    fwrite(&gbc, 4, 1, fp);
    fwrite(gbytes, 1, gbc, fp);

    return fclose(fp) == 0 ? 0 : -1;
}

/* AI6-01: ai6_vm_add_module must NOT poison v->status on failure; fallback load must clear v->error */
static void test_ai6_01_vm_add_module_and_fallback(void) {
    /* Part 1: Direct VM API */
    Ai6Vm *v = ai6_vm_create();
    CHECK(v != NULL, "ai6_vm_create");

    ByteBuilder good;
    memset(&good, 0, sizeof(good));
    bb_le32(&good, 0u);
    bb_store_byte(&good, 10, 77);
    bb_u8(&good, 0x00);

    int gid = ai6_vm_add_module(v, "good.mes", good.buf, good.len);
    CHECK(gid >= 0, "add valid module");
    CHECK(ai6_vm_start(v, gid) == 0, "start valid module");
    CHECK(v->status == AI6_VM_READY, "VM ready before failed add_module");

    /* Truncated module (<4 bytes) */
    uint8_t tiny[2] = {0, 0};
    CHECK(ai6_vm_add_module(v, "tiny.mes", tiny, sizeof(tiny)) < 0, "reject tiny module");
    CHECK(v->status == AI6_VM_READY, "tiny module must not set AI6_VM_ERROR");
    CHECK(v->error[0] != '\0', "tiny module records diagnostic error");

    /* Invalid checkpoint table */
    uint8_t bad_ckpt[8] = { 0x64, 0x00, 0x00, 0x00, 0, 0, 0, 0 };
    CHECK(ai6_vm_add_module(v, "badckpt.mes", bad_ckpt, sizeof(bad_ckpt)) < 0, "reject bad ckpt table");
    CHECK(v->status == AI6_VM_READY, "bad ckpt must not set AI6_VM_ERROR");

    /* Malformed opcode */
    uint8_t bad_op[8] = { 0, 0, 0, 0, 0x99, 0x00, 0x00, 0x00 };
    CHECK(ai6_vm_add_module(v, "badop.mes", bad_op, sizeof(bad_op)) < 0, "reject malformed bytecode");
    CHECK(v->status == AI6_VM_READY, "malformed bytecode must not set AI6_VM_ERROR");

    /* Subsequent valid module load clears stale error and VM executes cleanly */
    CHECK(ai6_vm_add_module(v, "good2.mes", good.buf, good.len) >= 0, "add second valid module");
    CHECK(v->error[0] == '\0', "valid add_module clears stale error");
    CHECK(ai6_vm_run(v, 32) == AI6_VM_DONE, "live VM runs to DONE after failed add_module");
    CHECK(v->bytes[10] == 77, "live VM executed byte store");
    ai6_vm_destroy(v);

    /* Part 2: Runtime SC 22 failed optional load + LZSS fallback script load */
    char gdir[128], sdir[128];
    CHECK(make_temp_pair(gdir, sdir) == 0, "make_temp_pair for AI6-01");

    char p[256];
    /* start.mes: calls SC 22 sub 1 "broken.mes" (malformed!), then sets bytes[20]=99, then emits text */
    ByteBuilder start_s;
    memset(&start_s, 0, sizeof(start_s));
    bb_le32(&start_s, 0u);
    bb_push_str(&start_s, "broken.mes");
    bb_push_int(&start_s, 1);   /* sub 1 = call */
    bb_push_int(&start_s, 22);  /* SC 22 */
    bb_u8(&start_s, 0x18);
    bb_store_byte(&start_s, 20, 99);
    bb_text(&start_s, "survived");
    bb_u8(&start_s, 0x00);

    snprintf(p, sizeof(p), "%s/start.mes", gdir);
    CHECK(write_file_bytes(p, start_s.buf, start_s.len) == 0, "write start.mes");

    /* Truly unparseable file (fails both raw parse and LZSS fallback) */
    uint8_t broken_both[9] = { 0xFF, 0x99, 0x99, 0x99, 0x99, 0x99, 0x99, 0x99, 0x99 };
    snprintf(p, sizeof(p), "%s/broken.mes", gdir);
    CHECK(write_file_bytes(p, broken_both, sizeof(broken_both)) == 0, "write broken.mes");

    /* lzss_sub.mes: LZSS-compressed valid script (first raw parse fails, Fallback 2 succeeds!) */
    ByteBuilder sub_s;
    memset(&sub_s, 0, sizeof(sub_s));
    bb_le32(&sub_s, 0u);
    bb_store_byte(&sub_s, 21, 55);
    bb_u8(&sub_s, 0x00);
    uint8_t lz_buf[256];
    size_t lz_len = lzss_encode_literals(sub_s.buf, sub_s.len, lz_buf, sizeof(lz_buf));
    snprintf(p, sizeof(p), "%s/lzss_sub.mes", gdir);
    CHECK(write_file_bytes(p, lz_buf, lz_len) == 0, "write lzss_sub.mes");

    Ai6Runtime *rt = ai6_runtime_create(gdir, sdir, "", AI6_ENC_CP932, 1);
    CHECK(rt != NULL, "ai6_runtime_create for AI6-01");

    /* Step VM: failed SC 22 on broken.mes must NOT abort VM; bytes[20] must become 99 */
    ai6_runtime_step_vm(rt);
    CHECK(ai6_vm_find_module(rt->vm, "broken.mes") < 0, "broken.mes failed to load as expected");
    CHECK(rt->vm->status != AI6_VM_ERROR, "failed SC 22 must not poison vm->status");
    CHECK(rt->vm->bytes[20] == 99, "VM continued after failed SC 22");
    CHECK(rt->mode == AI6_MODE_WAIT_CLICK, "VM reached dialogue wait after failed SC 22");

    /* Load LZSS-compressed script via fallback: must succeed, keep status READY, clear vm->error */
    int lz_id = ai6_runtime_load_script(rt, "lzss_sub.mes");
    CHECK(lz_id >= 0, "LZSS fallback script load succeeded");
    CHECK(rt->vm->status == AI6_VM_READY, "LZSS fallback kept vm->status READY");
    CHECK(rt->vm->error[0] == '\0', "LZSS fallback cleared stale vm->error");

    ai6_runtime_destroy(rt);
    rm_rf_tmp(gdir);
    rm_rf_tmp(sdir);
    printf("[PASS] AI6-01: vm_add_module error handling & script load fallback\n");
}

/* AI6-02: Sidebar disabled during script-modal Config / Title Load & sl_from_title cleanup */
static void test_ai6_02_sidebar_and_sl_from_title(void) {
    char gdir[128], sdir[128];
    CHECK(make_temp_pair(gdir, sdir) == 0, "make_temp_pair for AI6-02");

    ByteBuilder main_s;
    memset(&main_s, 0, sizeof(main_s));
    bb_le32(&main_s, 0u);
    bb_text(&main_s, "hello");
    bb_u8(&main_s, 0x00);

    char p[256];
    snprintf(p, sizeof(p), "%s/main.mes", gdir);
    CHECK(write_file_bytes(p, main_s.buf, main_s.len) == 0, "write main.mes");

    Ai6Runtime *rt = ai6_runtime_create(gdir, sdir, "", AI6_ENC_CP932, 1);
    CHECK(rt != NULL, "ai6_runtime_create for AI6-02");

    /* 1. During Title Load (sl_from_title == 2), clicking Option (y=364+12) or Exit (y=364+5*36+12) must be ignored */
    rt->mode = AI6_MODE_SAVE_LOAD;
    rt->sl_is_save = 0;
    rt->sl_from_title = 2;
    rt->prev_mode = AI6_MODE_TITLE;
    rt->frame_dirty = 1;

    rt->mouse_x = 60;
    rt->mouse_y = 364 + 12; /* Option */
    rt->mouse_clicked = 1;
    ai6_ui_update_and_draw(rt, 0.016f);
    CHECK(rt->mode == AI6_MODE_SAVE_LOAD, "Option sidebar disabled during sl_from_title");
    CHECK(rt->sl_from_title == 2, "sl_from_title intact while in Title Load");

    rt->mouse_x = 60;
    rt->mouse_y = 364 + 5 * 36 + 12; /* Exit */
    rt->mouse_clicked = 1;
    rt->frame_dirty = 1;
    ai6_ui_update_and_draw(rt, 0.016f);
    CHECK(rt->mode == AI6_MODE_SAVE_LOAD, "Exit sidebar disabled during sl_from_title");

    /* 2. During script-modal Config (config_from_script == 1), clicking Option/Load/Exit must be ignored */
    rt->mode = AI6_MODE_CONFIG;
    rt->sl_from_title = 0;
    rt->config_from_script = 1;
    rt->extra_ret_mode = 1;
    rt->prev_mode = AI6_MODE_RUNNING;
    rt->mouse_x = 60;
    rt->mouse_y = 364 + 5 * 36 + 12; /* Exit */
    rt->mouse_clicked = 1;
    rt->frame_dirty = 1;
    ai6_ui_update_and_draw(rt, 0.016f);
    CHECK(rt->mode == AI6_MODE_CONFIG, "Exit sidebar disabled during config_from_script");
    CHECK(rt->config_from_script == 1, "config_from_script preserved");

    /* 3. Transitioning out of AI6_MODE_TITLE defensively clears stale sl_from_title */
    rt->config_from_script = 0;
    rt->mode = AI6_MODE_TITLE;
    rt->title_hover = 0;
    rt->sl_from_title = 2; /* simulate stale value */
    rt->key_enter = 1;
    rt->frame_dirty = 1;
    ai6_ui_update_and_draw(rt, 0.016f);
    CHECK(rt->mode == AI6_MODE_RUNNING, "Title Enter transitioned to RUNNING");
    CHECK(rt->sl_from_title == 0, "Transitioning out of AI6_MODE_TITLE cleared sl_from_title");

    /* 4. Sidebar Load click (clicked == 2) when prev_mode != AI6_MODE_TITLE clears stale sl_from_title */
    rt->mode = AI6_MODE_CONFIG;
    rt->prev_mode = AI6_MODE_WAIT_CLICK;
    rt->config_from_script = 0;
    rt->sl_from_title = 0;
    rt->mouse_x = 60;
    rt->mouse_y = 364 + 2 * 36 + 12; /* Load */
    rt->mouse_clicked = 1;
    rt->frame_dirty = 1;
    ai6_ui_update_and_draw(rt, 0.016f);
    CHECK(rt->mode == AI6_MODE_SAVE_LOAD, "Sidebar switched Config -> Load");
    CHECK(rt->sl_from_title == 0, "In-game sidebar Load keeps sl_from_title == 0");

    ai6_runtime_destroy(rt);
    rm_rf_tmp(gdir);
    rm_rf_tmp(sdir);
    printf("[PASS] AI6-02: sidebar modal guards & sl_from_title lifecycle\n");
}

/* AI6-03: ckpt_savedata cleared on return_title, AI6_VM_DONE, SC 28 sub 7, and synced on SC 28 sub 1 */
static void test_ai6_03_ckpt_savedata_lifecycle(void) {
    char gdir[128], sdir[128];
    CHECK(make_temp_pair(gdir, sdir) == 0, "make_temp_pair for AI6-03");

    /* main.mes: just emits text and ends */
    ByteBuilder main_s;
    memset(&main_s, 0, sizeof(main_s));
    bb_le32(&main_s, 0u);
    bb_text(&main_s, "title");
    bb_u8(&main_s, 0x00);

    /* end_only.mes: immediately OP_END -> AI6_VM_DONE */
    ByteBuilder end_s;
    memset(&end_s, 0, sizeof(end_s));
    bb_le32(&end_s, 0u);
    bb_u8(&end_s, 0x00);

    /* sc28_clear.mes: SC 28 sub 7 (ClearAll) then text */
    ByteBuilder clr_s;
    memset(&clr_s, 0, sizeof(clr_s));
    bb_le32(&clr_s, 0u);
    bb_push_int(&clr_s, 7);
    bb_push_int(&clr_s, 28);
    bb_u8(&clr_s, 0x18);
    bb_text(&clr_s, "cleared");
    bb_u8(&clr_s, 0x00);

    /* sc28_read2.mes: SC 28 sub 1 (Read slot 2) then text */
    ByteBuilder rd2_s;
    memset(&rd2_s, 0, sizeof(rd2_s));
    bb_le32(&rd2_s, 0u);
    bb_push_int(&rd2_s, 2);
    bb_push_int(&rd2_s, 1);
    bb_push_int(&rd2_s, 28);
    bb_u8(&rd2_s, 0x18);
    bb_text(&rd2_s, "read2");
    bb_u8(&rd2_s, 0x00);

    /* sc28_read99.mes: SC 28 sub 1 (Read missing slot 99) then text */
    ByteBuilder rd99_s;
    memset(&rd99_s, 0, sizeof(rd99_s));
    bb_le32(&rd99_s, 0u);
    bb_push_int(&rd99_s, 99);
    bb_push_int(&rd99_s, 1);
    bb_push_int(&rd99_s, 28);
    bb_u8(&rd99_s, 0x18);
    bb_text(&rd99_s, "read99");
    bb_u8(&rd99_s, 0x00);

    char p[256];
    snprintf(p, sizeof(p), "%s/main.mes", gdir);       CHECK(write_file_bytes(p, main_s.buf, main_s.len) == 0, "w main");
    snprintf(p, sizeof(p), "%s/end_only.mes", gdir);   CHECK(write_file_bytes(p, end_s.buf, end_s.len) == 0, "w end");
    snprintf(p, sizeof(p), "%s/sc28_clear.mes", gdir); CHECK(write_file_bytes(p, clr_s.buf, clr_s.len) == 0, "w clr");
    snprintf(p, sizeof(p), "%s/sc28_read2.mes", gdir); CHECK(write_file_bytes(p, rd2_s.buf, rd2_s.len) == 0, "w rd2");
    snprintf(p, sizeof(p), "%s/sc28_read99.mes", gdir);CHECK(write_file_bytes(p, rd99_s.buf, rd99_s.len) == 0, "w rd99");

    Ai6Runtime *rt = ai6_runtime_create(gdir, sdir, "", AI6_ENC_CP932, 1);
    CHECK(rt != NULL, "ai6_runtime_create for AI6-03");

    Ai6Value stale_v = ai6_val_int(1234);
    Ai6Value slot2_v = ai6_val_int(5678);

    /* 1. ai6_runtime_return_title clears savedata & ckpt_savedata */
    ai6_savedata_set(&rt->savedata, 1u, 1u, &stale_v, 1u);
    ai6_savedata_set(&rt->ckpt_savedata, 1u, 1u, &stale_v, 1u);
    ai6_runtime_return_title(rt);
    CHECK(rt->savedata.count == 0, "return_title cleared savedata");
    CHECK(rt->ckpt_savedata.count == 0, "return_title cleared ckpt_savedata");

    /* 2. AI6_VM_DONE clears savedata & ckpt_savedata */
    int end_mod = ai6_runtime_load_script(rt, "end_only.mes");
    CHECK(end_mod >= 0, "load end_only.mes");
    ai6_vm_start(rt->vm, end_mod);
    rt->mode = AI6_MODE_RUNNING;
    ai6_savedata_set(&rt->savedata, 1u, 1u, &stale_v, 1u);
    ai6_savedata_set(&rt->ckpt_savedata, 1u, 1u, &stale_v, 1u);
    ai6_runtime_step_vm(rt);
    CHECK(rt->savedata.count == 0, "AI6_VM_DONE cleared savedata");
    CHECK(rt->ckpt_savedata.count == 0, "AI6_VM_DONE cleared ckpt_savedata");

    /* 3. SC 28 sub 7 (ClearAll) clears both savedata & ckpt_savedata */
    int clr_mod = ai6_runtime_load_script(rt, "sc28_clear.mes");
    CHECK(clr_mod >= 0, "load sc28_clear.mes");
    ai6_vm_start(rt->vm, clr_mod);
    rt->mode = AI6_MODE_RUNNING;
    ai6_savedata_set(&rt->savedata, 1u, 1u, &stale_v, 1u);
    ai6_savedata_set(&rt->ckpt_savedata, 1u, 1u, &stale_v, 1u);
    ai6_runtime_step_vm(rt);
    CHECK(rt->savedata.count == 0, "SC 28 sub 7 cleared savedata");
    CHECK(rt->ckpt_savedata.count == 0, "SC 28 sub 7 cleared ckpt_savedata");

    /* 4. SC 28 sub 1 (Read slot 2) syncs ckpt_savedata; missing slot 99 clears ckpt_savedata */
    Ai6SaveData sd_disk;
    ai6_savedata_init(&sd_disk);
    ai6_savedata_set(&sd_disk, 2u, 7u, &slot2_v, 1u);
    CHECK(ai6_savedata_write(sdir, 2, &sd_disk) == 0, "write SaveData002.dat");
    ai6_savedata_free(&sd_disk);

    int rd2_mod = ai6_runtime_load_script(rt, "sc28_read2.mes");
    CHECK(rd2_mod >= 0, "load sc28_read2.mes");
    ai6_vm_start(rt->vm, rd2_mod);
    rt->mode = AI6_MODE_RUNNING;
    ai6_savedata_set(&rt->ckpt_savedata, 1u, 1u, &stale_v, 1u);
    ai6_runtime_step_vm(rt);
    CHECK(ai6_savedata_get(&rt->ckpt_savedata, 1u, 1u) == NULL, "SC 28 sub 1 evicted stale ckpt record");
    const Ai6SaveDataEntry *e2 = ai6_savedata_get(&rt->ckpt_savedata, 2u, 7u);
    CHECK(e2 != NULL && e2->val_count == 1u && e2->vals[0].number == 5678, "SC 28 sub 1 synced ckpt_savedata");

    int rd99_mod = ai6_runtime_load_script(rt, "sc28_read99.mes");
    CHECK(rd99_mod >= 0, "load sc28_read99.mes");
    ai6_vm_start(rt->vm, rd99_mod);
    rt->mode = AI6_MODE_RUNNING;
    ai6_runtime_step_vm(rt);
    CHECK(rt->savedata.count == 0, "SC 28 sub 1 missing slot cleared savedata");
    CHECK(rt->ckpt_savedata.count == 0, "SC 28 sub 1 missing slot cleared ckpt_savedata");

    ai6_runtime_destroy(rt);
    rm_rf_tmp(gdir);
    rm_rf_tmp(sdir);
    printf("[PASS] AI6-03: ckpt_savedata lifecycle across resets and SC 28\n");
}

/* AI6-04: ai6_save_write_range must NOT append AI6E trailer to raw PC saves, while preserving native & FLAG000 */
static void test_ai6_04_save_write_range_trailer(void) {
    char sdir[128];
    snprintf(sdir, sizeof(sdir), "/tmp/ai6-regtest-save04-XXXXXX");
    CHECK(mkdtemp(sdir) != NULL, "mkdtemp for AI6-04");

    Ai6Vm *vm = ai6_vm_create();
    CHECK(vm != NULL, "ai6_vm_create");

    /* 1. Raw PC save in slot 1 */
    uint8_t init_bytes[64];
    memset(init_bytes, 0, sizeof(init_bytes));
    init_bytes[5] = 0xAA;
    CHECK(write_raw_pc_flag(sdir, 1, "stage01.mes", 3u, init_bytes, sizeof(init_bytes)) == 0,
          "write raw PC FLAG001");

    Ai6Vm *rd = ai6_vm_create();
    Ai6SaveExtV3 ext;
    char sname[260] = "", bg[128] = "", bgm[64] = "";
    CHECK(ai6_save_read_flag_v3(sdir, 1, rd, sname, sizeof(sname), bg, sizeof(bg),
                                bgm, sizeof(bgm), NULL, 0, NULL, &ext, 0) == 0, "read raw PC FLAG001");
    CHECK(ext.has_ai6e_trailer == 0, "raw PC FLAG001 initially has no AI6E trailer");
    ai6_save_ext_free(&ext);

    /* Update bytes[10..14] via ai6_save_write_range (SC 14 sub 7) */
    vm->bytes[10] = 11; vm->bytes[11] = 22; vm->bytes[12] = 33;
    CHECK(ai6_save_write_range(sdir, 1, vm, 7, 10, 3) == 0, "write_range on raw PC slot 1");

    CHECK(ai6_save_read_flag_v3(sdir, 1, rd, sname, sizeof(sname), bg, sizeof(bg),
                                bgm, sizeof(bgm), NULL, 0, NULL, &ext, 0) == 0, "re-read raw PC FLAG001");
    CHECK(ext.has_ai6e_trailer == 0, "raw PC FLAG001 STILL has no AI6E trailer after write_range");
    CHECK(rd->bytes[5] == 0xAA && rd->bytes[10] == 11 && rd->bytes[11] == 22 && rd->bytes[12] == 33,
          "raw PC FLAG001 preserved old bytes and wrote updated range");
    ai6_save_ext_free(&ext);

    /* 2. Non-existent slot 2 written via ai6_save_write_range must NOT get an empty AI6E trailer */
    CHECK(ai6_save_write_range(sdir, 2, vm, 7, 10, 3) == 0, "write_range on new slot 2");
    CHECK(ai6_save_read_flag_v3(sdir, 2, rd, sname, sizeof(sname), bg, sizeof(bg),
                                bgm, sizeof(bgm), NULL, 0, NULL, &ext, 0) == 0, "read new slot 2");
    CHECK(ext.has_ai6e_trailer == 0, "new range-written slot 2 has no AI6E trailer");
    ai6_save_ext_free(&ext);

    /* 3. Native save in slot 3 MUST retain its AI6E trailer + metadata after write_range */
    Ai6SaveExtV3 nat_ext;
    memset(&nat_ext, 0, sizeof(nat_ext));
    nat_ext.ch.expr_bank = -1;
    nat_ext.ch.expr_cell = -1;
    nat_ext.sprite_count = 1;
    nat_ext.sprites[0].slot_idx = 2;
    nat_ext.sprites[0].visible = 1;
    snprintf(nat_ext.sprites[0].name, sizeof(nat_ext.sprites[0].name), "hero.rmt");
    CHECK(ai6_save_write_flag_v3(sdir, 3, vm, "stage02.mes", 7u, "ev01.rmt", "bgm01.ogg", &nat_ext) == 0,
          "write native FLAG003");
    vm->bytes[15] = 0x55;
    CHECK(ai6_save_write_range(sdir, 3, vm, 7, 15, 1) == 0, "write_range on native slot 3");
    CHECK(ai6_save_read_flag_v3(sdir, 3, rd, sname, sizeof(sname), bg, sizeof(bg),
                                bgm, sizeof(bgm), NULL, 0, NULL, &ext, 0) == 0, "re-read native slot 3");
    CHECK(ext.has_ai6e_trailer == 1, "native FLAG003 preserved AI6E trailer");
    CHECK(strcmp(bg, "ev01.rmt") == 0 && strcmp(bgm, "bgm01.ogg") == 0, "native FLAG003 preserved bg/bgm");
    CHECK(ext.sprite_count == 1 && strcmp(ext.sprites[0].name, "hero.rmt") == 0, "native FLAG003 preserved sprite");
    CHECK(rd->bytes[15] == 0x55, "native FLAG003 updated byte range");
    ai6_save_ext_free(&ext);

    /* 4. FLAG000 (slot 0) MUST preserve gwords/gdwords AI6E trailer behavior identically */
    vm->gwords[5] = 0x1234u;
    vm->gword_count = 10u;
    vm->gdwords[3] = 0xDEADBEEFu;
    vm->gdword_count = 8u;
    vm->words[2] = 0x7777u;
    CHECK(ai6_save_write_global(sdir, vm) == 0, "write FLAG000");
    vm->words[2] = 0x8888u;
    CHECK(ai6_save_write_range(sdir, 0, vm, 8, 2, 1) == 0, "write_range on FLAG000");
    CHECK(ai6_save_read_flag_v3(sdir, 0, rd, sname, sizeof(sname), bg, sizeof(bg),
                                bgm, sizeof(bgm), NULL, 0, NULL, &ext, 0) == 0, "re-read FLAG000");
    CHECK(ext.has_ai6e_trailer == 1, "FLAG000 kept AI6E trailer for gwords/gdwords");
    CHECK(rd->words[2] == 0x8888u && rd->gwords[5] == 0x1234u && rd->gdwords[3] == 0xDEADBEEFu,
          "FLAG000 preserved gwords/gdwords and updated words range");
    ai6_save_ext_free(&ext);

    ai6_vm_destroy(rd);
    ai6_vm_destroy(vm);
    rm_rf_tmp(sdir);
    printf("[PASS] AI6-04: ai6_save_write_range trailer preservation\n");
}

/* AI6-05: k2_cg_read_tab & k2_cg_read_group 32-bit size_t overflow defense */
static void test_ai6_05_k2_cglist_overflow(void) {
    char gdir[128], sdir[128];
    CHECK(make_temp_pair(gdir, sdir) == 0, "make_temp_pair for AI6-05");

    ByteBuilder main_s;
    memset(&main_s, 0, sizeof(main_s));
    bb_le32(&main_s, 0u);
    bb_text(&main_s, "kawa2");
    bb_u8(&main_s, 0x00);

    char p[256];
    snprintf(p, sizeof(p), "%s/main.mes", gdir);
    CHECK(write_file_bytes(p, main_s.buf, main_s.len) == 0, "write main.mes");

    Ai6Runtime *rt = ai6_runtime_create(gdir, sdir, "", AI6_ENC_CP932, 1);
    CHECK(rt != NULL, "ai6_runtime_create for AI6-05");

    /* Craft a 64-byte cglist.dat with wrapping offsets (0xFFFFFFFE, 0xFFFFFFFF, 0xFFFFFFFD) */
    uint8_t *cglist = (uint8_t *)calloc(1, 64);
    CHECK(cglist != NULL, "alloc crafted cglist");
    /* Tab 0: off = 0xFFFFFFFE (would wrap 32-bit off+2 -> 0) */
    cglist[0] = 0xFE; cglist[1] = 0xFF; cglist[2] = 0xFF; cglist[3] = 0xFF;
    /* Tab 1: off = 0xFFFFFFFF (would wrap 32-bit off+2 -> 1) */
    cglist[4] = 0xFF; cglist[5] = 0xFF; cglist[6] = 0xFF; cglist[7] = 0xFF;
    /* Tab 2: valid tab at off = 28 with 2 groups whose goffs are 0xFFFFFFFD and 0xFFFFFFFE */
    cglist[8] = 28;
    cglist[28] = 1; /* pages */
    cglist[29] = 2; /* groups */
    /* group 0 goff = 0xFFFFFFFD (would wrap 32-bit goff+3 -> 0) */
    cglist[30] = 0xFD; cglist[31] = 0xFF; cglist[32] = 0xFF; cglist[33] = 0xFF;
    /* group 1 goff = 0xFFFFFFFE (would wrap 32-bit goff+3 -> 1) */
    cglist[34] = 0xFE; cglist[35] = 0xFF; cglist[36] = 0xFF; cglist[37] = 0xFF;
    /* Tab 3: valid tab at off = 40 with 1 group at off = 56 whose vc = 50 (56+3+300 > 64) */
    cglist[12] = 40;
    cglist[40] = 1; /* pages */
    cglist[41] = 1; /* groups */
    cglist[42] = 56;
    cglist[56] = 0x01; cglist[57] = 0x00; /* hdr != 0xFFFF */
    cglist[58] = 50; /* vc = 50 -> overflows 64-byte buffer */
    /* Tabs 4..6: point out of bounds */
    cglist[16] = 0xF0; cglist[17] = 0xFF; cglist[18] = 0xFF; cglist[19] = 0xFF;
    cglist[20] = 0xFF; cglist[21] = 0xFF; cglist[22] = 0xFF; cglist[23] = 0xFF;
    cglist[24] = 0xFE; cglist[25] = 0xFF; cglist[26] = 0xFF; cglist[27] = 0xFF;

    rt->profile = AI6_PROFILE_KAWA2;
    rt->k2_cglist = cglist;
    rt->k2_cglist_sz = 64u;
    rt->mode = AI6_MODE_CG_GALLERY;

    for (int t = 0; t < 7; t++) {
        rt->k2_cg_tab = t;
        rt->k2_cg_page = 0;
        rt->frame_dirty = 1;
        ai6_ui_update_and_draw(rt, 0.016f);
    }

    ai6_runtime_destroy(rt); /* frees rt->k2_cglist */
    rm_rf_tmp(gdir);
    rm_rf_tmp(sdir);
    printf("[PASS] AI6-05: k2_cg_read_tab/group 64-bit bounds checks\n");
}

/* AI6-06: Stale ui_confirm_kind reset on load/return_title and all 6 AI6_MODE_CONFIRM_EXIT entry sites */
static void test_ai6_06_ui_confirm_kind_reset(void) {
    char gdir[128], sdir[128];
    CHECK(make_temp_pair(gdir, sdir) == 0, "make_temp_pair for AI6-06");

    ByteBuilder main_s;
    memset(&main_s, 0, sizeof(main_s));
    bb_le32(&main_s, 0u);
    bb_text(&main_s, "hi");
    bb_u8(&main_s, 0x00);

    /* stage01.mes with 1 checkpoint so we can save/load slot 1 */
    ByteBuilder stage_s;
    memset(&stage_s, 0, sizeof(stage_s));
    bb_le32(&stage_s, 1u);
    bb_le32(&stage_s, 0u); /* ckpt 0 -> ip 0 */
    bb_u8(&stage_s, 0x19);
    bb_be32(&stage_s, 0u);
    bb_text(&stage_s, "in stage");
    bb_u8(&stage_s, 0x00);

    /* sc31_3.mes: SC 31 sub 3 (Biniku / Common Basic Exit confirm) */
    ByteBuilder sc3_s;
    memset(&sc3_s, 0, sizeof(sc3_s));
    bb_le32(&sc3_s, 0u);
    bb_push_int(&sc3_s, 3);
    bb_push_int(&sc3_s, 31);
    bb_u8(&sc3_s, 0x18);
    bb_u8(&sc3_s, 0x00);

    /* sc31_26.mes: SC 31 sub 26 (Words Worth Exit confirm) */
    ByteBuilder sc26_s;
    memset(&sc26_s, 0, sizeof(sc26_s));
    bb_le32(&sc26_s, 0u);
    bb_push_int(&sc26_s, 26);
    bb_push_int(&sc26_s, 31);
    bb_u8(&sc26_s, 0x18);
    bb_u8(&sc26_s, 0x00);

    char p[256];
    snprintf(p, sizeof(p), "%s/main.mes", gdir);    CHECK(write_file_bytes(p, main_s.buf, main_s.len) == 0, "w main");
    snprintf(p, sizeof(p), "%s/stage01.mes", gdir); CHECK(write_file_bytes(p, stage_s.buf, stage_s.len) == 0, "w stage");
    snprintf(p, sizeof(p), "%s/sc31_3.mes", gdir);  CHECK(write_file_bytes(p, sc3_s.buf, sc3_s.len) == 0, "w sc3");
    snprintf(p, sizeof(p), "%s/sc31_26.mes", gdir); CHECK(write_file_bytes(p, sc26_s.buf, sc26_s.len) == 0, "w sc26");

    Ai6Runtime *rt = ai6_runtime_create(gdir, sdir, "", AI6_ENC_CP932, 1);
    CHECK(rt != NULL, "ai6_runtime_create for AI6-06");

    /* 1. ai6_runtime_return_title resets stale ui_confirm_kind */
    rt->ui_confirm_kind = 1;
    ai6_runtime_return_title(rt);
    CHECK(rt->ui_confirm_kind == 0, "return_title reset ui_confirm_kind");

    /* 2. ai6_runtime_load_slot resets stale ui_confirm_kind */
    int st_mod = ai6_runtime_load_script(rt, "stage01.mes");
    CHECK(st_mod >= 0, "load stage01.mes");
    ai6_vm_start(rt->vm, st_mod);
    rt->mode = AI6_MODE_RUNNING;
    ai6_runtime_step_vm(rt);
    CHECK(ai6_runtime_save_slot(rt, 1) == 0, "save slot 1");
    rt->ui_confirm_kind = 1;
    CHECK(ai6_runtime_load_slot(rt, 1) == 0, "load slot 1");
    CHECK(rt->ui_confirm_kind == 0, "load_slot reset ui_confirm_kind");

    /* 3. SC 31 sub 3 (Biniku) */
    int m3 = ai6_runtime_load_script(rt, "sc31_3.mes");
    CHECK(m3 >= 0, "load sc31_3.mes");
    rt->profile = AI6_PROFILE_BINIKU;
    rt->ui_confirm_kind = 1;
    rt->ui_confirm_hover = 0;
    ai6_vm_start(rt->vm, m3);
    rt->mode = AI6_MODE_RUNNING;
    ai6_runtime_step_vm(rt);
    CHECK(rt->mode == AI6_MODE_CONFIRM_EXIT && rt->ui_confirm_kind == 0 && rt->ui_confirm_hover == 1,
          "Biniku SC 31 sub 3 resets ui_confirm_kind=0 and hover=1");

    /* 4. SC 31 sub 3 (Common Basic / Kawa2) */
    rt->profile = AI6_PROFILE_KAWA2;
    rt->ui_confirm_kind = 1;
    rt->ui_confirm_hover = 0;
    ai6_vm_start(rt->vm, m3);
    rt->mode = AI6_MODE_RUNNING;
    ai6_runtime_step_vm(rt);
    CHECK(rt->mode == AI6_MODE_CONFIRM_EXIT && rt->ui_confirm_kind == 0 && rt->ui_confirm_hover == 1,
          "Common Basic SC 31 sub 3 resets ui_confirm_kind=0 and hover=1");

    /* 5. SC 31 sub 26 (Words Worth) */
    int m26 = ai6_runtime_load_script(rt, "sc31_26.mes");
    CHECK(m26 >= 0, "load sc31_26.mes");
    rt->profile = AI6_PROFILE_WORDS_WORTH;
    rt->ui_confirm_kind = 1;
    rt->ui_confirm_hover = 0;
    ai6_vm_start(rt->vm, m26);
    rt->mode = AI6_MODE_RUNNING;
    ai6_runtime_step_vm(rt);
    CHECK(rt->mode == AI6_MODE_CONFIRM_EXIT && rt->ui_confirm_kind == 0 && rt->ui_confirm_hover == 1,
          "Words Worth SC 31 sub 26 resets ui_confirm_kind=0 and hover=1");

    /* 6. Kawa2 Title Quit (chosen == 3) */
    rt->profile = AI6_PROFILE_KAWA2;
    rt->kawa2_title_mode = 0;
    rt->title_subpage = 0;
    rt->title_hover = 3;
    rt->mode = AI6_MODE_TITLE;
    rt->ui_confirm_kind = 1;
    rt->ui_confirm_hover = 0;
    rt->key_enter = 1;
    rt->frame_dirty = 1;
    ai6_ui_update_and_draw(rt, 0.016f);
    CHECK(rt->mode == AI6_MODE_CONFIRM_EXIT && rt->ui_confirm_kind == 0 && rt->ui_confirm_hover == 1,
          "Kawa2 Title Quit resets ui_confirm_kind=0 and hover=1");

    /* 7. Otto Top Title Quit (sg == 0, chosen == 3) */
    rt->profile = AI6_PROFILE_OTTO;
    rt->title_is_omake = 0;
    rt->vm->bytes[4095] = 0;
    rt->title_hover = 3;
    rt->mode = AI6_MODE_TITLE;
    rt->ui_confirm_kind = 1;
    rt->ui_confirm_hover = 0;
    rt->key_enter = 1;
    rt->frame_dirty = 1;
    ai6_ui_update_and_draw(rt, 0.016f);
    CHECK(rt->mode == AI6_MODE_CONFIRM_EXIT && rt->ui_confirm_kind == 0 && rt->ui_confirm_hover == 1,
          "Otto Top Title Quit resets ui_confirm_kind=0 and hover=1");

    /* 8. Otto Sub-game Title Quit (sg == 1, chosen == 4) + confirm Yes actually sets AI6_MODE_QUIT */
    rt->vm->bytes[4095] = 1;
    rt->title_hover = 4;
    rt->mode = AI6_MODE_TITLE;
    rt->ui_confirm_kind = 1;
    rt->ui_confirm_hover = 0;
    rt->key_enter = 1;
    rt->frame_dirty = 1;
    ai6_ui_update_and_draw(rt, 0.016f);
    CHECK(rt->mode == AI6_MODE_CONFIRM_EXIT && rt->ui_confirm_kind == 0 && rt->ui_confirm_hover == 1,
          "Otto Sub-game Title Quit resets ui_confirm_kind=0 and hover=1");

    /* Confirm Yes (left arrow -> hover 0, then enter) -> must enter AI6_MODE_QUIT, NOT return to title! */
    rt->key_left = 1;
    rt->key_enter = 1;
    rt->frame_dirty = 1;
    ai6_ui_update_and_draw(rt, 0.016f);
    CHECK(rt->mode == AI6_MODE_QUIT, "Confirming Quit exits game instead of returning to title");

    ai6_runtime_destroy(rt);
    rm_rf_tmp(gdir);
    rm_rf_tmp(sdir);
    printf("[PASS] AI6-06: ui_confirm_kind reset on all exit paths\n");
}

static void test_ai6_07_font_cjk_selection(void) {
    const char *latin_path = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
    if (access(latin_path, R_OK) == 0) {
        Ai6Font *latin = ai6_font_create_for_encoding(latin_path, AI6_ENC_UTF8);
        CHECK(latin != NULL, "Explicit Latin font should still open");
        CHECK(ai6_font_renders_cjk(latin) == 0, "Latin-only DejaVuSans must report renders_cjk=0");
        ai6_font_destroy(latin);
    }

    static const char *cjk_candidates[] = {
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
        NULL
    };
    const char *cjk_path = NULL;
    for (int i = 0; cjk_candidates[i]; i++) {
        if (access(cjk_candidates[i], R_OK) == 0) {
            cjk_path = cjk_candidates[i];
            break;
        }
    }

    if (cjk_path) {
        Ai6Font *cjk = ai6_font_create_for_encoding(cjk_path, AI6_ENC_CP936);
        CHECK(cjk != NULL, "Explicit CJK font must open with CP936 preference");
        CHECK(ai6_font_renders_cjk(cjk) == 1, "CJK font must report renders_cjk=1");

        Ai6Image canvas;
        memset(&canvas, 0, sizeof(canvas));
        CHECK(ai6_image_alloc(&canvas, 320, 64) == 0, "Allocate canvas for CJK font draw");
        memset(canvas.bgra, 0, (size_t)canvas.w * (size_t)canvas.h * 4u);
        ai6_font_set_size(cjk, 20);
        ai6_font_draw_text(cjk, &canvas, 8, 8, 304, 24,
                           "主人公の名前 / 主角姓名 遗作", AI6_ENC_UTF8, 255, 255, 255, 0);
        size_t lit = 0;
        for (size_t i = 0; i < (size_t)canvas.w * (size_t)canvas.h; i++) {
            if (canvas.bgra[i * 4u + 0] || canvas.bgra[i * 4u + 1] || canvas.bgra[i * 4u + 2]) lit++;
        }
        CHECK(lit > 100, "Rendered CJK text must produce visible non-empty pixels");
        ai6_image_free(&canvas);
        ai6_font_destroy(cjk);

        /* Fallback with NULL or missing path must pick a CJK-capable system font */
        Ai6Font *fb = ai6_font_create_for_encoding("/nonexistent/elfhub_missing.ttc", AI6_ENC_UTF8);
        CHECK(fb != NULL, "Fallback font must open when explicit path is missing");
        CHECK(ai6_font_renders_cjk(fb) == 1, "Fallback font must prefer CJK over Latin-only");
        ai6_font_destroy(fb);
    }

    printf("[PASS] AI6-07: CJK font probe and fallback selection%s\n",
           cjk_path ? " (with system CJK font)" : " (Latin-only host)");
}

/* Helper: write an uncompressed AI6WIN BE32 272-byte archive */
typedef struct {
    const char    *name;
    const uint8_t *data;
    size_t         len;
} TestArcItem;

static int write_ai6_be32_arc(const char *path, const TestArcItem *items, uint32_t count) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    uint8_t hdr[4];
    hdr[0] = (uint8_t)(count & 0xFFu);
    hdr[1] = (uint8_t)((count >> 8) & 0xFFu);
    hdr[2] = (uint8_t)((count >> 16) & 0xFFu);
    hdr[3] = (uint8_t)((count >> 24) & 0xFFu);
    if (fwrite(hdr, 1, 4, fp) != 4) { fclose(fp); return -1; }

    uint32_t data_off = 4u + count * 272u;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t rec[272];
        memset(rec, 0, sizeof(rec));
        size_t nl = strlen(items[i].name);
        if (nl > 259u) nl = 259u;
        for (size_t k = 0; k < nl; k++) {
            uint8_t key = (uint8_t)(nl + 1u - k);
            rec[k] = (uint8_t)((uint8_t)items[i].name[k] ^ key);
        }
        uint32_t sz = (uint32_t)items[i].len;
        /* BE32 packed, BE32 size, BE32 offset */
        rec[260] = (uint8_t)(sz >> 24); rec[261] = (uint8_t)(sz >> 16);
        rec[262] = (uint8_t)(sz >> 8);  rec[263] = (uint8_t)(sz);
        rec[264] = (uint8_t)(sz >> 24); rec[265] = (uint8_t)(sz >> 16);
        rec[266] = (uint8_t)(sz >> 8);  rec[267] = (uint8_t)(sz);
        rec[268] = (uint8_t)(data_off >> 24); rec[269] = (uint8_t)(data_off >> 16);
        rec[270] = (uint8_t)(data_off >> 8);  rec[271] = (uint8_t)(data_off);
        if (fwrite(rec, 1, sizeof(rec), fp) != sizeof(rec)) { fclose(fp); return -1; }
        data_off += sz;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (items[i].len > 0 && fwrite(items[i].data, 1, items[i].len, fp) != items[i].len) {
            fclose(fp);
            return -1;
        }
    }
    return fclose(fp) == 0 ? 0 : -1;
}

static void build_text_script(ByteBuilder *b, const char *text) {
    memset(b, 0, sizeof(*b));
    bb_le32(b, 0u);
    bb_text(b, text);
    bb_u8(b, 0x00);
}

/* AI6-08: otto_no_mae waka/otto patch override priority, CN/AI patch arc auto-mount & INI rank */
static void test_ai6_08_otto_cn_patch_overrides(void) {
    /* Part 1: Flat otto_cn.arc overrides base mes.arc otto/stage01.mes, while waka-only patch does not bleed */
    char gdir[128], sdir[128], p[320];
    CHECK(make_temp_pair(gdir, sdir) == 0, "make_temp_pair for AI6-08 part 1");

    ByteBuilder start_s, waka_open, otto_base, otto_cn_flat, waka_only_patch;
    build_text_script(&start_s, "BOOT");
    build_text_script(&waka_open, "WAKA_JP");
    build_text_script(&otto_base, "OTTO_JP_BASE");
    build_text_script(&otto_cn_flat, "OTTO_CN_PATCHED");
    build_text_script(&waka_only_patch, "WAKA_CN_ONLY");

    /* Base mes.arc has waka/open.mes and otto/stage01.mes (dual-pack layout) */
    TestArcItem base_items[3] = {
        { "start.mes", start_s.buf, start_s.len },
        { "waka/open.mes", waka_open.buf, waka_open.len },
        { "otto/stage01.mes", otto_base.buf, otto_base.len }
    };
    snprintf(p, sizeof(p), "%s/mes.arc", gdir);
    CHECK(write_ai6_be32_arc(p, base_items, 3) == 0, "write base mes.arc");

    /* Custom CN patch archive NOT in old hardcoded k_patch_arcs: otto_cn.arc with flat stage01.mes */
    TestArcItem cn_items[1] = {
        { "stage01.mes", otto_cn_flat.buf, otto_cn_flat.len }
    };
    snprintf(p, sizeof(p), "%s/otto_cn.arc", gdir);
    CHECK(write_ai6_be32_arc(p, cn_items, 1) == 0, "write otto_cn.arc");

    /* Secondary patch_cn.arc containing ONLY waka/stage02.mes must NOT bleed into otto/stage02.mes */
    TestArcItem base2_items[4] = {
        { "start.mes", start_s.buf, start_s.len },
        { "waka/open.mes", waka_open.buf, waka_open.len },
        { "otto/stage01.mes", otto_base.buf, otto_base.len },
        { "otto/stage02.mes", otto_base.buf, otto_base.len }
    };
    snprintf(p, sizeof(p), "%s/mes.arc", gdir);
    CHECK(write_ai6_be32_arc(p, base2_items, 4) == 0, "rewrite base mes.arc with stage02");

    TestArcItem waka_patch_items[1] = {
        { "waka/stage02.mes", waka_only_patch.buf, waka_only_patch.len }
    };
    snprintf(p, sizeof(p), "%s/patch_cn.arc", gdir);
    CHECK(write_ai6_be32_arc(p, waka_patch_items, 1) == 0, "write patch_cn.arc");

    /* Base AI6Win.ini + custom non-AI6Win CN INI (otto_cn.ini) which must outrank AI6Win.ini */
    const char *base_ini = "[Script]\nFile=mes.arc\nEncode=0\nCodePage=932\n";
    snprintf(p, sizeof(p), "%s/AI6Win.ini", gdir);
    CHECK(write_file_bytes(p, (const uint8_t *)base_ini, strlen(base_ini)) == 0, "write AI6Win.ini");
    const char *cn_ini = "[Script]\nCodePage=936\n";
    snprintf(p, sizeof(p), "%s/otto_cn.ini", gdir);
    CHECK(write_file_bytes(p, (const uint8_t *)cn_ini, strlen(cn_ini)) == 0, "write otto_cn.ini");

    Ai6Runtime *rt = ai6_runtime_create_ex(gdir, sdir, "", AI6_ENC_AUTO, 1, "otto_no_mae", 800, 600);
    CHECK(rt != NULL, "ai6_runtime_create_ex for otto_no_mae");
    CHECK(rt->profile == AI6_PROFILE_OTTO, "detected AI6_PROFILE_OTTO");
    CHECK(rt->encoding == AI6_ENC_CP936, "otto_cn.ini CodePage=936 must override AI6Win.ini CodePage=932");
    CHECK(rt->patch_arc_count >= 2, "both otto_cn.arc and patch_cn.arc auto-mounted in patch_arcs");

    /* Select otto sub-game (bytes[4095] = 2) and load stage01.mes -> must load flat otto_cn.arc */
    rt->vm->bytes[4095] = 2;
    int m1 = ai6_runtime_load_script(rt, "stage01.mes");
    CHECK(m1 >= 0, "load otto stage01.mes");
    rt->cur_text_len = 0;
    rt->cur_text[0] = 0;
    rt->mode = AI6_MODE_RUNNING;
    CHECK(ai6_vm_start(rt->vm, m1) == 0, "start otto stage01.mes");
    ai6_runtime_step_vm(rt);
    CHECK(strcmp(rt->cur_text, "OTTO_CN_PATCHED") == 0,
          "flat otto_cn.arc stage01.mes must override base mes.arc otto/stage01.mes");

    /* Load stage02.mes under otto: patch_cn.arc only has waka/stage02.mes -> must load base otto/stage02.mes */
    int m2 = ai6_runtime_load_script(rt, "stage02.mes");
    CHECK(m2 >= 0, "load otto stage02.mes");
    rt->cur_text_len = 0;
    rt->cur_text[0] = 0;
    rt->mode = AI6_MODE_RUNNING;
    CHECK(ai6_vm_start(rt->vm, m2) == 0, "start otto stage02.mes");
    ai6_runtime_step_vm(rt);
    CHECK(strcmp(rt->cur_text, "OTTO_JP_BASE") == 0,
          "waka/stage02.mes in patch_cn.arc must NOT bleed into otto/stage02.mes");

    /* Switch to waka (bytes[4095] = 1) and load stage02.mes -> must load patch_cn.arc waka/stage02.mes */
    rt->vm->bytes[4095] = 1;
    int m3 = ai6_runtime_load_script(rt, "stage02.mes");
    CHECK(m3 >= 0, "load waka stage02.mes");
    rt->cur_text_len = 0;
    rt->cur_text[0] = 0;
    rt->mode = AI6_MODE_RUNNING;
    CHECK(ai6_vm_start(rt->vm, m3) == 0, "start waka stage02.mes");
    ai6_runtime_step_vm(rt);
    CHECK(strcmp(rt->cur_text, "WAKA_CN_ONLY") == 0,
          "waka/stage02.mes in patch_cn.arc must override when playing waka");

    /* Loose patch/otto/stage03.mes override directory test */
    char patch_dir[256], patch_otto[300];
    snprintf(patch_dir, sizeof(patch_dir), "%s/patch", gdir);
    mkdir(patch_dir, 0755);
    snprintf(patch_otto, sizeof(patch_otto), "%s/otto", patch_dir);
    mkdir(patch_otto, 0755);
    ByteBuilder loose_s;
    build_text_script(&loose_s, "LOOSE_PATCH_CN");
    snprintf(p, sizeof(p), "%s/stage03.mes", patch_otto);
    CHECK(write_file_bytes(p, loose_s.buf, loose_s.len) == 0, "write patch/otto/stage03.mes");

    ai6_runtime_destroy(rt);
    rt = ai6_runtime_create_ex(gdir, sdir, "", AI6_ENC_AUTO, 1, "otto_no_mae", 800, 600);
    CHECK(rt != NULL, "recreate runtime with patch/ subdir");
    rt->vm->bytes[4095] = 2;
    int m4 = ai6_runtime_load_script(rt, "stage03.mes");
    CHECK(m4 >= 0, "load loose patch/otto/stage03.mes");
    rt->cur_text_len = 0;
    rt->cur_text[0] = 0;
    rt->mode = AI6_MODE_RUNNING;
    CHECK(ai6_vm_start(rt->vm, m4) == 0, "start stage03.mes");
    ai6_runtime_step_vm(rt);
    CHECK(strcmp(rt->cur_text, "LOOSE_PATCH_CN") == 0,
          "loose patch/otto/stage03.mes must load cleanly");

    ai6_runtime_destroy(rt);
    rm_rf_tmp(gdir);
    rm_rf_tmp(sdir);
    printf("[PASS] AI6-08: otto_no_mae patch overrides, CN arc auto-mount & INI rank\n");
}

/* AI6-09: UniversalInjectorFramework uif_config.json char substitution & external JSON translation tables */
static void test_ai6_09_uif_and_json_translations(void) {
    /* Part 1: uif_config.json SJIS-tunnel character substitution */
    char gdir[128], sdir[128], p[320];
    CHECK(make_temp_pair(gdir, sdir) == 0, "make_temp_pair for AI6-09 part 1");

    /* Shift-JIS bytes: 0x88 0x9F = '亜', 0x88 0xA0 = '唖' -> substituted to '你', '好' */
    const char sjis_tunnel[] = { (char)0x88, (char)0x9F, (char)0x88, (char)0xA0, '!', '\0' };
    ByteBuilder start_s;
    build_text_script(&start_s, sjis_tunnel);
    snprintf(p, sizeof(p), "%s/start.mes", gdir);
    CHECK(write_file_bytes(p, start_s.buf, start_s.len) == 0, "write uif start.mes");

    const char *uif_json =
        "{\n"
        "  \"character_substitution\": {\n"
        "    \"enable\": true,\n"
        "    \"source_characters\": \"\xE4\xBA\x9C\xE5\x94\x96\",\n"
        "    \"target_characters\": \"\xE4\xBD\xA0\xE5\xA5\xBD\"\n"
        "  }\n"
        "}\n";
    snprintf(p, sizeof(p), "%s/uif_config.json", gdir);
    CHECK(write_file_bytes(p, (const uint8_t *)uif_json, strlen(uif_json)) == 0, "write uif_config.json");

    Ai6Runtime *rt = ai6_runtime_create(gdir, sdir, "", AI6_ENC_AUTO, 1);
    CHECK(rt != NULL, "create runtime with uif_config.json");
    CHECK(rt->encoding == AI6_ENC_CP932, "uif_config.json must keep CP932 base encoding for SJIS tunnel");
    CHECK(rt->uif.has_charmap == 1, "uif_config.json charmap loaded");
    ai6_runtime_step_vm(rt);
    CHECK(rt->cur_text_enc == AI6_ENC_UTF8, "UIF-substituted text must be UTF-8");
    CHECK(strcmp(rt->cur_text, "\xE4\xBD\xA0\xE5\xA5\xBD!") == 0, "UIF tunnel decoded '亜唖!' -> '你好!'");
    ai6_runtime_destroy(rt);
    rm_rf_tmp(gdir);
    rm_rf_tmp(sdir);

    /* Part 2: External GalTransl / Hook JSON dictionary with speaker prefix split lookup */
    CHECK(make_temp_pair(gdir, sdir) == 0, "make_temp_pair for AI6-09 part 2");
    /* CP932 for "［千尋］：おはよう":
     * ［ = 81 6D, 千 = 90 E7, 尋 = 90 71, ］ = 81 6E, ： = 81 46,
     * お = 82 A8, は = 82 CD, よ = 82 E6, う = 82 A4 */
    const char sjis_line[] = {
        (char)0x81, (char)0x6D, (char)0x90, (char)0xE7, (char)0x90, (char)0x71,
        (char)0x81, (char)0x6E, (char)0x81, (char)0x46,
        (char)0x82, (char)0xA8, (char)0x82, (char)0xCD, (char)0x82, (char)0xE6, (char)0x82, (char)0xA4,
        '\0'
    };
    build_text_script(&start_s, sjis_line);
    snprintf(p, sizeof(p), "%s/start.mes", gdir);
    CHECK(write_file_bytes(p, start_s.buf, start_s.len) == 0, "write json-hook start.mes");

    char gt_dir[256];
    snprintf(gt_dir, sizeof(gt_dir), "%s/gt_output", gdir);
    mkdir(gt_dir, 0755);
    const char *gt_json =
        "[\n"
        "  {\n"
        "    \"ori_name\": \"\xE5\x8D\x83\xE5\xB0\x8B\",\n"
        "    \"name\": \"\xE5\x8D\x83\xE5\xAF\xBB\",\n"
        "    \"ori\": \"\xE3\x81\x8A\xE3\x81\xAF\xE3\x82\x88\xE3\x81\x86\",\n"
        "    \"message\": \"\xE6\x97\xA9\xE4\xB8\x8A\xE5\xA5\xBD\"\n"
        "  }\n"
        "]\n";
    snprintf(p, sizeof(p), "%s/scene01.json", gt_dir);
    CHECK(write_file_bytes(p, (const uint8_t *)gt_json, strlen(gt_json)) == 0, "write gt_output/scene01.json");

    rt = ai6_runtime_create(gdir, sdir, "", AI6_ENC_AUTO, 1);
    CHECK(rt != NULL, "create runtime with gt_output JSON");
    CHECK(rt->uif.has_textmap == 1, "gt_output JSON textmap loaded");
    ai6_runtime_step_vm(rt);
    CHECK(rt->cur_text_enc == AI6_ENC_UTF8, "JSON-translated text must be UTF-8");
    /* Expected: "［千寻］：早上好" */
    CHECK(strcmp(rt->cur_text, "\xEF\xBC\xBB\xE5\x8D\x83\xE5\xAF\xBB\xEF\xBC\xBD\xEF\xBC\x9A\xE6\x97\xA9\xE4\xB8\x8A\xE5\xA5\xBD") == 0,
          "GalTransl gt_output JSON translated speaker & body cleanly");
    ai6_runtime_destroy(rt);
    rm_rf_tmp(gdir);
    rm_rf_tmp(sdir);

    printf("[PASS] AI6-09: UIF uif_config.json tunnel & external JSON translation tables\n");
}

int main(void) {
    test_ai6_01_vm_add_module_and_fallback();
    test_ai6_02_sidebar_and_sl_from_title();
    test_ai6_03_ckpt_savedata_lifecycle();
    test_ai6_04_save_write_range_trailer();
    test_ai6_05_k2_cglist_overflow();
    test_ai6_06_ui_confirm_kind_reset();
    test_ai6_07_font_cjk_selection();
    test_ai6_08_otto_cn_patch_overrides();
    test_ai6_09_uif_and_json_translations();
    if (g_failures > 0) {
        fprintf(stderr, "AI6 engine regression tests FAILED (%d failure(s))\n", g_failures);
        return 1;
    }
    printf("All AI6 engine regression tests PASSED!\n");
    return 0;
}
