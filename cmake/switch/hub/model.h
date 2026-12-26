#ifndef ELFHUB_HUB_MODEL_H
#define ELFHUB_HUB_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef HUB_ROOT
#ifdef ELFHUB_LINUX
const char *hub_root(void);
#define HUB_ROOT (hub_root())
#else
#define HUB_ROOT "sdmc:/switch/elfhub"
#endif
#endif

#ifndef ELFHUB_APP_VERSION
#define ELFHUB_APP_VERSION "1.1.29"
#endif

#define HUB_NRO "sdmc:/switch/ElfHub.nro"
#define HUB_REQUEST_ARG "--elfhub-play"
#define HUB_RETURN_ARG "--elfhub-return"

#define HUB_NAME_SIZE 512
#define HUB_ID_SIZE 544
#define HUB_PATH_SIZE 512

#define HUB_ENCODING_SETTING ".elfhub-text-encoding"
#define HUB_SPEED_SETTING ".elfhub-speed"
#define HUB_AI5_EDITION_SETTING ".elfhub-ai5-edition"
#define HUB_ONLINE_MARKER ".elfhub-online-v1"
#define HUB_ONLINE_SLUG_MARKER ".elfhub-online-slug"
#define HUB_BACKUP_DIR ".elfhub_backup"

typedef enum {
    HUB_AI5WIN = 0,
    HUB_AI6WIN = 1,
    HUB_ENGINE_COUNT = 2
} HubEngine;

typedef struct {
    const char *id;
    const char *label;
    const char *nro;
} HubEngineInfo;

extern const HubEngineInfo hub_engines[HUB_ENGINE_COUNT];

typedef struct {
    HubEngine engine;
    char name[HUB_NAME_SIZE];
    char game_id[HUB_ID_SIZE];
    char instance_id[HUB_ID_SIZE];
} HubGame;

typedef struct {
    HubGame *games;
    size_t count;
} HubLibrary;

typedef enum {
    HUB_SORT_NAME = 0,
    HUB_SORT_ENGINE = 1,
    HUB_SORT_CATALOG = 2,
    HUB_SORT_COUNT = 3
} HubSort;

typedef enum {
    HUB_LANG_AUTO = 0,
    HUB_LANG_ZH = 1,
    HUB_LANG_JA = 2,
    HUB_LANG_EN = 3,
    HUB_LANG_COUNT = 4
} HubLanguage;

typedef enum {
    HUB_THEME_SYSTEM = 0,
    HUB_THEME_LIGHT = 1,
    HUB_THEME_DARK = 2,
    HUB_THEME_COUNT = 3
} HubTheme;

typedef enum {
    HUB_PALETTE_INDIGO = 0,
    HUB_PALETTE_SAKURA = 1,
    HUB_PALETTE_OCEAN = 2,
    HUB_PALETTE_FOREST = 3,
    HUB_PALETTE_AMBER = 4,
    HUB_PALETTE_VIOLET = 5,
    HUB_PALETTE_COUNT = 6
} HubPalette;

typedef enum {
    HUB_ENCODING_AUTO = 0,
    HUB_ENCODING_CP932 = 1,
    HUB_ENCODING_CP936 = 2,
    HUB_ENCODING_UTF8 = 3,
    HUB_ENCODING_COUNT = 4
} HubTextEncoding;

typedef enum {
    HUB_FILTER_ALL = 0,
    HUB_FILTER_FAVORITES = 1,
    HUB_FILTER_INSTALLED = 2,
    HUB_FILTER_COUNT = 3
} HubLibraryFilter;

typedef enum {
    HUB_VSYNC_AUTO = 0,
    HUB_VSYNC_ON = 1,
    HUB_VSYNC_OFF = 2,
    HUB_VSYNC_COUNT = 3
} HubVsyncMode;

enum {
    HUB_AUDIO_BUS_MASTER = 0,
    HUB_AUDIO_BUS_BGM = 1,
    HUB_AUDIO_BUS_SE = 2,
    HUB_AUDIO_BUS_VOICE = 3,
    HUB_AUDIO_BUS_COUNT = 4
};

typedef struct {
    int volume_pct[HUB_AUDIO_BUS_COUNT]; /* 0..100 */
    unsigned mute_mask;                  /* bit i => bus i muted */
} HubAudioMixerConfig;

typedef struct {
    char **ids;
    size_t count;
} HubFavorites;

typedef struct {
    unsigned bg_top;
    unsigned bg_bottom;
    unsigned surface;
    unsigned variant;
    unsigned ink;
    unsigned muted;
    unsigned primary;
    unsigned on_primary;
    unsigned chip;
    unsigned outline;
    unsigned warn;
    bool is_light;
} HubThemeColors;

typedef struct {
    HubSort sort;
    HubLanguage language;
    HubTheme theme;
    HubPalette palette;
    HubTextEncoding default_encoding;
    HubLibraryFilter filter;
    HubVsyncMode vsync_mode;
    int target_fps; /* 0 = Auto, 30, 60 */
    HubAudioMixerConfig audio;
} HubSettings;

typedef struct {
    HubGame game;
    char error[512];
} HubHandoff;

typedef struct {
    const char *id;
    HubEngine engine;
    int year;
    const char *ai5_game_id;
    int width;
    int height;
    const char *title_zh;
    const char *title_ja;
    const char *title_en;
    int has_online_base;
    uint64_t default_size_bytes;
} ElfCatalogItem;

/* Theme & palette */
HubThemeColors hub_theme_colors(HubTheme theme, HubPalette palette);
const char *hub_theme_name(HubTheme theme);
const char *hub_palette_name(HubPalette palette);

/* Games, paths, library */
bool hub_game_init(HubGame *game, HubEngine engine, const char *name);
bool hub_game_path(const char *root, const HubGame *game, char path[HUB_PATH_SIZE]);
bool hub_game_save_path(const char *root, const HubGame *game, char path[HUB_PATH_SIZE]);
bool hub_library_scan(HubLibrary *library, const char *root);
void hub_library_free(HubLibrary *library);
void hub_library_sort(HubLibrary *library, HubSort sort);
bool hub_game_matches(const HubGame *game, const char *query);

/* Per-game settings */
HubTextEncoding hub_game_encoding_get(const char *dir);
bool hub_game_encoding_set(const char *dir, HubTextEncoding encoding);
const char *hub_text_encoding_cli(HubTextEncoding encoding);
const char *hub_text_encoding_label(HubTextEncoding encoding);

int hub_game_speed_get(const char *dir);
bool hub_game_speed_set(const char *dir, int speed);

bool hub_game_ai5_edition_get(const char *dir, char edition[64]);
bool hub_game_ai5_edition_set(const char *dir, const char *edition);

/* AI5WIN / AI6WIN binary & structural detection */
bool hub_detect_elf_engine(const char *dir, HubEngine *engine_out);
bool hub_has_explicit_engine_files(const char *dir, HubEngine engine);
bool hub_validate_engine_dir(const char *dir, HubEngine engine, char *reason, size_t reason_size);
bool hub_detect_ai5_game_id(const char *dir, const char *folder_name, char out[64]);
bool hub_dir_has_cn_backup(const char *dir);

/* Dynamic NRO base directory resolved from argv[0] (default: sdmc:/switch) */
void hub_set_nro_dir_from_argv0(const char *argv0);
const char *hub_nro_dir(void);
bool hub_nro_path(char out[HUB_PATH_SIZE], const char *filename);

/* Global settings */
void hub_audio_mixer_defaults(HubAudioMixerConfig *cfg);
void hub_audio_mixer_normalize(HubAudioMixerConfig *cfg);
const char *hub_vsync_name(HubVsyncMode mode);
const char *hub_filter_name(HubLibraryFilter filter);
void hub_settings_defaults(HubSettings *settings);
bool hub_settings_load(const char *root, HubSettings *settings);
bool hub_settings_save(const char *root, const HubSettings *settings);

/* Favorites persistence */
bool hub_favorites_load(const char *root, HubFavorites *favs);
bool hub_favorites_save(const char *root, const HubFavorites *favs);
void hub_favorites_free(HubFavorites *favs);
bool hub_favorites_contains(const HubFavorites *favs, const char *instance_id);
bool hub_favorites_toggle(const char *root, HubFavorites *favs, const char *instance_id);

/* Language & translation */
void hub_language_apply(HubLanguage setting, int system_lang);
HubLanguage hub_effective_language(void);
const char *hub_tr(const char *zh, const char *ja, const char *en);
const char *hub_language_name(HubLanguage language);

/* Handoff protocol between ElfHub.nro and ai5win.nro / ai6win.nro */
bool hub_handoff_parse(FILE *file, HubHandoff *handoff);
bool hub_handoff_write(const char *root, bool returning, const HubHandoff *handoff);
bool hub_handoff_take(const char *root, bool returning, HubHandoff *handoff);
void hub_handoff_clear(const char *root, bool returning);

/* Built-in 44-game catalog helpers (when compiled with ELFHUB_HAS_CATALOG) */
size_t hub_catalog_count(void);
const ElfCatalogItem *hub_catalog_at(size_t index);
const ElfCatalogItem *hub_catalog_find(const char *id);
const ElfCatalogItem *hub_catalog_match_name(const char *name);
const char *hub_catalog_localized_title(const ElfCatalogItem *item);
int hub_catalog_order_for_name(const char *name);

#ifdef __cplusplus
}
#endif

#endif /* ELFHUB_HUB_MODEL_H */
