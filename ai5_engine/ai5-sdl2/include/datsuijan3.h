/* Copyright (C) 2026 ElfHub Contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef AI5_DATSUIJAN3_H
#define AI5_DATSUIJAN3_H

#include <stdbool.h>
#include <stdint.h>

struct param_list;

/* Lifecycle */
void dj3_init(void);
void dj3_fini(void);
void dj3_on_save_load(void);
void dj3_on_surface2_text_dirty(void);

/* Hook provided by doukyuusei_2008.c to reset transient scene state on load/title jump */
void d2008_reset_scene_state_for_jump(void);

/* Shared UI dialogs used across datsuijan3.c and datsuijan3_mj.c */
bool dj3_yesno_dialog(const char *gcc_name);

/* SYS handlers specific to GAME_DATSUIJAN3 */
void dj3_sys_msgbox(struct param_list *params);       /* SYS[21]: CMesWindow */
void dj3_sys_load_cg_cached(struct param_list *params); /* SYS[25]: cached GCC loader */
void dj3_sys_exit_state(struct param_list *params);   /* SYS[28]: Title / Quit / Config */
void dj3_sys_mj_char(struct param_list *params);      /* SYS[40]: Mahjong char setup / hand result */
void dj3_sys_ranking(struct param_list *params);      /* SYS[41]: CRanking post-match screen */
void dj3_sys_town_map(struct param_list *params);     /* SYS[42]: Town Map engine */

/* UTIL dispatcher for GAME_DATSUIJAN3 (returns true if handled) */
bool dj3_handle_util(uint32_t no, struct param_list *params);

/* Mahjong engine entry (UTIL[1000]) in datsuijan3_mj.c */
void dj3_mj_init(void);
void dj3_mj_fini(void);
void dj3_util_mahjong(struct param_list *params);
void d2_mj_run(const int opponents[3], int order[4]);

/* Hook provided by doukyuusei_2008.c for running menu group 100 (UTIL[10000] / UTIL[13]) */
void d2008_run_normal_select_group(unsigned group);
unsigned d2008_get_menu_group_items(unsigned group, uint32_t *out_param0, unsigned max_items);
void d2008_clear_menu_group(unsigned group);
int d2008_ini_get_public(const char *section, const char *key, int defval);
void d2008_ini_set_public(const char *section, const char *key, int val);

#endif /* AI5_DATSUIJAN3_H */
