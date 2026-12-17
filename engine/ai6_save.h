#ifndef AI6_SAVE_H
#define AI6_SAVE_H

#include "ai6_vm.h"
#include "ai6_rmt.h"
#include <stddef.h>
#include <stdint.h>

/* Dedicated Quick Save slot id -> save/QFLAG + save/QThm (never collides with Slot 99) */
#define AI6_SAVE_QUICKSAVE_SLOT (-1)

/* Saved caller script frame for SC 22 sub 1/2 sub-script call stacks (AI6E v2 trailer) */
typedef struct {
    char     name[128];
    uint32_t ip;
} Ai6SavedScriptFrame;

#define AI6_SAVE_MAX_3D_OVERRIDES 64
#define AI6_SAVE_MAX_AREAS        4
#define AI6_SAVE_MAX_SPRITES      32

typedef struct {
    int16_t tx;
    int16_t tz;
    uint8_t val;
} Ai6Saved3dOverride;

typedef struct {
    int      loaded;
    char     map_name[64];
    int32_t  tile_x;
    int32_t  tile_z;
    int32_t  dir;
    int32_t  light_mode;
    int32_t  show_minimap;
    uint32_t override_count;
    Ai6Saved3dOverride overrides[AI6_SAVE_MAX_3D_OVERRIDES];
} Ai6Saved3dState;

typedef struct {
    int32_t slot_idx;
    int32_t visible;
    char    name[128];
    int32_t x, y, sx, sy, sw, sh;
    uint8_t alpha;
} Ai6SavedSpriteState;

typedef struct {
    int32_t visible;
    char    base_name[128];
    char    anim_name[128];
    char    ax_name[128];
    int32_t expr_bank;
    int32_t expr_cell;
} Ai6SavedCharState;

/* Extended scene state persisted in AI6E v3/v4 trailer (3D map, .area files, SC 20 sprites, char portrait, layer0 snapshot) */
typedef struct {
    Ai6Saved3dState     map3d;
    char                area_names[AI6_SAVE_MAX_AREAS][64];
    uint32_t            sprite_count;
    Ai6SavedSpriteState sprites[AI6_SAVE_MAX_SPRITES];
    Ai6SavedCharState   ch;
    uint32_t            snap_w;
    uint32_t            snap_h;
    uint32_t            snap_zlen;
    uint8_t            *snap_zbuf;
    int                 has_ai6e_trailer; /* 1 if FLAG file carried an AI6E trailer, 0 for raw PC FLAG */
} Ai6SaveExtV3;

/* In-memory & on-disk PC SaveData%03u.dat (SC 28 CFuncSave) key-value store:
 * key = ((uint32_t)cat << 16) | id, values = Ai6Value[val_count]. */
typedef struct {
    uint32_t  key;
    uint32_t  val_count;
    Ai6Value *vals;
} Ai6SaveDataEntry;

typedef struct {
    Ai6SaveDataEntry *entries;
    uint32_t          count;
    uint32_t          cap;
} Ai6SaveData;

void ai6_savedata_init(Ai6SaveData *sd);
void ai6_savedata_clear(Ai6SaveData *sd);
void ai6_savedata_free(Ai6SaveData *sd);
int  ai6_savedata_copy(Ai6SaveData *dst, const Ai6SaveData *src);
int  ai6_savedata_set(Ai6SaveData *sd, uint16_t cat, uint16_t id, const Ai6Value *vals, uint32_t count);
const Ai6SaveDataEntry *ai6_savedata_get(const Ai6SaveData *sd, uint16_t cat, uint16_t id);
uint32_t ai6_savedata_list_ids(const Ai6SaveData *sd, uint16_t cat, uint16_t *out_ids, uint32_t max_ids);
void ai6_savedata_delete(Ai6SaveData *sd, uint16_t cat, uint16_t id);
void ai6_savedata_delete_cat(Ai6SaveData *sd, uint16_t cat);
int  ai6_savedata_has_scene_records(const Ai6SaveData *sd);
int  ai6_savedata_read(const char *save_dir, int slot, Ai6SaveData *sd);
int  ai6_savedata_write(const char *save_dir, int slot, const Ai6SaveData *sd);

/* One-time safe import of non-empty PC saves from <game_dir>/save/ when save_dir has no saves yet.
 * Strictly ignores empty flagini.mes template files and cross-game incompatible saves. */
typedef int (*Ai6SaveCompatCheckFn)(const char *pc_dir, void *ctx);
int  ai6_save_import_pc_dir_if_empty_ex(const char *game_dir, const char *save_dir,
                                        Ai6SaveCompatCheckFn compat_fn, void *compat_ctx);
int  ai6_save_import_pc_dir_if_empty(const char *game_dir, const char *save_dir);
int  ai6_save_flag000_is_biniku_signature(const char *dir);

void ai6_save_ext_free(Ai6SaveExtV3 *ext);
int  ai6_save_ext_capture_layer(Ai6SaveExtV3 *ext, const Ai6Image *img);
int  ai6_save_ext_restore_layer(const Ai6SaveExtV3 *ext, Ai6Image *dst);

/* Byte-exact PC-compatible save/FLAG%03u (or save/QFLAG) + backward-compatible AI6E v1/v2/v3 trailer */
int ai6_save_write_flag(const char *save_dir, int slot, const Ai6Vm *vm,
                        const char *script_name, uint32_t ckpt_id);
int ai6_save_write_flag_ex(const char *save_dir, int slot, const Ai6Vm *vm,
                           const char *script_name, uint32_t ckpt_id,
                           const char *bg_name, const char *bgm_name);
int ai6_save_write_flag_v3(const char *save_dir, int slot, const Ai6Vm *vm,
                           const char *script_name, uint32_t ckpt_id,
                           const char *bg_name, const char *bgm_name,
                           const Ai6SaveExtV3 *ext);
int ai6_save_read_flag(const char *save_dir, int slot, Ai6Vm *vm,
                       char *out_script_name, size_t script_cap, int load_global_only);
int ai6_save_read_flag_ex(const char *save_dir, int slot, Ai6Vm *vm,
                          char *out_script_name, size_t script_cap,
                          char *out_bg_name, size_t bg_cap,
                          char *out_bgm_name, size_t bgm_cap,
                          int load_global_only);
int ai6_save_read_flag_v2(const char *save_dir, int slot, Ai6Vm *vm,
                          char *out_script_name, size_t script_cap,
                          char *out_bg_name, size_t bg_cap,
                          char *out_bgm_name, size_t bgm_cap,
                          Ai6SavedScriptFrame *out_stack, unsigned max_stack,
                          unsigned *out_stack_count, int load_global_only);
int ai6_save_read_flag_v3(const char *save_dir, int slot, Ai6Vm *vm,
                          char *out_script_name, size_t script_cap,
                          char *out_bg_name, size_t bg_cap,
                          char *out_bgm_name, size_t bgm_cap,
                          Ai6SavedScriptFrame *out_stack, unsigned max_stack,
                          unsigned *out_stack_count,
                          Ai6SaveExtV3 *out_ext, int load_global_only);
int ai6_save_is_valid_script_name(const char *sname);
int ai6_save_peek_slot(const char *save_dir, int slot,
                       char *out_script, size_t script_cap, uint32_t *out_ckpt);
int ai6_save_peek_slot_ex(const char *save_dir, int slot,
                          char *out_script, size_t script_cap,
                          uint32_t *out_ckpt, int64_t *out_mtime);
int ai6_save_slot_exists(const char *save_dir, int slot);

/* Global persistent bytes (FLAG000) & ranged read/write (SC 14 sub 3..12) */
int ai6_save_load_global(const char *save_dir, Ai6Vm *vm);
int ai6_save_write_global(const char *save_dir, const Ai6Vm *vm);
int ai6_save_merge_global(const char *save_dir, const Ai6Vm *vm);
/* Like ai6_save_merge_global, but leaves a missing or unreadable FLAG000 untouched. */
int ai6_save_merge_existing_global(const char *save_dir, const Ai6Vm *vm);
int ai6_save_remerge_global_into_vm(const char *save_dir, Ai6Vm *vm);
int ai6_save_remerge_global_into_vm_ex(const char *save_dir, Ai6Vm *vm,
                                       int merge_bytes_from, int merge_bytes_to,
                                       int biniku_dresser_keys);
int ai6_save_read_range(const char *save_dir, int slot, Ai6Vm *vm, int kind, int start, int count);
int ai6_save_write_range(const char *save_dir, int slot, const Ai6Vm *vm, int kind, int start, int count);

/* Save thumbnail (Thm%03u or QThm) & read-message bitset (onemes.dat) */
int ai6_save_write_thumb(const char *save_dir, int slot, const Ai6Image *screen);
int ai6_save_read_thumb(const char *save_dir, int slot, Ai6Image *out_img);

int ai6_onemes_load(const char *save_dir, uint8_t *bits, size_t bit_bytes);
int ai6_onemes_save(const char *save_dir, const uint8_t *bits, size_t bit_bytes);

/* Atomically replace dst with tmp (Switch fsdev-safe when dst already exists). Returns 0 on success. */
int ai6_replace_file(const char *tmp, const char *dst);

#endif /* AI6_SAVE_H */
