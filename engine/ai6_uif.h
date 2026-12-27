#ifndef AI6_UIF_H
#define AI6_UIF_H

#include "ai6_encoding.h"
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t src_cp;
    uint32_t dst_cp;
} Ai6UifCharEntry;

typedef struct {
    char    *key;
    char    *val;
    uint32_t hash;
} Ai6UifStrEntry;

typedef struct {
    Ai6UifCharEntry *char_ht;
    uint32_t         char_mask;
    uint32_t         char_count;
    int              has_charmap;

    Ai6UifStrEntry  *str_ht;
    uint32_t         str_cap;
    uint32_t         str_count;
    int              has_textmap;

    char             scratch[4096];
} Ai6UifState;

void ai6_uif_init(Ai6UifState *uif);
void ai6_uif_close(Ai6UifState *uif);

/* Load uif_config.json (character_substitution) and external JSON translation tables
 * (trans.json, text.json, gt_output JSON files, patch JSON files, etc.) from game_dir.
 * Returns number of translation sources loaded (>= 0). */
int  ai6_uif_load_dir(Ai6UifState *uif, const char *game_dir);

/* Apply external JSON text table lookup or UIF character substitution to a raw script string.
 * Returns translated UTF-8 pointer (owned by uif->scratch) and sets *out_enc = AI6_ENC_UTF8
 * when translated; returns NULL when no translation applies. */
const char *ai6_uif_translate(Ai6UifState *uif, const char *raw, Ai6Encoding base_enc,
                              Ai6Encoding *out_enc);

#endif /* AI6_UIF_H */
