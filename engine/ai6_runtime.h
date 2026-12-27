#ifndef AI6_RUNTIME_H
#define AI6_RUNTIME_H

#include "ai6_arc.h"
#include "ai6_mb4.h"
#include "ai6_uif.h"
#include "ai6_rmt.h"
#include "ai6_area.h"
#include "ai6_ax.h"
#include "ai6_mov.h"
#include "ai6_vm.h"
#include "ai6_encoding.h"
#include "ai6_font.h"
#include "ai6_audio.h"
#include "ai6_save.h"
#include "ai6_3dmap.h"
#include <stdint.h>

#define AI6_SCREEN_W 800
#define AI6_SCREEN_H 600
#define AI6_MAX_LAYERS 32
#define AI6_MAX_PATCH_ARCS 12
#define AI6_MAX_EXTRA_ARCS 32
#define AI6_MAX_LOOSE_OVERRIDE_DIRS 8
#define AI6_MAX_SPRITES 32
#define AI6_MAX_INI_KV 128
#define AI6_MAX_BACKLOG 64
#define AI6_MAX_CHOICES 32
#define AI6_ONEMES_BITS 131072
#define AI6_ONEMES_BYTES ((AI6_ONEMES_BITS + 7) / 8)

typedef enum {
    AI6_PROFILE_GENERIC = 0,
    AI6_PROFILE_BINIKU,
    AI6_PROFILE_BINIKU_GAIDEN,
    AI6_PROFILE_KAWA2,
    AI6_PROFILE_DEBRIS,
    AI6_PROFILE_GATENKEI,
    AI6_PROFILE_MARO1,
    AI6_PROFILE_MARO2,
    AI6_PROFILE_MARO3,
    AI6_PROFILE_OTTO,
    AI6_PROFILE_ELF_WONDERLAND,
    AI6_PROFILE_WORDS_WORTH
} Ai6Profile;

typedef enum {
    AI6_MODE_RUNNING = 0,
    AI6_MODE_WAIT_CLICK,
    AI6_MODE_WAIT_TIMER,
    AI6_MODE_TRANSITION,
    AI6_MODE_MOVIE_WAIT,
    AI6_MODE_TITLE,
    AI6_MODE_CHOICE,
    AI6_MODE_AREA_SELECT,
    AI6_MODE_3DMAP,
    AI6_MODE_SAVE_LOAD,
    AI6_MODE_BACKLOG,
    AI6_MODE_CONFIG,
    AI6_MODE_CG_GALLERY,
    AI6_MODE_NG_GALLERY,
    AI6_MODE_BGM_MODE,
    AI6_MODE_MOVIE_VIEW,
    AI6_MODE_SCENE_MODE,
    AI6_MODE_DRESSER_CHAR,
    AI6_MODE_DRESSER,
    AI6_MODE_OPTION,
    AI6_MODE_CREDITS,
    AI6_MODE_KAWA2_NAWATUNA,
    AI6_MODE_CONFIRM_EXIT,
    AI6_MODE_QUIT
} Ai6ModalMode;

typedef struct {
    char speaker[64];
    char text[512];
    char voice[64];
    Ai6Encoding enc;
} Ai6BacklogItem;

typedef struct {
    char label[256];
    char str_val[64];
    int32_t value;
    int module;
    size_t ip;
    Ai6Encoding enc;
} Ai6ChoiceItem;

typedef struct {
    int left, top, right, bottom;
} Ai6Rect;

typedef struct {
    int active;
    int visible;
    char name[128];
    int x, y;
    int sx, sy, sw, sh;
    uint8_t alpha;
    Ai6Image img;
} Ai6Sprite;

typedef struct {
    char section[64];
    char key[64];
    char value[256];
    int is_int;
    int32_t int_val;
} Ai6IniKv;

typedef struct {
    char game_dir[512];
    char save_dir[512];
    char game_id[64];
    char startup_script[64];
    Ai6Profile profile;
    int is_biniku;
    int is_biniku_gaiden;
    int has_explicit_res;
    int screen_w;
    int screen_h;
    Ai6Encoding encoding;
    int headless;
    int initialized;
    int vm_err_streak;
    int fatal_error;
    int speed_mult; /* 1..4x */
    int unhandled_sc_count;

    /* Archives */
    Ai6Archive mes_arc;
    Ai6Archive data_arc;
    Ai6Archive layer_arc;
    Ai6Archive music_arc;
    Ai6Archive effect_arc;
    Ai6Archive voice_arc;
    Ai6Archive patch_arcs[AI6_MAX_PATCH_ARCS];
    int        patch_arc_count;
    Ai6Archive extra_arcs[AI6_MAX_EXTRA_ARCS];
    int        extra_arc_count;
    Ai6ZipOverlay zip_overlay; /* xermaoarchive.bin */
    int has_zip_overlay;
    Ai6Mb4Kyuu      mb4_kyuu;  /* debris_chs.exe (.kyuu string table) */
    Ai6Mb4Vfs       mb4_vfs;   /* debris_chs.dat (75 .akb overlay) */
    Ai6Mb4SfExpress mb4_sf;    /* gatenkei SF-Express.exe (STELPACK VFS + strtable) */
    Ai6UifState     uif;       /* uif_config.json char substitution & external JSON text tables */
    char            loose_override_dirs[AI6_MAX_LOOSE_OVERRIDE_DIRS][640];
    int             loose_override_dir_count;

    /* Persistent SC 26 INI key-value store */
    Ai6IniKv ini_store[AI6_MAX_INI_KV];
    int      ini_store_count;

    /* Subsystems */
    Ai6Vm *vm;
    Ai6Font *font;
    Ai6Audio *audio;
    Ai6MoviePlayer movie;
    Ai6AxPlayer ax;
    int      ax_is_char;    /* 1 when rt->ax belongs to CScriptAnime (SC 31 sub 13), 0 for SC 13 CAnimeManager */
    Ai63dMap map3d;
    int      map3d_visible; /* 1 when 3D scene is currently displayed on front layer, 0 when 2D BG is displayed */

    /* 2D Layers, Sprites & Screen Compositor (screen_w x screen_h BGRA) */
    Ai6Image  layers[AI6_MAX_LAYERS];
    uint8_t   layer_loaded[AI6_MAX_LAYERS];
    Ai6Sprite sprites[AI6_MAX_SPRITES];
    Ai6Image  screen;      /* final presented BGRA */
    Ai6Image  trans_from;  /* transition source snapshot */
    Ai6Image  trans_to;    /* transition destination snapshot */

    /* Character standing portrait overlay (CScriptAnime: SYSCALL 31, sub 13) */
    Ai6Image char_base;       /* Base portrait .rmt loaded by acmd 8 (e.g. rituko.rmt) */
    Ai6Image char_anim;       /* Expression/blink sheet .rmt loaded by acmd 5 (e.g. ritukoan.rmt) */
    Ai6Image char_composed;   /* Composed RGBA portrait (base + bank0 expr + bank1 blink) */
    char     char_base_name[128];
    char     char_anim_name[128];
    char     char_ax_name[128];
    int      char_visible;    /* 1 when standing portrait is visible over background */
    int      char_dirty;      /* 1 when char_composed needs rebuild */
    int      char_expr_valid; /* 1 when bank0 facial expression patch is active */
    Ai6AxDesc char_expr_desc;
    int      char_blink_valid;/* 1 when bank1 eye-blink patch is active */
    Ai6AxDesc char_blink_desc;
    int      char_expr_bank;  /* Last selected CScriptAnime expression bank (-1 if none) */
    int      char_expr_cell;  /* Last selected CScriptAnime expression cell (-1 if none) */
    uint8_t *trans_mask;  /* 800x600 grayscale wipe mask from data.arc XX.bin */
    int      trans_mode;  /* 0=crossfade, 1=black fade, 2=white fade, 3=mask wipe */
    float    trans_prog;  /* 0..1 */
    float    trans_dur;   /* seconds */
    float    fade_alpha;  /* 0=clear, 1=black/white overlay */
    int      fade_visible;/* SC 21 sub 4 overlay state */
    uint8_t  fade_r, fade_g, fade_b;
    int      shake_x, shake_y;
    int      shake_frames;

    /* Areas */
    Ai6Area areas[4];
    char    area_names[4][64];
    Ai6Area title_area[3];
    Ai6Area map_area;

    /* Message window & text */
    int msg_visible;
    int msg_hide_ui;
    uint8_t msg_box_r;
    uint8_t msg_box_g;
    uint8_t msg_box_b;
    int msg_box_alpha; /* 0..255 */
    int msg_speed;     /* 10..100 */
    int auto_speed;    /* 0..100 */
    int bgm_vol_pct;   /* 0..100 */
    int se_vol_pct;    /* 0..100 */
    int voice_vol_pct; /* 0..100 */
    int bgm_on;
    int se_on;
    int voice_on;
    int auto_mode;
    int skip_mode;
    int skip_unread;
    int inline_value_appended;
    char cur_speaker[64];
    char cur_text[2048];
    size_t cur_text_len;
    Ai6Encoding cur_text_enc;
    /* Cached resolved encoding & codepoint count for cur_text (avoids 2x/frame full decode) */
    size_t      cur_text_cache_len;
    uint32_t    cur_text_cache_hash;
    Ai6Encoding cur_text_cache_src_enc;
    Ai6Encoding cur_text_cache_rt_enc;
    Ai6Encoding cur_text_cache_enc;
    size_t      cur_text_total_cps;
    float text_reveal_chars;
    float auto_timer;
    char cur_voice[64];
    char last_bg_rmt[128];
    char last_bgm[64];

    /* Read-message bitset */
    uint8_t onemes[AI6_ONEMES_BYTES];
    uint32_t last_ckpt_id;
    int      last_ckpt_valid;
    char     last_ckpt_script[128];

    /* PC SaveData%03u.dat (SC 28 CFuncSave) live & last-checkpoint snapshots */
    Ai6SaveData savedata;
    Ai6SaveData ckpt_savedata;

    /* Backlog (circular) */
    Ai6BacklogItem backlog[AI6_MAX_BACKLOG];
    int backlog_count;
    int backlog_head;
    int backlog_scroll;

    /* Modal state */
    Ai6ModalMode mode;
    Ai6ModalMode prev_mode; /* for overlays like Save/Load/Backlog/Config */
    float wait_timer_sec;
    int extra_ret_mode;     /* 0=none, 1=push_int(extra_ret_val), 2=set g0[15]=extra_ret_val */
    int32_t extra_ret_val;
    int config_from_script; /* 1 when AI6_MODE_CONFIG was opened by script CConfig, 0 for JNI overlay */

    /* Title */
    int title_page;      /* 0=main, 1=extra */
    int title_subpage;   /* multi-page CTitle state (kawa2/debris/maro1..3/ww) */
    int title_hover;
    int title_has_extra;
    int title_arg0;
    int title_is_omake;  /* 1 for gatenkei COmake / otto CExTitle */
    Ai6Image title_btn1; /* title_p1.rmt */
    Ai6Image title_btn2; /* title_p2.rmt */
    Ai6Image title_btn_gaiden; /* biniku_gaiden title_p.rmt (568x720) */
    Ai6Image title_btn_sheet;  /* debris/maro1..3/otto title button sheet */
    Ai6Image kawa2_top_bg;     /* kawarazakike2 top_bg.rmt */
    Ai6Image kawa2_top_parts;  /* kawarazakike2 top.rmt (608x660) */
    int      kawa2_title_mode; /* 0=normal, 52=52_open sub 62, 54=54_open sub 64 */
    Ai6Image kawa2_52_bg;      /* 52_top_bg.rmt */
    Ai6Image kawa2_52_parts;   /* 52_top.rmt */
    Ai6Image kawa2_54_parts;   /* 54_title_p.rmt */
    Ai6Image gatenkei_title_bg[4]; /* gatenkei title1..4.akb */
    Ai6Image gatenkei_title_icon;  /* gatenkei title_icon.akb */
    char     otto_prefix[16];  /* "", "waka/", or "otto/" */

    /* Choices */
    Ai6ChoiceItem choices[AI6_MAX_CHOICES];
    int choice_count;
    int choice_hover;
    int choice_pushes_str; /* 1 for elf_wonderland Katakana verb/menu selector */

    /* Area select */
    int area_slot;
    int area_hover;

    /* Save / Load / Galleries */
    int sl_is_save;
    int sl_page;
    int sl_hover;
    int sl_from_title;
    uint8_t sl_slot_exists[101];
    char    sl_slot_label[101][48];
    char    sl_slot_date[101][24];
    int     sl_latest_slot;
    int     sl_cache_valid;
    int      sl_thumb_page;
    Ai6Image sl_row_thumbs[10];
    int      sl_preview_slot;
    Ai6Image sl_preview_img;

    /* Native PC In-Game UI Skin (tag / s-menu / saveload_p / config_p / backlog_p / dialog03..04) */
    int      ui_skin_probed;
    int      ui_skin_gen;      /* 0=fallback, 1=Gen1 RMT 800x600, 2=Gen2 AKB 800x600, 3=Gen3 AKB 1024x768 */
    int      ui_tag_open;      /* 1=expanded bottom bar */
    int      ui_config_tab;    /* 0=Text, 1=Sound, 2=Display */
    int      ui_cfg_drag_id;   /* active slider being dragged, or -1 */
    int      ui_backlog_drag;  /* 1 when dragging backlog scrollbar thumb */
    int      ui_confirm_kind;  /* 0=Exit Game (dialog04), 1=Return to Title (dialog03) */
    int      ui_confirm_hover; /* 0=Yes, 1=No */
    Ai6Image ui_tag;
    Ai6Area  ui_mes_open;
    Ai6Image ui_smenu;
    Ai6Image ui_saveload;
    Ai6Area  ui_sl_area;
    Ai6Image ui_config;
    Ai6Area  ui_cfg_area[3];
    Ai6Image ui_backlog;
    Ai6Area  ui_backlog_area;
    Ai6Image ui_dlg_title;
    Ai6Image ui_dlg_exit;
    int gallery_page;
    int gallery_view_group;
    int gallery_view_var;
    Ai6Image gallery_img;
    float gallery_scroll_y;
    Ai6Area cg_area;
    Ai6Area cg_area_gaiden[2];
    Ai6Image cg_parts;
    Ai6Image cg_thumbs;
    int cg_thumbs_page;
    Ai6Area sc_area[2];
    Ai6Image sc_parts;
    Ai6Image sc_thumbs;
    int sc_thumbs_page;
    int sc_hover;
    Ai6Image ng_thumbs;
    int ng_view_idx;
    int ng_view_layer;
    Ai6Area  heya_area;    /* biniku_gaiden SC 31 sub 28 heya.area */
    Ai6Image heya_parts;   /* biniku_gaiden book_p.rmt (1240x520, #00FF00 colorkey) */
    int      heya_hover;
    Ai6Area  option_area;  /* biniku_gaiden SC 31 sub 38 option.area */
    Ai6Image option_parts; /* biniku_gaiden etc_p.rmt (152x72) */
    /* Native kawarazakike2 Omake (Music / CG / Scene / Nawatuna) */
    Ai6Area  k2_music_area;
    Ai6Image k2_music_bg;
    Ai6Image k2_music_parts;
    int      k2_music_hover;
    Ai6Area  k2_cg_area;
    Ai6Area  k2_cg_view_area;
    Ai6Image k2_cg_bg;
    Ai6Image k2_cg_parts;
    Ai6Image k2_cg_thumbs;
    int      k2_cg_tab;
    int      k2_cg_page;
    int      k2_cg_loaded_tab;
    int      k2_cg_loaded_page;
    int      k2_cg_hover;
    uint8_t *k2_bmptbl;
    size_t   k2_bmptbl_sz;
    uint8_t *k2_cglist;
    size_t   k2_cglist_sz;
    Ai6Area  k2_sc_area[3]; /* 0=scmode07, 1=scmode09, 2=scmode11 */
    Ai6Image k2_sc_bg;
    Ai6Image k2_sc_thumbs;
    int      k2_sc_tab;
    int      k2_sc_loaded_tab;
    Ai6Area  k2_nawa_area;
    Ai6Image k2_nawa_bg;
    Ai6Image k2_nawa_parts;
    int      k2_nawa_hover;
    /* Native ningen_debris Omake (CG / Scene / Music / Movie) */
    Ai6Area  debris_cg_area[2];       /* cgmode00.area, cgmode01.area */
    Ai6Image debris_cg_parts;         /* cgmode_p.akb (976x516) */
    Ai6Image debris_cg_page_sheet;    /* cg_p01.akb .. cg_p08.akb */
    int      debris_cg_loaded_page;   /* -1 if none, else 0..7 */
    Ai6Image debris_cg_var_sheet;     /* cg_ev*.akb (variation thumbnails) */
    int      debris_cg_loaded_group;  /* -1 if none, else 0..152 */
    int      debris_cg_view_stage;    /* 0=page grid, 1=variation picker, 2=fullscreen */
    int      debris_cg_end_playing;   /* 1 when playing end.VSD for cg_end */
    Ai6Area  debris_sc_area;          /* scmode.area */
    Ai6Image debris_sc_parts;         /* scenemode_p.akb (976x516) */
    Ai6Image debris_sc_thumbs[13];    /* current page's 13 sn_*.akb */
    int      debris_sc_thumb_page;    /* -1 if none, else 0..7 */
    int      debris_sc_anim_idx;      /* hovered slot index (0..12) or -1 */
    int      debris_sc_anim_frame;    /* current animation frame index */
    float    debris_sc_anim_timer;    /* elapsed seconds on current frame */
    Ai6Area  debris_music_area;       /* musicmode.area */
    Ai6Image debris_music_parts;      /* music_p.akb (1216x532) */
    Ai6Area  debris_mov_area;         /* movie.area */
    Ai6Image debris_mov_parts;        /* moviemode_p.akb (609x1392) */
    int      debris_mov_hover;        /* -1 or 0..41 */
    int      debris_mov_preview_idx;  /* -1 or 0..41 currently previewing */
    /* Dynamic generic CG gallery cache (maro1..3 / otto / fallback) */
    int      gen_cg_count;
    int      gen_cg_arc_indices[1024];
    int      gen_cg_cache_valid;
    int      gen_cg_cache_otto_sub;
    int      gen_cg_view_idx;         /* -1 = grid, >=0 = fullscreen index */
    Ai6Image gen_cg_thumbs[20];       /* cached 140x105 page thumbnails */
    int      gen_cg_thumb_page;       /* -1 if none */
    int bgm_playing_idx;
    int dresser_char;
    int dresser_outfit;
    int dresser_push_ret;
    /* Native Biniku Dresser (CDrChar SC 31 sub 27 + CDresser SC 31 sub 26) */
    Ai6Area  dr_char_area;      /* dr_char.area */
    Ai6Area  dr_dlg_area;       /* loaddlg.area */
    Ai6Area  dr_8_area;         /* dr_8.area */
    Ai6Image dr_kigae_p;        /* kigae_p.rmt (960x892) */
    Ai6Image dr_dialog05;       /* Dialog05.rmt (800x156) */
    Ai6Image dr_ui;             /* dresser.rmt (676x708) */
    Ai6Image dr_char_sheet;     /* dr_<char>.rmt */
    int      dr_loaded_char;    /* -1 if none, else 0..8 */
    int      dr_char_hover;     /* hovered button id (-1, 0..8, 256, 257) */
    int      dr_char_cursor;    /* keyboard/dpad cursor (0..8, 256, 257) */
    int      dr_reset_modal;    /* 1 when Dialog05 confirm-reset modal is open */
    int      dr_reset_hover;    /* 0=Yes, 1=No, -1=none */
    uint16_t dr_backup_words[10];
    int      dr_sel_slot;       /* -1=wheel closed, 0..slot_count-1, or 10=all_mode */
    int      dr_all_mode;       /* 1 when All-Same mode active */
    int      dr_preview_outfit; /* current full-body outfit index */
    int      dr_wheel_order[16];/* wheel_order[0..outfit_count-1] */
    int      dr_hover;          /* current hovered id (-1, 0..6, 256+k, 512..515) */
    int      dr_cursor_slot;    /* keyboard/dpad cursor for left slots */
    int      dr_wheel_anim;     /* 0=idle, 1=opening, 2=closing, 3=rotating */
    float    dr_wheel_anim_t;   /* 0..1 */
    float    dr_wheel_anim_dur; /* seconds */
    float    dr_wheel_rot_from; /* starting angle offset (degrees) for rotate anim */
    float credits_scroll;
    int credits_img_idx;

    /* Input state */
    int mouse_x, mouse_y;
    int mouse_moved;
    int mouse_down;
    int mouse_clicked;
    int mouse_rclicked;
    int wheel_delta;
    int key_enter, key_cancel, key_ctrl;
    int key_up, key_down, key_left, key_right;
    uint32_t tick_ms;

    /* Diagnostics / Stats */
    char status_msg[256];
    float status_timer;
    int frame_dirty;
    int screen_dirty;        /* 1 when rt->screen.bgra was modified and needs GPU texture upload */
    int movie_wait_push;     /* 1 when AI6_MODE_MOVIE_WAIT must push 0 (done) / 1 (skip) on exit */
    int ui_last_mode;        /* idle-redraw cache for AI6_MODE_WAIT_CLICK / AI6_MODE_MOVIE_WAIT / static modes */
    size_t ui_last_drawn_chars;
    int ui_last_blink_on;
    int ui_last_msg_hide;
    int ui_last_auto_skip;
    int ui_last_mouse_down;
} Ai6Runtime;

Ai6Runtime *ai6_runtime_create(const char *game_dir, const char *save_dir,
                               const char *font_path, Ai6Encoding enc, int headless);
Ai6Runtime *ai6_runtime_create_ex(const char *game_dir, const char *save_dir,
                                  const char *font_path, Ai6Encoding enc, int headless,
                                  const char *game_id, int init_w, int init_h);
void        ai6_runtime_destroy(Ai6Runtime *rt);
void        ai6_runtime_reset_session_globals(void);
int         ai6_runtime_resize_screen(Ai6Runtime *rt, int w, int h);
void        ai6_write_crash_log(const char *msg);

/* Advance simulation & render 800x600 screen. Returns 0 while running, 1 on quit, -1 on error. */
int         ai6_runtime_tick(Ai6Runtime *rt, uint32_t dt_ms);

/* Input feed (logical 800x600 coordinates) */
void        ai6_runtime_mouse_move(Ai6Runtime *rt, int x, int y);
void        ai6_runtime_mouse_button(Ai6Runtime *rt, int button, int down, int x, int y);
void        ai6_runtime_mouse_wheel(Ai6Runtime *rt, int delta_y);
void        ai6_runtime_key(Ai6Runtime *rt, int sdl_keycode, int down);

/* High-level actions exposed to Android in-game menu / virtual buttons */
void        ai6_runtime_toggle_skip(Ai6Runtime *rt);
void        ai6_runtime_toggle_auto(Ai6Runtime *rt);
void        ai6_runtime_set_skip(Ai6Runtime *rt, int enable);
void        ai6_runtime_set_auto(Ai6Runtime *rt, int enable);
void        ai6_runtime_save_config(const Ai6Runtime *rt);
void        ai6_runtime_load_config(Ai6Runtime *rt);
void        ai6_runtime_open_backlog(Ai6Runtime *rt);
void        ai6_runtime_open_save(Ai6Runtime *rt, int is_save);
void        ai6_runtime_open_config(Ai6Runtime *rt);
void        ai6_runtime_quick_save(Ai6Runtime *rt);
void        ai6_runtime_quick_load(Ai6Runtime *rt);
void        ai6_runtime_set_speed(Ai6Runtime *rt, int mult);
void        ai6_runtime_return_title(Ai6Runtime *rt);
int         ai6_runtime_save_bmp(const Ai6Runtime *rt, const char *path);

/* Internal UI mode renderers/handlers (in ai6_ui_modes.c & ai6_native_ui.c) */
void        ai6_ui_draw_rect(Ai6Image *dst, int x, int y, int w, int h,
                             uint8_t r, uint8_t g, uint8_t b, uint8_t a);
void        ai6_ui_draw_border(Ai6Image *dst, int x, int y, int w, int h,
                               uint8_t r, uint8_t g, uint8_t b, uint8_t a);
void        ai6_ui_composite_scene(Ai6Runtime *rt, Ai6Image *dst, int for_thumbnail);
void        ai6_ui_update_and_draw(Ai6Runtime *rt, float dt_sec);
void        ai6_ui_enter_dresser_char(Ai6Runtime *rt);
void        ai6_ui_enter_dresser(Ai6Runtime *rt, int ch);
void        ai6_ui_free_native_skin(Ai6Runtime *rt);
void        ai6_ui_invalidate_sl_thumbs(Ai6Runtime *rt);
void        ai6_ui_draw_message_box_native(Ai6Runtime *rt, Ai6Encoding text_enc, size_t total_cps);
int         ai6_ui_handle_message_toolbar_native(Ai6Runtime *rt);
void        ai6_ui_update_draw_save_load_native(Ai6Runtime *rt);
void        ai6_ui_update_draw_backlog_native(Ai6Runtime *rt);
void        ai6_ui_update_draw_config_native(Ai6Runtime *rt);
void        ai6_ui_update_draw_confirm_native(Ai6Runtime *rt);
void        ai6_ui_finish_extra_mode(Ai6Runtime *rt);
void        ai6_ui_refresh_save_slot_cache(Ai6Runtime *rt);
int         ai6_runtime_load_slot(Ai6Runtime *rt, int slot);
int         ai6_runtime_save_slot(Ai6Runtime *rt, int slot);
int         ai6_runtime_load_script(Ai6Runtime *rt, const char *name);
int         ai6_runtime_load_image(Ai6Runtime *rt, const char *name, Ai6Image *out);
int         ai6_runtime_read_data(Ai6Runtime *rt, const char *name, uint8_t **out_data, size_t *out_size);
int         ai6_runtime_load_rmt_to_layer(Ai6Runtime *rt, int layer, const char *name);
void        ai6_runtime_composite_char(Ai6Runtime *rt, Ai6Image *dst, int off_x, int off_y);
void        ai6_runtime_step_vm(Ai6Runtime *rt);

#endif /* AI6_RUNTIME_H */
