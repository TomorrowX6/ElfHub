/* Copyright (C) 2026 ElfHub Contributors
 *
 * Elf All Stars Datsuijan 3 (エルフオールスターズ脱衣雀3):
 *   - UTIL[1000]: CMahjonggCore (4-player Japanese Riichi Strip Mahjong)
 *   - SYS[40]:    Character portrait/cut-in/OBJ asset loader
 *   - SYS[41]:    CRanking (Post-match ranking, story flag updates & prize heroine selector)
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <SDL.h>

#include "nulib.h"
#include "nulib/little_endian.h"
#include "ai5/arc.h"
#include "ai5/cg.h"
#include "ai5/mes.h"

#include "ai5.h"
#include "ai5_android.h"
#include "asset.h"
#include "audio.h"
#include "cursor.h"
#include "datsuijan3.h"
#include "game.h"
#include "gfx_private.h"
#include "input.h"
#include "memory.h"
#include "sys.h"
#include "vm_private.h"

#define MJ_W 800
#define MJ_H 600

/* Tile indexing matches PAI1.GCC visual rows directly:
 *   0..8   : Manzu  (1m..9m)  -> row 0
 *   9..17  : Souzu  (1s..9s)  -> row 1
 *   18..26 : Pinzu  (1p..9p)  -> row 2
 *   27..33 : Honors (E,S,W,N,Wh,G,R) -> row 3
 */
#define MJ_TILE_KINDS 34
#define MJ_WALL_SIZE  136
#define MJ_DEAD_WALL  14

enum mj_meld_type {
	MELD_CHI = 0,
	MELD_PON = 1,
	MELD_MINKAN = 2,
	MELD_ANKAN = 3,
};

struct mj_meld {
	enum mj_meld_type type;
	int tiles[4];
	int count; /* 3 or 4 */
	int from_seat;
};

struct mj_seat_assets {
	int char_id;
	int dress_stage;
	char code[4];
	struct cg *face;  /* f_<xx>0<stage>.gcc (824x432, 120x144 cells) */
	struct cg *cutin; /* cut_<xx>0<stage>.gcc (800x600, 3 x 800x200 strips) */
};

struct mj_player {
	int char_id;
	int score;
	int hand[14];
	int hand_n;
	int discards[32];
	bool discard_riichi[32];
	int discard_n;
	struct mj_meld melds[4];
	int meld_n;
	bool riichi;
	bool ippatsu;
	bool menzen;
	int expr_id; /* 0..14 face expression cell */
};

struct mj_yaku_result {
	bool valid;
	int han;
	int fu;
	int points_ron;     /* total points on Ron */
	int points_tsumo_ko;  /* non-dealer pays on Tsumo */
	int points_tsumo_oya; /* dealer pays on Tsumo */
	char yaku_text[256];
};

static struct mj_seat_assets mj_assets[4];
static int mj_last_scores[4] = { 25000, 25000, 25000, 25000 };
static int mj_last_rank_chars[4] = { 0, 1, 2, 3 };
static int mj_last_rank_seats[4] = { 0, 1, 2, 3 };

/* ======================== Character Code & Drawing Helpers ======================== */

static void dj3_char_code(int char_id, char out[4])
{
	if (char_id <= 0 || char_id > 39) {
		strcpy(out, "ha");
		return;
	}
	int grp = (char_id - 1) / 6;
	int sub = (char_id - 1) % 6;
	out[0] = (char)('a' + grp);
	out[1] = (char)('a' + sub);
	out[2] = '\0';
}

static bool dj3_char_is_heroine(int char_id)
{
	if (char_id <= 0 || char_id > 39)
		return false;
	return ((char_id - 1) % 6) < 3;
}

static void mj_free_seat_assets(int seat)
{
	if (seat < 0 || seat >= 4)
		return;
	if (mj_assets[seat].face) {
		cg_free(mj_assets[seat].face);
		mj_assets[seat].face = NULL;
	}
	if (mj_assets[seat].cutin) {
		cg_free(mj_assets[seat].cutin);
		mj_assets[seat].cutin = NULL;
	}
	mj_assets[seat].char_id = 0;
	mj_assets[seat].dress_stage = 0;
	mj_assets[seat].code[0] = '\0';
}

static void mj_blit_cg_alpha(const struct cg *cg, int sx, int sy, int w, int h,
		unsigned dst_i, int dx, int dy)
{
	if (!cg || !cg->pixels || dst_i >= GFX_NR_SURFACES || !gfx.surface[dst_i].s)
		return;
	SDL_Surface *ds = gfx.surface[dst_i].s;
	if (sx < 0) { dx -= sx; w += sx; sx = 0; }
	if (sy < 0) { dy -= sy; h += sy; sy = 0; }
	if (dx < 0) { sx -= dx; w += dx; dx = 0; }
	if (dy < 0) { sy -= dy; h += dy; dy = 0; }
	if (sx + w > (int)cg->metrics.w) w = (int)cg->metrics.w - sx;
	if (sy + h > (int)cg->metrics.h) h = (int)cg->metrics.h - sy;
	if (dx + w > ds->w) w = ds->w - dx;
	if (dy + h > ds->h) h = ds->h - dy;
	if (w <= 0 || h <= 0)
		return;
	if (SDL_MUSTLOCK(ds)) SDL_LockSurface(ds);
	for (int r = 0; r < h; r++) {
		const uint8_t *sp = cg->pixels + ((size_t)(sy + r) * cg->metrics.w + sx) * 4;
		uint8_t *dp = (uint8_t *)ds->pixels + (size_t)(dy + r) * ds->pitch + dx * 3;
		for (int c = 0; c < w; c++, sp += 4, dp += 3) {
			unsigned a = sp[3];
			if (a == 255) {
				dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2];
			} else if (a > 0) {
				unsigned ia = 255 - a;
				dp[0] = (uint8_t)((sp[0] * a + dp[0] * ia) / 255);
				dp[1] = (uint8_t)((sp[1] * a + dp[1] * ia) / 255);
				dp[2] = (uint8_t)((sp[2] * a + dp[2] * ia) / 255);
			}
		}
	}
	if (SDL_MUSTLOCK(ds)) SDL_UnlockSurface(ds);
	gfx_dirty(dst_i, dx, dy, w, h);
}

/* Draw a scaled RGB24 colorkey tile from surf[11] (pai1.gcc) onto surf[dst_i] */
static void mj_blit_tile_scaled(int sx, int sy, int sw, int sh,
		unsigned dst_i, int dx, int dy, int dw, int dh)
{
	if (dst_i >= GFX_NR_SURFACES || !gfx.surface[11].s || !gfx.surface[dst_i].s)
		return;
	SDL_Surface *ss = gfx.surface[11].s;
	SDL_Surface *ds = gfx.surface[dst_i].s;
	const uint8_t key_green = game->bpp == 16 ? 248 : 255;
	if (sx < 0 || sy < 0 || sx + sw > ss->w || sy + sh > ss->h)
		return;
	if (SDL_MUSTLOCK(ss)) SDL_LockSurface(ss);
	if (SDL_MUSTLOCK(ds)) SDL_LockSurface(ds);
	for (int r = 0; r < dh; r++) {
		int ty = dy + r;
		if (ty < 0 || ty >= ds->h) continue;
		int sry = sy + (r * sh) / dh;
		const uint8_t *srow = (const uint8_t *)ss->pixels + (size_t)sry * ss->pitch;
		uint8_t *drow = (uint8_t *)ds->pixels + (size_t)ty * ds->pitch;
		for (int c = 0; c < dw; c++) {
			int tx = dx + c;
			if (tx < 0 || tx >= ds->w) continue;
			int srx = sx + (c * sw) / dw;
			const uint8_t *sp = srow + srx * 3;
			if (sp[0] == 0 && sp[1] == key_green && sp[2] == 0)
				continue;
			uint8_t *dp = drow + tx * 3;
			dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2];
		}
	}
	if (SDL_MUSTLOCK(ds)) SDL_UnlockSurface(ds);
	if (SDL_MUSTLOCK(ss)) SDL_UnlockSurface(ss);
	gfx_dirty(dst_i, dx, dy, dw, dh);
}

static void mj_stroke_rect(unsigned dst_i, int x, int y, int w, int h, uint32_t col, int t)
{
	gfx_fill(x, y, w, t, dst_i, col);
	gfx_fill(x, y + h - t, w, t, dst_i, col);
	gfx_fill(x, y, t, h, dst_i, col);
	gfx_fill(x + w - t, y, t, h, dst_i, col);
}

/* ======================== Hand Evaluation & Riichi Scoring Engine ======================== */

static void mj_sort_hand(int *h, int n)
{
	for (int i = 1; i < n; i++) {
		int k = h[i];
		int j = i - 1;
		while (j >= 0 && h[j] > k) {
			h[j + 1] = h[j];
			j--;
		}
		h[j + 1] = k;
	}
}

static bool mj_is_terminal_or_honor(int t)
{
	if (t >= 27) return true;
	int r = t % 9;
	return (r == 0 || r == 8);
}

static int mj_dora_from_indicator(int ind)
{
	if (ind < 27) {
		int base = (ind / 9) * 9;
		return base + ((ind - base + 1) % 9);
	}
	if (ind < 31) /* Winds E->S->W->N->E */
		return 27 + ((ind - 27 + 1) % 4);
	/* Dragons Wh(31)->G(32)->R(33)->Wh(31) */
	return 31 + ((ind - 31 + 1) % 3);
}

struct mj_decomp {
	int pair;
	int meld_type[4]; /* 0=seq, 1=triplet */
	int meld_tile[4];
	int meld_count;
};

static bool mj_extract_melds(int cnt[MJ_TILE_KINDS], int need, struct mj_decomp *dc)
{
	if (need == 0)
		return true;
	int i = 0;
	while (i < MJ_TILE_KINDS && cnt[i] == 0)
		i++;
	if (i >= MJ_TILE_KINDS)
		return false;

	/* Try triplet */
	if (cnt[i] >= 3) {
		cnt[i] -= 3;
		int idx = dc->meld_count++;
		dc->meld_type[idx] = 1;
		dc->meld_tile[idx] = i;
		if (mj_extract_melds(cnt, need - 1, dc))
			return true;
		dc->meld_count--;
		cnt[i] += 3;
	}
	/* Try sequence (number suits 0..26, rank <= 6) */
	if (i < 27 && (i % 9) <= 6 && cnt[i + 1] > 0 && cnt[i + 2] > 0) {
		cnt[i]--; cnt[i + 1]--; cnt[i + 2]--;
		int idx = dc->meld_count++;
		dc->meld_type[idx] = 0;
		dc->meld_tile[idx] = i;
		if (mj_extract_melds(cnt, need - 1, dc))
			return true;
		dc->meld_count--;
		cnt[i]++; cnt[i + 1]++; cnt[i + 2]++;
	}
	return false;
}

static bool mj_is_chitoitsu(const int cnt[MJ_TILE_KINDS], int open_melds)
{
	if (open_melds > 0) return false;
	int pairs = 0;
	for (int i = 0; i < MJ_TILE_KINDS; i++) {
		if (cnt[i] == 2) pairs++;
		else if (cnt[i] != 0) return false;
	}
	return pairs == 7;
}

static bool mj_is_kokushi(const int cnt[MJ_TILE_KINDS], int open_melds)
{
	if (open_melds > 0) return false;
	static const int ya[13] = { 0, 8, 9, 17, 18, 26, 27, 28, 29, 30, 31, 32, 33 };
	bool has_pair = false;
	int total = 0;
	for (int k = 0; k < 13; k++) {
		int c = cnt[ya[k]];
		if (c == 0 || c > 2) return false;
		if (c == 2) has_pair = true;
		total += c;
	}
	return has_pair && total == 14;
}

/* Check if closed hand (+ open melds) forms a complete winning shape */
static bool mj_can_complete(const int *hand, int hand_n, int extra_tile, int open_melds,
		struct mj_decomp *out_dc, bool *out_chitoi, bool *out_kokushi)
{
	int cnt[MJ_TILE_KINDS] = {0};
	for (int i = 0; i < hand_n; i++) {
		if (hand[i] >= 0 && hand[i] < MJ_TILE_KINDS)
			cnt[hand[i]]++;
	}
	if (extra_tile >= 0 && extra_tile < MJ_TILE_KINDS)
		cnt[extra_tile]++;

	if (out_chitoi) *out_chitoi = false;
	if (out_kokushi) *out_kokushi = false;

	if (mj_is_kokushi(cnt, open_melds)) {
		if (out_kokushi) *out_kokushi = true;
		return true;
	}
	if (mj_is_chitoitsu(cnt, open_melds)) {
		if (out_chitoi) *out_chitoi = true;
		return true;
	}

	int need_melds = 4 - open_melds;
	if (need_melds < 0) return false;
	for (int p = 0; p < MJ_TILE_KINDS; p++) {
		if (cnt[p] >= 2) {
			cnt[p] -= 2;
			struct mj_decomp dc = {0};
			dc.pair = p;
			if (mj_extract_melds(cnt, need_melds, &dc)) {
				if (out_dc) *out_dc = dc;
				return true;
			}
			cnt[p] += 2;
		}
	}
	return false;
}

static bool mj_is_tenpai(const struct mj_player *pl, bool waits[MJ_TILE_KINDS])
{
	bool any = false;
	for (int t = 0; t < MJ_TILE_KINDS; t++) {
		bool ok = mj_can_complete(pl->hand, pl->hand_n, t, pl->meld_n, NULL, NULL, NULL);
		if (waits) waits[t] = ok;
		if (ok) any = true;
	}
	return any;
}

static void mj_append_yaku(struct mj_yaku_result *r, const char *name, int han)
{
	r->han += han;
	if (r->yaku_text[0]) {
		strncat(r->yaku_text, " / ", sizeof(r->yaku_text) - strlen(r->yaku_text) - 1);
	}
	char buf[64];
	snprintf(buf, sizeof(buf), "%s(%d)", name, han);
	strncat(r->yaku_text, buf, sizeof(r->yaku_text) - strlen(r->yaku_text) - 1);
}

static void mj_compute_points(struct mj_yaku_result *r, bool is_dealer)
{
	int base = 0;
	if (r->han >= 13) base = 8000;      /* Yakuman */
	else if (r->han >= 11) base = 6000; /* Sanbaiman */
	else if (r->han >= 8)  base = 4000; /* Baiman */
	else if (r->han >= 6)  base = 3000; /* Haneman */
	else if (r->han >= 5)  base = 2000; /* Mangan */
	else {
		base = r->fu * (1 << (r->han + 2));
		if (base > 2000) base = 2000;
	}
	int ron_mul = is_dealer ? 6 : 4;
	r->points_ron = ((base * ron_mul + 99) / 100) * 100;
	if (is_dealer) {
		r->points_tsumo_ko = ((base * 2 + 99) / 100) * 100;
		r->points_tsumo_oya = 0;
	} else {
		r->points_tsumo_ko = ((base + 99) / 100) * 100;
		r->points_tsumo_oya = ((base * 2 + 99) / 100) * 100;
	}
}

static struct mj_yaku_result mj_evaluate_win(const struct mj_player *pl, int win_tile,
		bool is_tsumo, int round_wind, int seat_wind, int dora_tile, bool allow_kuitan)
{
	struct mj_yaku_result r = {0};
	struct mj_decomp dc = {0};
	bool is_chitoi = false, is_kokushi = false;

	if (!mj_can_complete(pl->hand, pl->hand_n, is_tsumo ? -1 : win_tile,
			pl->meld_n, &dc, &is_chitoi, &is_kokushi))
		return r;

	bool is_dealer = (seat_wind == 0);
	if (is_kokushi) {
		mj_append_yaku(&r, "Kokushi Musou", 13);
		r.fu = 30;
		r.valid = true;
		mj_compute_points(&r, is_dealer);
		return r;
	}

	/* Count all tiles in hand + melds */
	int all_cnt[MJ_TILE_KINDS] = {0};
	for (int i = 0; i < pl->hand_n; i++)
		all_cnt[pl->hand[i]]++;
	if (!is_tsumo && win_tile >= 0 && win_tile < MJ_TILE_KINDS)
		all_cnt[win_tile]++;
	for (int m = 0; m < pl->meld_n; m++) {
		for (int k = 0; k < pl->melds[m].count; k++)
			all_cnt[pl->melds[m].tiles[k]]++;
	}

	int dora_n = (dora_tile >= 0 && dora_tile < MJ_TILE_KINDS) ? all_cnt[dora_tile] : 0;

	if (pl->riichi)
		mj_append_yaku(&r, "Riichi", 1);
	if (pl->riichi && pl->ippatsu)
		mj_append_yaku(&r, "Ippatsu", 1);
	if (pl->menzen && is_tsumo)
		mj_append_yaku(&r, "Menzen Tsumo", 1);

	/* Tanyao (all simples 2..8) */
	bool all_simple = true;
	for (int i = 0; i < MJ_TILE_KINDS; i++) {
		if (all_cnt[i] > 0 && mj_is_terminal_or_honor(i)) {
			all_simple = false;
			break;
		}
	}
	if (all_simple && (pl->menzen || allow_kuitan))
		mj_append_yaku(&r, "Tanyao", 1);

	/* Suit flush checks (Honitsu / Chinitsu) */
	int suits_used = 0;
	bool has_honor = false;
	for (int i = 0; i < 27; i++) {
		if (all_cnt[i] > 0) suits_used |= (1 << (i / 9));
	}
	for (int i = 27; i < 34; i++) {
		if (all_cnt[i] > 0) has_honor = true;
	}
	if (suits_used == 1 || suits_used == 2 || suits_used == 4) {
		if (!has_honor)
			mj_append_yaku(&r, "Chinitsu", pl->menzen ? 6 : 5);
		else
			mj_append_yaku(&r, "Honitsu", pl->menzen ? 3 : 2);
	}

	if (is_chitoi) {
		mj_append_yaku(&r, "Chitoitsu", 2);
		r.fu = 25;
	} else {
		/* Combine closed + open melds into unified list (4 melds) */
		int mtype[4], mtile[4];
		bool mclosed[4];
		int mn = 0;
		for (int i = 0; i < dc.meld_count && mn < 4; i++) {
			mtype[mn] = dc.meld_type[i];
			mtile[mn] = dc.meld_tile[i];
			mclosed[mn] = true;
			mn++;
		}
		for (int i = 0; i < pl->meld_n && mn < 4; i++) {
			mtype[mn] = (pl->melds[i].type == MELD_CHI) ? 0 : 1;
			mtile[mn] = pl->melds[i].tiles[0];
			mclosed[mn] = (pl->melds[i].type == MELD_ANKAN);
			mn++;
		}

		int seq_n = 0, tri_n = 0, closed_tri_n = 0;
		int dragon_tri = 0;
		for (int i = 0; i < mn; i++) {
			if (mtype[i] == 0) {
				seq_n++;
			} else {
				tri_n++;
				if (mclosed[i]) closed_tri_n++;
				if (mtile[i] >= 31) dragon_tri++;
				if (mtile[i] == 27 + round_wind)
					mj_append_yaku(&r, "Round Wind", 1);
				if (mtile[i] == 27 + seat_wind)
					mj_append_yaku(&r, "Seat Wind", 1);
				if (mtile[i] == 31) mj_append_yaku(&r, "Haku", 1);
				if (mtile[i] == 32) mj_append_yaku(&r, "Hatsu", 1);
				if (mtile[i] == 33) mj_append_yaku(&r, "Chun", 1);
			}
		}

		if (dragon_tri == 3)
			mj_append_yaku(&r, "Daisangen", 13);
		else if (dragon_tri == 2 && dc.pair >= 31)
			mj_append_yaku(&r, "Shousangen", 2);

		if (pl->menzen && seq_n == 4 && dc.pair < 27) {
			mj_append_yaku(&r, "Pinfu", 1);
		}
		if (tri_n == 4) {
			if (closed_tri_n == 4 && is_tsumo)
				mj_append_yaku(&r, "Suuankou", 13);
			else
				mj_append_yaku(&r, "Toitoi", 2);
		} else if (closed_tri_n >= 3) {
			mj_append_yaku(&r, "Sanankou", 2);
		}

		/* Iipeikou (two identical closed sequences) */
		if (pl->menzen && seq_n >= 2) {
			for (int i = 0; i < dc.meld_count; i++) {
				if (dc.meld_type[i] != 0) continue;
				for (int j = i + 1; j < dc.meld_count; j++) {
					if (dc.meld_type[j] == 0 && dc.meld_tile[i] == dc.meld_tile[j]) {
						mj_append_yaku(&r, "Iipeikou", 1);
						i = dc.meld_count;
						break;
					}
				}
			}
		}

		/* Ittsu (123+456+789 same suit) */
		for (int s = 0; s < 3; s++) {
			bool h1 = false, h4 = false, h7 = false;
			for (int i = 0; i < mn; i++) {
				if (mtype[i] == 0) {
					if (mtile[i] == s * 9 + 0) h1 = true;
					if (mtile[i] == s * 9 + 3) h4 = true;
					if (mtile[i] == s * 9 + 6) h7 = true;
				}
			}
			if (h1 && h4 && h7) {
				mj_append_yaku(&r, "Ittsu", pl->menzen ? 2 : 1);
				break;
			}
		}

		/* Sanshoku Doujun (same sequence in all 3 suits) */
		for (int rk = 0; rk <= 6; rk++) {
			bool s0 = false, s1 = false, s2 = false;
			for (int i = 0; i < mn; i++) {
				if (mtype[i] == 0) {
					if (mtile[i] == 0 + rk) s0 = true;
					if (mtile[i] == 9 + rk) s1 = true;
					if (mtile[i] == 18 + rk) s2 = true;
				}
			}
			if (s0 && s1 && s2) {
				mj_append_yaku(&r, "Sanshoku", pl->menzen ? 2 : 1);
				break;
			}
		}

		/* Chanta / Junchan */
		bool all_yaochuu = mj_is_terminal_or_honor(dc.pair);
		bool has_seq = (seq_n > 0);
		for (int i = 0; i < mn && all_yaochuu; i++) {
			if (mtype[i] == 1) {
				if (!mj_is_terminal_or_honor(mtile[i])) all_yaochuu = false;
			} else {
				int rk = mtile[i] % 9;
				if (rk != 0 && rk != 6) all_yaochuu = false;
			}
		}
		if (all_yaochuu && has_seq) {
			if (!has_honor)
				mj_append_yaku(&r, "Junchan", pl->menzen ? 3 : 2);
			else
				mj_append_yaku(&r, "Chanta", pl->menzen ? 2 : 1);
		}

		r.fu = (pl->menzen && !is_tsumo) ? 40 : 30;
	}

	/* Must have at least 1 Yaku (Dora alone doesn't qualify!) */
	if (r.han <= 0)
		return r;

	if (dora_n > 0)
		mj_append_yaku(&r, "Dora", dora_n);

	r.valid = true;
	mj_compute_points(&r, is_dealer);
	return r;
}

/* Heuristic tile usefulness for AI discard (lower score = better discard candidate) */
static int mj_ai_pick_discard(const struct mj_player *pl, int round_wind, int seat_wind, int dora)
{
	if (pl->riichi)
		return pl->hand_n - 1; /* Tsumogiri when in Riichi */

	/* Prefer a discard that achieves Tenpai! */
	for (int i = 0; i < pl->hand_n; i++) {
		struct mj_player tmp = *pl;
		tmp.hand[i] = tmp.hand[tmp.hand_n - 1];
		tmp.hand_n--;
		if (mj_is_tenpai(&tmp, NULL))
			return i;
	}

	int cnt[MJ_TILE_KINDS] = {0};
	for (int i = 0; i < pl->hand_n; i++)
		cnt[pl->hand[i]]++;

	int best_i = pl->hand_n - 1;
	int best_score = 99999;
	for (int i = 0; i < pl->hand_n; i++) {
		int t = pl->hand[i];
		int sc = 0;
		if (cnt[t] >= 3) sc += 90;
		else if (cnt[t] == 2) sc += 45;
		if (t < 27) {
			int r = t % 9;
			if (r > 0 && cnt[t - 1] > 0) sc += 30;
			if (r < 8 && cnt[t + 1] > 0) sc += 30;
			if (r > 1 && cnt[t - 2] > 0) sc += 12;
			if (r < 7 && cnt[t + 2] > 0) sc += 12;
			/* Middle tiles are more connected than terminals */
			sc += (r >= 2 && r <= 6) ? 10 : 2;
		} else {
			if (t >= 31 || t == 27 + round_wind || t == 27 + seat_wind)
				sc += 18;
		}
		if (t == dora) sc += 25;
		if (sc < best_score) {
			best_score = sc;
			best_i = i;
		}
	}
	return best_i;
}

/* ======================== Table Renderer & Cut-In Banner ======================== */

struct mj_match {
	int building_id;
	bool d2;
	bool allow_kuitan;
	bool allow_agari_yame;
	bool is_hanchan;
	int round_wind; /* 0=East, 1=South */
	int round_num;  /* 0..3 (East 1..4 / South 1..4) */
	int dealer;     /* 0..3 */
	int honba;
	int riichi_sticks;

	int wall[MJ_WALL_SIZE];
	int wall_pos;
	int wall_end;
	int dora_ind;
	int dora_tile;

	struct mj_player p[4];
	int turn;          /* 0..3 */
	int last_discard_seat;
	int last_discard_tile;
	int selected_tile; /* player hand index selected for discard, or -1 */
	bool riichi_selecting;

	char status_msg[128];
	uint32_t status_until;
};

static const char *const mj_wind_kanji[4] = { "E", "S", "W", "N" };

static void mj_show_cutin(int seat, int cut_idx, const char *label)
{
	if (seat >= 0 && seat < 4 && mj_assets[seat].cutin) {
		const char *se = (cut_idx == 0) ? "janse3_38.wav"
				: (cut_idx == 1 ? "janse3_39.wav" : "janse3_40.wav");
		audio_se_play(se, 0);
		gfx_copy(0, 0, MJ_W, MJ_H, 0, 0, 0, 14);
		mj_blit_cg_alpha(mj_assets[seat].cutin, 0, cut_idx * 200, 800, 200, 0, 0, 200);
		if (label && label[0]) {
			gfx_blend_fill(260, 356, 280, 36, 0, 0x100820, 200);
			ui_draw_text(gfx_get_surface(0), 280, 366, label, (SDL_Color){ 255, 230, 80, 255 });
		}
		gfx_update();
		uint32_t end = SDL_GetTicks() + 650;
		while ((int32_t)(end - SDL_GetTicks()) > 0 && !vm_restart_requested()) {
			vm_peek();
			if (input_down(INPUT_ACTIVATE) || input_down(INPUT_CTRL))
				break;
			vm_delay(16);
		}
		gfx_copy(0, 0, MJ_W, MJ_H, 14, 0, 0, 0);
		gfx_update();
	}
}

static void mj_draw_center_digits(int val, int digits, int dx, int dy)
{
	/* Digits 0..9 in part01.gcc (surf[11] at y=344+96=440), each 12x16 */
	int div = 1;
	for (int i = 1; i < digits; i++) div *= 10;
	for (int i = 0; i < digits; i++, div /= 10) {
		int d = (val / div) % 10;
		if (d < 0) d = 0;
		gfx_copy_masked(d * 12, 344 + 96, 12, 16, 11, dx + i * 12, dy, 0, 0x00ff00);
	}
}

/* Action buttons for player (y = 472..514) */
struct mj_btn {
	int id;
	int x, y, w, h;
	const char *label;
	uint32_t color;
};

static int mj_hand_x(int i, int count)
{
	return 148 + i * 33 + ((i == count - 1 && count % 3 == 2) ? 10 : 0);
}

static void mj_match_cursor(const struct mj_match *m, int *x, int *y)
{
	unsigned ux, uy;
	cursor_get_pos(&ux, &uy);
	*x = m->d2 ? ux * 5 / 4 : ux;
	*y = m->d2 ? uy * 5 / 4 : uy;
}

static void d2_mj_render(const struct mj_match *m, const struct mj_btn *btns,
		int nr_btns, int hover_btn, const bool *riichi_ok)
{
	SDL_Surface *s = gfx_get_surface(0);
	SDL_Color white = { 255, 255, 255, 255 };
	gfx_copy(0, 0, 640, 480, 10, 0, 0, 0);
	char info[80];
	snprintf(info, sizeof(info), "%s%d   Tiles: %d   Points: %d",
			mj_wind_kanji[m->round_wind & 1], m->round_num + 1,
			m->wall_end - m->wall_pos, m->p[0].score);
	ui_draw_text(s, 218, 212, info, white);
	int dora = m->dora_ind;
	gfx_copy_masked(dora % 9 * 24, dora / 9 * 40, 24, 40, 11, 310, 240, 0, 0x03e0);
	for (int seat = 0; seat < 4; seat++) {
		const struct mj_player *p = &m->p[seat];
		static const int xs[] = { 224, 380, 224, 116 };
		static const int ys[] = { 286, 116, 108, 116 };
		int cols = seat & 1 ? 3 : 6;
		for (int i = 0; i < p->discard_n; i++) {
			int t = p->discards[i];
			mj_blit_tile_scaled(t % 9 * 24, t / 9 * 40, 24, 40, 0,
					xs[seat] + i % cols * 23, ys[seat] + i / cols * 23, 20, 22);
		}
		for (int k = 0; k < p->meld_n; k++) {
			const struct mj_meld *meld = &p->melds[k];
			for (int i = 0; i < meld->count; i++) {
				int t = meld->tiles[i];
				mj_blit_tile_scaled(t % 9 * 24, t / 9 * 40, 24, 40, 0,
						xs[seat] + i * 17, (seat == 0 ? 390 : 20) + k * 18, 16, 18);
			}
		}
	}
	for (int i = 0; i < m->p[0].hand_n; i++) {
		int tile = m->p[0].hand[i];
		int x = mj_hand_x(i, m->p[0].hand_n) * 4 / 5;
		int y = i == m->selected_tile ? 420 : 432;
		gfx_copy_masked(tile % 9 * 24, tile / 9 * 40, 24, 40, 11, x, y, 0, 0x03e0);
		if (m->riichi_selecting && riichi_ok && riichi_ok[i])
			mj_stroke_rect(0, x, y, 24, 40, 0x03e0, 1);
	}
	for (int i = 0; i < nr_btns; i++) {
		const struct mj_btn *b = &btns[i];
		int x = b->x * 4 / 5, y = b->y * 4 / 5, w = b->w * 4 / 5, h = b->h * 4 / 5;
		gfx_fill(x, y, w, h, 0, i == hover_btn ? 0x4230 : 0x2529);
		ui_draw_text(s, x + (w - ui_measure_text(b->label)) / 2, y + 6, b->label, white);
	}
	gfx_fill(571, 452, 62, 23, 0, 0x2529);
	ui_draw_text(s, 579, 454, "MENU", white);
	if (m->status_msg[0] && SDL_GetTicks() < m->status_until)
		ui_draw_text(s, (640 - ui_measure_text(m->status_msg)) / 2, 350, m->status_msg, white);
	gfx_update();
}

static void mj_render_table(const struct mj_match *m, const struct mj_btn *btns, int nr_btns,
		int hover_btn, const bool *riichi_ok)
{
	if (m->d2) {
		d2_mj_render(m, btns, nr_btns, hover_btn, riichi_ok);
		return;
	}
	/* 1. Table background from surf[10] (dai_1.gcc) */
	gfx_copy(0, 0, MJ_W, MJ_H, 10, 0, 0, 0);

	/* 2. Center info board from part01.gcc (surf[11] at (0, 344), 160x64) -> (320, 264) */
	gfx_copy_masked(0, 344, 160, 64, 11, 320, 264, 0, 0x00ff00);
	/* Round wind (East=0, South=1) & round number (1..4) at (324,270) & (352,270), 28x32 */
	gfx_copy_masked((m->round_wind & 1) * 28, 344 + 64, 28, 32, 11, 324, 270, 0, 0x00ff00);
	gfx_copy_masked((2 + (m->round_num & 3)) * 28, 344 + 64, 28, 32, 11, 352, 270, 0, 0x00ff00);
	/* Honba (x=410..434 before 本場), Riichi sticks (x=448..472 after ×), Remaining tiles (x=438..462) */
	int rem = max(0, m->wall_end - m->wall_pos);
	mj_draw_center_digits(m->honba, 2, 410, 270);
	mj_draw_center_digits(m->riichi_sticks, 2, 448, 288);
	mj_draw_center_digits(rem, 2, 438, 308);

	/* Riichi sticks on table edges */
	if (m->p[0].riichi) gfx_copy_masked(8, 344 + 160, 80, 8, 11, 360, 332, 0, 0x00ff00);
	if (m->p[1].riichi) gfx_copy_masked(0, 344 + 112, 8, 72, 11, 488, 260, 0, 0x00ff00);
	if (m->p[2].riichi) gfx_copy_masked(8, 344 + 160, 80, 8, 11, 360, 252, 0, 0x00ff00);
	if (m->p[3].riichi) gfx_copy_masked(0, 344 + 112, 8, 72, 11, 304, 260, 0, 0x00ff00);

	/* Dora indicator -> actual Dora tile panel (top-left next to wall) */
	gfx_blend_fill(164, 60, 128, 48, 0, 0x102218, 210);
	mj_stroke_rect(0, 164, 60, 128, 48, 0xd4a840, 1);
	ui_draw_text(gfx_get_surface(0), 170, 76, "DORA", (SDL_Color){ 255, 220, 90, 255 });
	{
		int col = m->dora_ind % 9, row = m->dora_ind / 9;
		gfx_copy_masked(216 + col * 24, row * 40, 24, 40, 11, 218, 64, 0, 0x00ff00);
		ui_draw_text(gfx_get_surface(0), 245, 76, ">", (SDL_Color){ 255, 220, 90, 255 });
		int dcol = m->dora_tile % 9, drow = m->dora_tile / 9;
		gfx_copy_masked(216 + dcol * 24, drow * 40, 24, 40, 11, 260, 64, 0, 0x00ff00);
	}

	/* 3. Character portraits + scores + winds (3 opponents + player badge) */
	static const int face_pos[4][2] = {
		{  12, 536 }, /* seat 0 (player score box) */
		{ 670,  10 }, /* seat 1 (Right / Shimocha) */
		{  12,  10 }, /* seat 2 (Top / Toimen) */
		{  12, 356 }, /* seat 3 (Left / Kamicha) */
	};
	for (int s = 1; s < 4; s++) {
		int fx = face_pos[s][0], fy = face_pos[s][1];
		gfx_blend_fill(fx - 2, fy - 2, 124, 168, 0,
				(m->turn == s) ? 0x3a2a10 : 0x101824, 210);
		mj_stroke_rect(0, fx - 2, fy - 2, 124, 168,
				(m->turn == s) ? 0xffd040 : 0x6080a0, 2);
		if (mj_assets[s].face) {
			int ex = (m->p[s].expr_id % 5) * 120;
			int ey = ((m->p[s].expr_id / 5) % 3) * 144;
			mj_blit_cg_alpha(mj_assets[s].face, ex, ey, 120, 144, 0, fx, fy);
			/* Nameplate */
			if (mj_assets[s].face->metrics.w >= 800) {
				mj_blit_cg_alpha(mj_assets[s].face, 720, 0, 104, 32, 0, fx + 8, fy + 112);
			}
			if (s == m->dealer && mj_assets[s].face->metrics.w >= 752) {
				mj_blit_cg_alpha(mj_assets[s].face, 720, 32, 32, 32, 0, fx + 2, fy + 2);
			}
		}
		int sw = (s - m->dealer + 4) % 4;
		char sbuf[48];
		snprintf(sbuf, sizeof(sbuf), "%s %d%s", mj_wind_kanji[sw], m->p[s].score,
				m->p[s].riichi ? " [R]" : "");
		ui_draw_text(gfx_get_surface(0), fx + 4, fy + 146, sbuf,
				(SDL_Color){ 255, 250, 220, 255 });
	}
	/* Player (seat 0) info box bottom-left */
	{
		int sw = (0 - m->dealer + 4) % 4;
		gfx_blend_fill(8, 532, 128, 60, 0, (m->turn == 0) ? 0x203a28 : 0x101824, 220);
		mj_stroke_rect(0, 8, 532, 128, 60, (m->turn == 0) ? 0x60ff90 : 0x6080a0, 2);
		char sbuf[48];
		snprintf(sbuf, sizeof(sbuf), "YOU (%s)%s", mj_wind_kanji[sw],
				(m->dealer == 0) ? " *" : "");
		ui_draw_text(gfx_get_surface(0), 16, 540, sbuf, (SDL_Color){ 160, 240, 255, 255 });
		snprintf(sbuf, sizeof(sbuf), "%d pts%s", m->p[0].score,
				m->p[0].riichi ? " [R]" : "");
		ui_draw_text(gfx_get_surface(0), 16, 564, sbuf, (SDL_Color){ 255, 245, 180, 255 });
	}

	/* 4. Discard ponds (6 tiles per row x up to 4 rows) */
	/* Seat 0 (Bottom) */
	for (int i = 0; i < m->p[0].discard_n; i++) {
		int t = m->p[0].discards[i];
		int dx = 312 + (i % 6) * 24;
		int dy = 342 + (i / 6) * 32;
		gfx_copy_masked(216 + (t % 9) * 24, (t / 9) * 40, 24, 40, 11, dx, dy, 0, 0x00ff00);
		if (m->p[0].discard_riichi[i])
			mj_stroke_rect(0, dx, dy, 24, 40, 0xff4040, 2);
	}
	/* Seat 1 (Right, going up) */
	for (int i = 0; i < m->p[1].discard_n; i++) {
		int t = m->p[1].discards[i];
		int dx = 508 + (i / 6) * 34;
		int dy = 340 - (i % 6) * 24;
		gfx_copy_masked((t % 9) * 36, 164 + (t / 9) * 32, 36, 32, 11, dx, dy, 0, 0x00ff00);
	}
	/* Seat 2 (Top, going left) */
	for (int i = 0; i < m->p[2].discard_n; i++) {
		int t = m->p[2].discards[i];
		int dx = 452 - (i % 6) * 24;
		int dy = 204 - (i / 6) * 32;
		gfx_copy_masked(432 + (t % 9) * 24, (t / 9) * 40, 24, 40, 11, dx, dy, 0, 0x00ff00);
	}
	/* Seat 3 (Left, going down) */
	for (int i = 0; i < m->p[3].discard_n; i++) {
		int t = m->p[3].discards[i];
		int dx = 256 - (i / 6) * 34;
		int dy = 212 + (i % 6) * 24;
		gfx_copy_masked(324 + (t % 9) * 36, 164 + (t / 9) * 32, 36, 32, 11, dx, dy, 0, 0x00ff00);
	}

	/* 5. Opponent closed hands (tile backs) + open melds */
	/* Top (seat 2) */
	for (int i = 0; i < m->p[2].hand_n; i++) {
		gfx_copy_masked(0, 296, 24, 40, 11, 200 + i * 24, 8, 0, 0x00ff00);
	}
	int top_mx = 540;
	for (int k = 0; k < m->p[2].meld_n; k++) {
		for (int j = 0; j < m->p[2].melds[k].count; j++) {
			int t = m->p[2].melds[k].tiles[j];
			gfx_copy_masked(432 + (t % 9) * 24, (t / 9) * 40, 24, 40, 11, top_mx, 8, 0, 0x00ff00);
			top_mx += 24;
		}
		top_mx += 4;
	}
	/* Right (seat 1) */
	for (int i = 0; i < m->p[1].hand_n; i++) {
		gfx_copy_masked(72, 296, 24, 48, 11, 760, 188 + i * 22, 0, 0x00ff00);
	}
	/* Left (seat 3) */
	for (int i = 0; i < m->p[3].hand_n; i++) {
		gfx_copy_masked(48, 296, 24, 48, 11, 148, 144 + i * 22, 0, 0x00ff00);
	}

	/* 6. Player (seat 0) open melds (bottom-right) */
	int pmx = 768;
	for (int k = 0; k < m->p[0].meld_n; k++) {
		for (int j = m->p[0].melds[k].count - 1; j >= 0; j--) {
			pmx -= 24;
			int t = m->p[0].melds[k].tiles[j];
			gfx_copy_masked(216 + (t % 9) * 24, (t / 9) * 40, 24, 40, 11, pmx, 548, 0, 0x00ff00);
		}
		pmx -= 6;
	}

	/* 7. Player (seat 0) standing hand: crisp 32x52 scaled tiles for effortless touch/mouse! */
	for (int i = 0; i < m->p[0].hand_n; i++) {
		int t = m->p[0].hand[i];
		int gap = (i == m->p[0].hand_n - 1 && (m->p[0].hand_n % 3 == 2)) ? 10 : 0;
		int tx = 148 + i * 33 + gap;
		int ty = (i == m->selected_tile) ? 526 : 540;
		mj_blit_tile_scaled((t % 9) * 24, (t / 9) * 40, 24, 40, 0, tx, ty, 32, 52);
		if (i == m->selected_tile) {
			mj_stroke_rect(0, tx - 1, ty - 1, 34, 54, 0xffe040, 2);
		} else if (m->riichi_selecting && riichi_ok && riichi_ok[i]) {
			mj_stroke_rect(0, tx - 1, ty - 1, 34, 54, 0x60ff80, 2);
		}
	}

	/* 8. Action buttons bar (y=474..514) */
	for (int i = 0; i < nr_btns; i++) {
		const struct mj_btn *b = &btns[i];
		uint32_t bg = (i == hover_btn) ? 0xd08820 : b->color;
		gfx_blend_fill(b->x, b->y, b->w, b->h, 0, bg, 235);
		mj_stroke_rect(0, b->x, b->y, b->w, b->h,
				(i == hover_btn) ? 0xffff80 : 0xe0e8f0, 2);
		int tw = ui_measure_text(b->label);
		ui_draw_text(gfx_get_surface(0), b->x + max(4, (b->w - tw) / 2), b->y + 10,
				b->label, (SDL_Color){ 255, 255, 255, 255 });
	}

	/* 9. Top-right MENU button */
	gfx_blend_fill(714, 566, 78, 28, 0, 0x382028, 220);
	mj_stroke_rect(0, 714, 566, 78, 28, 0xc0a0a0, 1);
	ui_draw_text(gfx_get_surface(0), 730, 572, "MENU", (SDL_Color){ 255, 230, 230, 255 });

	/* 10. Status toast (e.g. Riichi / Pon / Tenpai hint) */
	if (m->status_msg[0] && SDL_GetTicks() < m->status_until) {
		int tw = ui_measure_text(m->status_msg);
		int bw = max(180, tw + 24);
		int bx = (MJ_W - bw) / 2;
		gfx_blend_fill(bx, 434, bw, 30, 0, 0x101828, 220);
		mj_stroke_rect(0, bx, 434, bw, 30, 0xffd060, 1);
		ui_draw_text(gfx_get_surface(0), bx + 12, 441, m->status_msg,
				(SDL_Color){ 255, 240, 160, 255 });
	}

	gfx_update();
}

static void mj_set_status(struct mj_match *m, const char *msg, uint32_t ms)
{
	snprintf(m->status_msg, sizeof(m->status_msg), "%s", msg);
	m->status_until = SDL_GetTicks() + ms;
}

static bool mj_pause_menu(const struct mj_match *m)
{
	/* Returns true if player chose to quit match and go to ranking */
	int w = m->d2 ? 640 : MJ_W, h = m->d2 ? 480 : MJ_H;
	gfx_copy(0, 0, w, h, 0, 0, 0, 14);
	bool quit = false;
	bool dirty = true;
	bool prev_lmb = false, prev_rmb = false;
	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);

	while (!vm_restart_requested()) {
		vm_peek();
		int mx, my;
		mj_match_cursor(m, &mx, &my);
		bool lmb = input_down(INPUT_ACTIVATE);
		bool rmb = input_down(INPUT_CANCEL);
		if (rmb && !prev_rmb) {
			_input_wait_until_up(INPUT_CANCEL);
			quit = false;
			break;
		}
		if (lmb && !prev_lmb) {
			if (mx >= 280 && mx <= 520 && my >= 250 && my <= 296) {
				_input_wait_until_up(INPUT_ACTIVATE);
				quit = false;
				break;
			}
			if (mx >= 280 && mx <= 520 && my >= 312 && my <= 358) {
				_input_wait_until_up(INPUT_ACTIVATE);
				quit = true;
				break;
			}
		}
		prev_lmb = lmb;
		prev_rmb = rmb;

		if (dirty) {
			int scale = m->d2 ? 4 : 5;
			gfx_copy(0, 0, w, h, 14, 0, 0, 0);
			gfx_blend_fill(240 * scale / 5, 196 * scale / 5, 320 * scale / 5, 192 * scale / 5, 0, 0x101828, 235);
			mj_stroke_rect(0, 240 * scale / 5, 196 * scale / 5, 320 * scale / 5, 192 * scale / 5, 0xd0a840, 2);
			ui_draw_text(gfx_get_surface(0), 336 * scale / 5, 212 * scale / 5, "MAHJONG MENU",
					(SDL_Color){ 255, 225, 120, 255 });
			gfx_blend_fill(280 * scale / 5, 250 * scale / 5, 240 * scale / 5, 46 * scale / 5, 0, 0x204830, 240);
			mj_stroke_rect(0, 280 * scale / 5, 250 * scale / 5, 240 * scale / 5, 46 * scale / 5, 0x90e0a0, 2);
			ui_draw_text(gfx_get_surface(0), 342 * scale / 5, 264 * scale / 5, "RESUME MATCH",
					(SDL_Color){ 255, 255, 255, 255 });
			gfx_blend_fill(280 * scale / 5, 312 * scale / 5, 240 * scale / 5, 46 * scale / 5, 0, 0x602028, 240);
			mj_stroke_rect(0, 280 * scale / 5, 312 * scale / 5, 240 * scale / 5, 46 * scale / 5, 0xf09090, 2);
			ui_draw_text(gfx_get_surface(0), 312 * scale / 5, 326 * scale / 5, "END MATCH -> RESULTS",
					(SDL_Color){ 255, 255, 255, 255 });
			gfx_update();
			dirty = false;
		}
		vm_delay(16);
	}
	gfx_copy(0, 0, w, h, 14, 0, 0, 0);
	gfx_update();
	return quit;
}

static uint32_t mj_result_color(const struct mj_match *m, uint32_t rgb)
{
	if (!m->d2)
		return rgb;
	return ((rgb >> 9) & 0x7c00) | ((rgb >> 6) & 0x03e0) | ((rgb >> 3) & 0x001f);
}

static void mj_show_hand_result(const struct mj_match *m, int winner, int loser,
		int win_tile, bool is_tsumo, const struct mj_yaku_result *yr, const int deltas[4])
{
	if (!m->d2)
		audio_se_play("janse3_29.wav", 0);
	int w = m->d2 ? 540 : 640, h = m->d2 ? 375 : 408;
	gfx_blend_fill(80, 96, w, h, 0, mj_result_color(m, 0x0c1422), 238);
	mj_stroke_rect(0, 80, 96, w, h, mj_result_color(m, 0xe8b848), 2);

	SDL_Surface *s0 = gfx_get_surface(0);
	SDL_Color gold  = { 255, 225, 100, 255 };
	SDL_Color white = { 245, 245, 245, 255 };
	SDL_Color cyan  = { 150, 225, 255, 255 };
	SDL_Color green = { 130, 255, 160, 255 };
	SDL_Color red   = { 255, 130, 130, 255 };

	char title[128];
	if (winner >= 0 && yr && yr->valid) {
		snprintf(title, sizeof(title), "%s - %s!  %d Han %d Fu  (%d pts)",
				(winner == 0) ? "YOU" : (winner == 1 ? "RIGHT" : (winner == 2 ? "TOP" : "LEFT")),
				is_tsumo ? "TSUMO" : "RON", yr->han, yr->fu,
				is_tsumo ? (deltas[winner]) : yr->points_ron);
		ui_draw_text(s0, 108, 114, title, gold);

		/* Draw winning hand tiles */
		int tx = 108;
		const struct mj_player *wp = &m->p[winner];
		for (int i = 0; i < wp->hand_n; i++) {
			int t = wp->hand[i];
			mj_blit_tile_scaled((t % 9) * 24, (t / 9) * 40, 24, 40, 0, tx, 148, 28, 44);
			tx += 29;
		}
		if (!is_tsumo && win_tile >= 0) {
			tx += 8;
			mj_blit_tile_scaled((win_tile % 9) * 24, (win_tile / 9) * 40, 24, 40, 0, tx, 148, 28, 44);
			mj_stroke_rect(0, tx - 1, 147, 30, 46, mj_result_color(m, 0xffd040), 2);
			tx += 34;
		}
		for (int k = 0; k < wp->meld_n; k++) {
			tx += 8;
			for (int j = 0; j < wp->melds[k].count; j++) {
				int t = wp->melds[k].tiles[j];
				mj_blit_tile_scaled(216 + (t % 9) * 24, (t / 9) * 40, 24, 40, 0, tx, 152, 24, 40);
				tx += 25;
			}
		}

		ui_draw_text(s0, 108, 208, yr->yaku_text, cyan);
		if (!is_tsumo && loser >= 0) {
			char lbuf[64];
			snprintf(lbuf, sizeof(lbuf), "Dealt in by: %s",
					loser == 0 ? "YOU" : (loser == 1 ? "RIGHT" : (loser == 2 ? "TOP" : "LEFT")));
			ui_draw_text(s0, 108, 232, lbuf, red);
		}
	} else {
		ui_draw_text(s0, 290, 128, "RYUUKYOKU (Exhaustive Draw)", gold);
	}

	/* Scoreboard */
	static const char *snames[4] = { "YOU (Bottom)", "Shimocha (Right)", "Toimen (Top)", "Kamicha (Left)" };
	for (int s = 0; s < 4; s++) {
		char row[96];
		snprintf(row, sizeof(row), "%-18s : %6d pts  (%+d)",
				snames[s], m->p[s].score, deltas[s]);
		ui_draw_text(s0, 140, 280 + s * 34, row,
				deltas[s] > 0 ? green : (deltas[s] < 0 ? red : white));
	}
	ui_draw_text(s0, 260, m->d2 ? 446 : 456, "Tap / Click / Enter to continue", gold);
	gfx_update();

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);
	while (!vm_restart_requested()) {
		vm_peek();
		if (input_down(INPUT_ACTIVATE) || input_down(INPUT_CANCEL) || input_down(INPUT_CTRL)) {
			_input_wait_until_up(INPUT_ACTIVATE);
			_input_wait_until_up(INPUT_CANCEL);
			break;
		}
		vm_delay(16);
	}
}

static void mj_deal_hand(struct mj_match *m)
{
	/* Build & Fisher-Yates shuffle 136 tiles */
	int idx = 0;
	for (int t = 0; t < MJ_TILE_KINDS; t++) {
		for (int c = 0; c < 4; c++)
			m->wall[idx++] = t;
	}
	for (int i = MJ_WALL_SIZE - 1; i > 0; i--) {
		int j = rand() % (i + 1);
		int tmp = m->wall[i];
		m->wall[i] = m->wall[j];
		m->wall[j] = tmp;
	}
	m->wall_pos = 0;
	m->wall_end = MJ_WALL_SIZE - MJ_DEAD_WALL;
	m->dora_ind = m->wall[MJ_WALL_SIZE - 5];
	m->dora_tile = mj_dora_from_indicator(m->dora_ind);

	for (int s = 0; s < 4; s++) {
		m->p[s].hand_n = 0;
		m->p[s].discard_n = 0;
		m->p[s].meld_n = 0;
		m->p[s].riichi = false;
		m->p[s].ippatsu = false;
		m->p[s].menzen = true;
		m->p[s].expr_id = 0;
		for (int k = 0; k < 13; k++) {
			m->p[s].hand[m->p[s].hand_n++] = m->wall[m->wall_pos++];
		}
		mj_sort_hand(m->p[s].hand, m->p[s].hand_n);
	}
	m->turn = m->dealer;
	m->last_discard_seat = -1;
	m->last_discard_tile = -1;
	m->selected_tile = -1;
	m->riichi_selecting = false;
}

static int mj_find_pon_available(const struct mj_player *pl, int tile)
{
	if (pl->riichi || pl->meld_n >= 4) return 0;
	int c = 0;
	for (int i = 0; i < pl->hand_n; i++)
		if (pl->hand[i] == tile) c++;
	return c >= 2 ? 1 : 0;
}

static int mj_find_chi_available(const struct mj_player *pl, int tile, int out_pair[2])
{
	if (pl->riichi || pl->meld_n >= 4 || tile >= 27) return 0;
	int r = tile % 9;
	bool has[9] = {0};
	int base = (tile / 9) * 9;
	for (int i = 0; i < pl->hand_n; i++) {
		if (pl->hand[i] >= base && pl->hand[i] < base + 9)
			has[pl->hand[i] - base] = true;
	}
	if (r >= 2 && has[r - 2] && has[r - 1]) {
		out_pair[0] = tile - 2; out_pair[1] = tile - 1; return 1;
	}
	if (r >= 1 && r <= 7 && has[r - 1] && has[r + 1]) {
		out_pair[0] = tile - 1; out_pair[1] = tile + 1; return 1;
	}
	if (r <= 6 && has[r + 1] && has[r + 2]) {
		out_pair[0] = tile + 1; out_pair[1] = tile + 2; return 1;
	}
	return 0;
}

static void mj_remove_tile_once(struct mj_player *pl, int tile)
{
	for (int i = 0; i < pl->hand_n; i++) {
		if (pl->hand[i] == tile) {
			for (int j = i; j < pl->hand_n - 1; j++)
				pl->hand[j] = pl->hand[j + 1];
			pl->hand_n--;
			return;
		}
	}
}

static void mj_run_match(int building_id, const int *opponents, int *result_order)
{
	struct mj_match m = {0};
	m.building_id = building_id;
	m.d2 = opponents != NULL;
	m.allow_kuitan = m.d2 || mem_get_var4(40) != 0;
	m.allow_agari_yame = !m.d2 && mem_get_var4(41) != 0;
	m.is_hanchan = !m.d2 && mem_get_var4(42) != 0;
	m.round_wind = 0;
	m.round_num = 0;
	m.dealer = 0;
	m.honba = 0;
	m.riichi_sticks = 0;

	for (int s = 0; s < 4; s++) {
		m.p[s].char_id = m.d2 ? (s ? opponents[s - 1] : 0) : (int)mem_get_var4((uint32_t)s);
		m.p[s].score = 25000;
	}

	/* Ensure core mahjong graphics are loaded even if called outside MAHJONGG.MES */
	if (!gfx.surface[10].s || !gfx.surface[11].s) {
		WARNING("mj_run_match: surfaces 10/11 missing");
	}

	int max_winds = m.is_hanchan ? 2 : 1;
	bool match_quit = false;

	while (m.round_wind < max_winds && !match_quit && !vm_restart_requested()) {
		mj_deal_hand(&m);
		bool hand_done = false;
		bool need_draw = true;

		while (!hand_done && !match_quit && !vm_restart_requested()) {
			int cur = m.turn;
			int seat_wind = (cur - m.dealer + 4) % 4;

			if (need_draw) {
				if (m.wall_pos >= m.wall_end) {
					/* Exhaustive draw (Ryuukyoku) */
					int deltas[4] = {0};
					bool tp[4] = {0};
					int n_tp = 0;
					for (int s = 0; s < 4; s++) {
						tp[s] = mj_is_tenpai(&m.p[s], NULL);
						if (tp[s]) n_tp++;
					}
					if (n_tp > 0 && n_tp < 4) {
						int gain = 3000 / n_tp;
						int pay = 3000 / (4 - n_tp);
						for (int s = 0; s < 4; s++) {
							deltas[s] = tp[s] ? gain : -pay;
							m.p[s].score += deltas[s];
						}
					}
					mj_render_table(&m, NULL, 0, -1, NULL);
					mj_show_hand_result(&m, -1, -1, -1, false, NULL, deltas);
					if (tp[m.dealer]) {
						m.honba++;
					} else {
						m.honba++;
						m.dealer = (m.dealer + 1) % 4;
						m.round_num++;
						if (m.round_num >= 4) { m.round_num = 0; m.round_wind++; }
					}
					hand_done = true;
					break;
				}
				m.p[cur].hand[m.p[cur].hand_n++] = m.wall[m.wall_pos++];
			}
			need_draw = true;

			int drawn_tile = m.p[cur].hand[m.p[cur].hand_n - 1];
			struct mj_yaku_result tsumo_yr = mj_evaluate_win(&m.p[cur], drawn_tile,
					true, m.round_wind, seat_wind, m.dora_tile, m.allow_kuitan);

			int discard_idx = -1;

			if (cur == 0) {
				/* ===== HUMAN PLAYER TURN ===== */
				bool riichi_ok[14] = {0};
				bool can_riichi = false;
				if (!m.p[0].riichi && m.p[0].menzen && m.p[0].score >= 1000
						&& (m.wall_end - m.wall_pos) >= 4) {
					for (int i = 0; i < m.p[0].hand_n; i++) {
						struct mj_player tmp = m.p[0];
						tmp.hand[i] = tmp.hand[tmp.hand_n - 1];
						tmp.hand_n--;
						if (mj_is_tenpai(&tmp, NULL)) {
							riichi_ok[i] = true;
							can_riichi = true;
						}
					}
				}

				/* Check Ankan */
				int ankan_tile = -1;
				if (m.p[0].meld_n < 4 && (m.wall_end - m.wall_pos) >= 2 && !m.p[0].riichi) {
					int cnt[MJ_TILE_KINDS] = {0};
					for (int i = 0; i < m.p[0].hand_n; i++) cnt[m.p[0].hand[i]]++;
					for (int t = 0; t < MJ_TILE_KINDS; t++) {
						if (cnt[t] == 4) { ankan_tile = t; break; }
					}
				}

				/* If player is already in Riichi and cannot Tsumo, auto-tsumogiri cleanly after short pause */
				if (m.p[0].riichi && !tsumo_yr.valid) {
					m.selected_tile = m.p[0].hand_n - 1;
					mj_render_table(&m, NULL, 0, -1, NULL);
					vm_delay(320);
					discard_idx = m.p[0].hand_n - 1;
				} else {
					struct mj_btn btns[4];
					int nb = 0;
					if (tsumo_yr.valid) {
						btns[nb++] = (struct mj_btn){ 1, 510, 474, 110, 38, "TSUMO!", 0xa82020 };
					}
					if (can_riichi) {
						btns[nb++] = (struct mj_btn){ 2, 388, 474, 110, 38, "RIICHI", 0x206090 };
					}
					if (ankan_tile >= 0) {
						btns[nb++] = (struct mj_btn){ 3, 266, 474, 110, 38, "KAN", 0x305830 };
					}
					if (m.selected_tile < 0 || m.selected_tile >= m.p[0].hand_n)
						m.selected_tile = m.p[0].hand_n - 1;

					bool dirty = true;
					int hover_btn = -1;
					bool prev_lmb = false, prev_rmb = false;
					bool prev_left = false, prev_right = false;
					bool did_tsumo = false;

					_input_wait_until_up(INPUT_ACTIVATE);
					_input_wait_until_up(INPUT_CANCEL);

					while (discard_idx < 0 && !did_tsumo && !match_quit && !vm_restart_requested()) {
						vm_peek();
						int mx, my;
						mj_match_cursor(&m, &mx, &my);

						bool left = input_down(INPUT_LEFT);
						bool right = input_down(INPUT_RIGHT);
						if (left && !prev_left) {
							m.selected_tile = (m.selected_tile + m.p[0].hand_n - 1) % m.p[0].hand_n;
							dirty = true;
						} else if (right && !prev_right) {
							m.selected_tile = (m.selected_tile + 1) % m.p[0].hand_n;
							dirty = true;
						}
						prev_left = left;
						prev_right = right;

						int nhb = -1;
						for (int i = 0; i < nb; i++) {
							if (mx >= btns[i].x && mx <= btns[i].x + btns[i].w
									&& my >= btns[i].y && my <= btns[i].y + btns[i].h) {
								nhb = i;
								break;
							}
						}
						if (nhb != hover_btn) { hover_btn = nhb; dirty = true; }

						bool lmb = input_down(INPUT_ACTIVATE);
						bool rmb = input_down(INPUT_CANCEL);

						if (rmb && !prev_rmb) {
							_input_wait_until_up(INPUT_CANCEL);
							if (m.riichi_selecting) {
								m.riichi_selecting = false;
								dirty = true;
							} else {
								if (mj_pause_menu(&m)) { match_quit = true; break; }
								dirty = true;
							}
						}

						if (lmb && !prev_lmb) {
							/* MENU button */
							if (mx >= 714 && mx <= 792 && my >= 566 && my <= 594) {
								_input_wait_until_up(INPUT_ACTIVATE);
								if (mj_pause_menu(&m)) { match_quit = true; break; }
								dirty = true;
							} else if (nhb >= 0) {
								int bid = btns[nhb].id;
								_input_wait_until_up(INPUT_ACTIVATE);
								if (bid == 1) {
									did_tsumo = true;
								} else if (bid == 2) {
									m.riichi_selecting = !m.riichi_selecting;
									if (m.riichi_selecting) {
										mj_set_status(&m, "Select a green-highlighted tile to declare RIICHI", 3000);
									}
									dirty = true;
								} else if (bid == 3 && ankan_tile >= 0) {
									for (int k = 0; k < 4; k++) mj_remove_tile_once(&m.p[0], ankan_tile);
									struct mj_meld *ml = &m.p[0].melds[m.p[0].meld_n++];
									ml->type = MELD_ANKAN;
									ml->count = 4;
									ml->from_seat = 0;
									for (int k = 0; k < 4; k++) ml->tiles[k] = ankan_tile;
									m.p[0].hand[m.p[0].hand_n++] = m.wall[m.wall_pos++];
									mj_sort_hand(m.p[0].hand, m.p[0].hand_n - 1);
									ankan_tile = -1;
									nb = 0;
									dirty = true;
								}
							} else if (my >= 520 && my <= 598) {
								/* Hit-test player tiles */
								int hit_i = -1;
								for (int i = 0; i < m.p[0].hand_n; i++) {
									int tx = mj_hand_x(i, m.p[0].hand_n);
									if (mx >= tx && mx < tx + 33) { hit_i = i; break; }
								}
								if (hit_i >= 0) {
									if (m.riichi_selecting) {
										if (riichi_ok[hit_i]) {
											m.p[0].riichi = true;
											m.p[0].ippatsu = true;
											m.p[0].score -= 1000;
											m.riichi_sticks++;
											m.riichi_selecting = false;
											mj_set_status(&m, "RIICHI!", 1500);
											if (!m.d2)
												audio_se_play("janse3_38.wav", 0);
											discard_idx = hit_i;
										}
									} else if (hit_i == m.selected_tile) {
										discard_idx = hit_i;
									} else {
										m.selected_tile = hit_i;
										dirty = true;
									}
								}
							} else if (m.selected_tile >= 0 && m.selected_tile < m.p[0].hand_n
									&& mx < 10 && my < 10) {
								/* Keyboard Enter when cursor hasn't moved */
								discard_idx = m.selected_tile;
							}
						}
						prev_lmb = lmb;
						prev_rmb = rmb;

						if (dirty) {
							mj_render_table(&m, btns, nb, hover_btn, riichi_ok);
							dirty = false;
						}
						vm_delay(16);
					}

					if (match_quit || vm_restart_requested())
						break;

					if (did_tsumo) {
						if (!m.d2)
							mj_show_cutin(0, 1, "TSUMO!");
						int deltas[4] = {0};
						for (int s = 1; s < 4; s++) {
							int pay = (s == m.dealer) ? tsumo_yr.points_tsumo_oya : tsumo_yr.points_tsumo_ko;
							pay += m.honba * 100;
							deltas[s] -= pay;
							deltas[0] += pay;
						}
						deltas[0] += m.riichi_sticks * 1000;
						m.riichi_sticks = 0;
						for (int s = 0; s < 4; s++) m.p[s].score += deltas[s];
						mj_show_hand_result(&m, 0, -1, drawn_tile, true, &tsumo_yr, deltas);
						if (m.dealer == 0) {
							m.honba++;
							if (m.allow_agari_yame && m.round_wind == max_winds - 1 && m.round_num == 3)
								m.round_wind = max_winds;
						} else {
							m.honba = 0;
							m.dealer = (m.dealer + 1) % 4;
							m.round_num++;
							if (m.round_num >= 4) { m.round_num = 0; m.round_wind++; }
						}
						hand_done = true;
						break;
					}
				}
			} else {
				/* ===== AI OPPONENT TURN ===== */
				if (tsumo_yr.valid) {
					m.p[cur].expr_id = 2;
					if (!m.d2)
						mj_show_cutin(cur, 1, "TSUMO!");
					int deltas[4] = {0};
					for (int s = 0; s < 4; s++) {
						if (s == cur) continue;
						int pay = (s == m.dealer) ? tsumo_yr.points_tsumo_oya : tsumo_yr.points_tsumo_ko;
						pay += m.honba * 100;
						deltas[s] -= pay;
						deltas[cur] += pay;
					}
					deltas[cur] += m.riichi_sticks * 1000;
					m.riichi_sticks = 0;
					for (int s = 0; s < 4; s++) m.p[s].score += deltas[s];
					mj_show_hand_result(&m, cur, -1, drawn_tile, true, &tsumo_yr, deltas);
					if (m.dealer == cur) {
						m.honba++;
					} else {
						m.honba = 0;
						m.dealer = (m.dealer + 1) % 4;
						m.round_num++;
						if (m.round_num >= 4) { m.round_num = 0; m.round_wind++; }
					}
					hand_done = true;
					break;
				}

				/* AI Riichi check */
				discard_idx = mj_ai_pick_discard(&m.p[cur], m.round_wind, seat_wind, m.dora_tile);
				if (!m.p[cur].riichi && m.p[cur].menzen && m.p[cur].score >= 1000
						&& (m.wall_end - m.wall_pos) >= 8) {
					struct mj_player tmp = m.p[cur];
					tmp.hand[discard_idx] = tmp.hand[tmp.hand_n - 1];
					tmp.hand_n--;
					if (mj_is_tenpai(&tmp, NULL)) {
						m.p[cur].riichi = true;
						m.p[cur].ippatsu = true;
						m.p[cur].score -= 1000;
						m.riichi_sticks++;
						m.p[cur].expr_id = 1;
						if (!m.d2)
							mj_show_cutin(cur, 0, "RIICHI!");
					}
				}
				mj_render_table(&m, NULL, 0, -1, NULL);
				vm_peek();
				vm_delay(120);
			}

			if (match_quit || vm_restart_requested())
				break;

			/* Execute discard */
			if (discard_idx < 0 || discard_idx >= m.p[cur].hand_n)
				discard_idx = m.p[cur].hand_n - 1;
			int tile = m.p[cur].hand[discard_idx];
			for (int j = discard_idx; j < m.p[cur].hand_n - 1; j++)
				m.p[cur].hand[j] = m.p[cur].hand[j + 1];
			m.p[cur].hand_n--;
			mj_sort_hand(m.p[cur].hand, m.p[cur].hand_n);

			if (m.p[cur].discard_n < 32) {
				bool is_r = m.p[cur].riichi && m.p[cur].ippatsu;
				m.p[cur].discards[m.p[cur].discard_n] = tile;
				m.p[cur].discard_riichi[m.p[cur].discard_n] = is_r;
				m.p[cur].discard_n++;
			}
			m.p[cur].ippatsu = false;
			m.last_discard_seat = cur;
			m.last_discard_tile = tile;
			m.selected_tile = -1;
			if (!m.d2)
				audio_se_play("janse3_25.wav", 0);

			/* Check Ron / Pon / Chi from other seats! */
			bool claimed = false;

			/* 1. Check Ron (human first, then AI in turn order) */
			for (int off = 1; off <= 3 && !claimed; off++) {
				int s = (cur + off) % 4;
				int sw = (s - m.dealer + 4) % 4;
				struct mj_yaku_result ryr = mj_evaluate_win(&m.p[s], tile,
						false, m.round_wind, sw, m.dora_tile, m.allow_kuitan);
				if (!ryr.valid)
					continue;
				bool do_ron = true;
				if (s == 0) {
					/* Offer RON / PASS buttons to player */
					struct mj_btn rbtns[2] = {
						{ 1, 460, 474, 110, 38, "RON!", 0xb82020 },
						{ 0, 582, 474, 100, 38, "PASS", 0x384458 },
					};
					int hb = -1;
					bool plmb = false, dirty = true;
					do_ron = false;
					_input_wait_until_up(INPUT_ACTIVATE);
					while (!vm_restart_requested()) {
						vm_peek();
						int mx, my;
						mj_match_cursor(&m, &mx, &my);
						int nh = -1;
						for (int k = 0; k < 2; k++) {
							if (mx >= rbtns[k].x && mx <= rbtns[k].x + rbtns[k].w
									&& my >= rbtns[k].y && my <= rbtns[k].y + rbtns[k].h)
								nh = k;
						}
						if (nh != hb) { hb = nh; dirty = true; }
						bool lmb = input_down(INPUT_ACTIVATE);
						if (input_down(INPUT_CANCEL)) {
							_input_wait_until_up(INPUT_CANCEL);
							do_ron = false;
							break;
						}
						if (lmb && !plmb && nh >= 0) {
							_input_wait_until_up(INPUT_ACTIVATE);
							do_ron = (rbtns[nh].id == 1);
							break;
						}
						plmb = lmb;
						if (dirty) {
							mj_render_table(&m, rbtns, 2, hb, NULL);
							dirty = false;
						}
						vm_delay(16);
					}
				}
				if (do_ron) {
					if (!m.d2) {
						if (s > 0) mj_show_cutin(s, 1, "RON!");
						else if (cur > 0) mj_show_cutin(cur, 2, "RON!");
					}
					int deltas[4] = {0};
					int pay = ryr.points_ron + m.honba * 300;
					deltas[cur] -= pay;
					deltas[s] += pay + m.riichi_sticks * 1000;
					m.riichi_sticks = 0;
					for (int k = 0; k < 4; k++) m.p[k].score += deltas[k];
					mj_show_hand_result(&m, s, cur, tile, false, &ryr, deltas);
					if (m.dealer == s) {
						m.honba++;
						if (s == 0 && m.allow_agari_yame && m.round_wind == max_winds - 1 && m.round_num == 3)
							m.round_wind = max_winds;
					} else {
						m.honba = 0;
						m.dealer = (m.dealer + 1) % 4;
						m.round_num++;
						if (m.round_num >= 4) { m.round_num = 0; m.round_wind++; }
					}
					hand_done = true;
					claimed = true;
					break;
				}
			}

			/* 2. Offer Pon / Chi to human player (seat 0) */
			if (!claimed && cur != 0 && (m.wall_end - m.wall_pos) > 0) {
				int can_pon = mj_find_pon_available(&m.p[0], tile);
				int chi_pair[2] = {0, 0};
				int can_chi = (cur == 3) ? mj_find_chi_available(&m.p[0], tile, chi_pair) : 0;
				if (can_pon || can_chi) {
					struct mj_btn cbtns[3];
					int nb = 0;
					if (can_pon) cbtns[nb++] = (struct mj_btn){ 1, 350, 474, 100, 38, "PON", 0x206840 };
					if (can_chi) cbtns[nb++] = (struct mj_btn){ 2, 460, 474, 100, 38, "CHI", 0x285880 };
					cbtns[nb++] = (struct mj_btn){ 0, 570, 474, 100, 38, "PASS", 0x384458 };
					int choice = 0;
					int hb = -1;
					bool plmb = false, dirty = true;
					_input_wait_until_up(INPUT_ACTIVATE);
					while (!vm_restart_requested()) {
						vm_peek();
						int mx, my;
						mj_match_cursor(&m, &mx, &my);
						int nh = -1;
						for (int k = 0; k < nb; k++) {
							if (mx >= cbtns[k].x && mx <= cbtns[k].x + cbtns[k].w
									&& my >= cbtns[k].y && my <= cbtns[k].y + cbtns[k].h)
								nh = k;
						}
						if (nh != hb) { hb = nh; dirty = true; }
						bool lmb = input_down(INPUT_ACTIVATE);
						if (input_down(INPUT_CANCEL)) {
							_input_wait_until_up(INPUT_CANCEL);
							choice = 0;
							break;
						}
						if (lmb && !plmb && nh >= 0) {
							_input_wait_until_up(INPUT_ACTIVATE);
							choice = cbtns[nh].id;
							break;
						}
						plmb = lmb;
						if (dirty) {
							mj_render_table(&m, cbtns, nb, hb, NULL);
							dirty = false;
						}
						vm_delay(16);
					}
					if (choice == 1) {
						mj_remove_tile_once(&m.p[0], tile);
						mj_remove_tile_once(&m.p[0], tile);
						struct mj_meld *ml = &m.p[0].melds[m.p[0].meld_n++];
						ml->type = MELD_PON; ml->count = 3; ml->from_seat = cur;
						ml->tiles[0] = ml->tiles[1] = ml->tiles[2] = tile;
						m.p[0].menzen = false;
						for (int s = 0; s < 4; s++) m.p[s].ippatsu = false;
						if (m.p[cur].discard_n > 0) m.p[cur].discard_n--;
						m.turn = 0;
						need_draw = false;
						claimed = true;
						mj_set_status(&m, "PON!", 1200);
					} else if (choice == 2) {
						mj_remove_tile_once(&m.p[0], chi_pair[0]);
						mj_remove_tile_once(&m.p[0], chi_pair[1]);
						struct mj_meld *ml = &m.p[0].melds[m.p[0].meld_n++];
						ml->type = MELD_CHI; ml->count = 3; ml->from_seat = cur;
						ml->tiles[0] = chi_pair[0]; ml->tiles[1] = tile; ml->tiles[2] = chi_pair[1];
						mj_sort_hand(ml->tiles, 3);
						m.p[0].menzen = false;
						for (int s = 0; s < 4; s++) m.p[s].ippatsu = false;
						if (m.p[cur].discard_n > 0) m.p[cur].discard_n--;
						m.turn = 0;
						need_draw = false;
						claimed = true;
						mj_set_status(&m, "CHI!", 1200);
					}
				}
			}

			/* Check bust (tobi <= 0 points) */
			if (hand_done) {
				for (int s = 0; s < 4; s++) {
					if (m.p[s].score < 0) {
						m.round_wind = max_winds;
						break;
					}
				}
			} else if (!claimed) {
				m.turn = (cur + 1) % 4;
			}
		}
	}

	/* Compute final rankings (leftover riichi sticks go to 1st place; tiebreak by seat 0..3) */
	int order[4] = { 0, 1, 2, 3 };
	for (int i = 0; i < 4; i++) {
		for (int j = i + 1; j < 4; j++) {
			int sa = order[i], sb = order[j];
			if (m.p[sb].score > m.p[sa].score
					|| (m.p[sb].score == m.p[sa].score && sb < sa)) {
				order[i] = sb;
				order[j] = sa;
			}
		}
	}
	m.p[order[0]].score += m.riichi_sticks * 1000;
	if (result_order) {
		memcpy(result_order, order, sizeof(order));
		return;
	}
	for (int r = 0; r < 4; r++) {
		int s = order[r];
		mj_last_rank_seats[r] = s;
		mj_last_rank_chars[r] = m.p[s].char_id;
		mj_last_scores[r] = m.p[s].score;
		mem_set_var4((uint32_t)(12 + r), (uint8_t)m.p[s].char_id);
		mem_set_var4((uint32_t)(84 + r), (uint8_t)s);
	}
}

void d2_mj_run(const int opponents[3], int order[4])
{
	mj_run_match(0, opponents, order);
}

/* ======================== UTIL[1000] Dispatcher ======================== */

void dj3_util_mahjong(struct param_list *params)
{
	uint32_t sub = params->nr_params > 1 ? vm_expr_param(params, 1) : 0;
	switch (sub) {
	case 59: /* Single-player mode init */
		mem_set_var4(49, 0);
		mem_set_var4(48, 1);
		mem_set_var16(18, 0);
		break;
	case 50: /* Net mode lobby (not supported on mobile -> clean cancel back to Title) */
		mem_set_var4(49, 0);
		mem_set_var16(18, 0);
		break;
	case 51: /* Net match init */
		mem_set_var16(18, 0);
		break;
	case 101: /* Readiness check -> returns 15 (nonzero) so MAHJONGG.MES proceeds */
		mem_set_var16(18, 15);
		break;
	case 102:
		break;
	case 200: { /* Mahjong Draw subcommands (0=blit, 50=load gcc, 70=fade-in) */
		uint32_t dop = params->nr_params > 2 ? vm_expr_param(params, 2) : 0;
		if (dop == 0 && params->nr_params >= 11) {
			unsigned dst = vm_expr_param(params, 3);
			int dx = (int)vm_expr_param(params, 4);
			int dy = (int)vm_expr_param(params, 5);
			int w  = (int)vm_expr_param(params, 6);
			int h  = (int)vm_expr_param(params, 7);
			unsigned src = vm_expr_param(params, 8);
			int sx = (int)vm_expr_param(params, 9);
			int sy = (int)vm_expr_param(params, 10);
			gfx_copy(sx, sy, w, h, src, dx, dy, dst);
			if (dst == 0) gfx_update();
		} else if (dop == 50 && params->nr_params >= 7 && params->params[3].type == MES_PARAM_STRING) {
			const char *fn = vm_string_param(params, 3);
			unsigned dst = vm_expr_param(params, 4);
			int dx = (int)vm_expr_param(params, 5);
			int dy = (int)vm_expr_param(params, 6);
			struct cg *cg = asset_cg_load(fn);
			if (cg) {
				gfx_draw_cg_at(dst, cg, dx, dy);
				cg_free(cg);
			}
		} else if (dop == 70 && params->nr_params >= 8) {
			unsigned src = vm_expr_param(params, 3);
			gfx_copy(0, 0, MJ_W, MJ_H, 0, 0, 0, 14);
			for (unsigned a = 16; a < 256; a += 16) {
				gfx_direct_crossfade(14, src, 0, (uint8_t)a);
				vm_peek();
				if (vm_restart_requested()) break;
				vm_delay(16);
			}
			gfx_copy(0, 0, MJ_W, MJ_H, src, 0, 0, 0);
			gfx_update();
		}
		break;
	}
	case 1: { /* Run full 4-player Mahjong match */
		int building_id = params->nr_params > 2 ? (int)vm_expr_param(params, 2) : (int)mem_get_var4(4);
		mj_run_match(building_id, NULL, NULL);
		break;
	}
	default:
		WARNING("dj3 UTIL[1000](%u) unhandled", sub);
		mem_set_var16(18, 0);
		break;
	}
}

/* ======================== SYS[40]: Mahjong Character Setup ======================== */

void dj3_sys_mj_char(struct param_list *params)
{
	if (params->nr_params < 1)
		return;
	uint32_t mode = vm_expr_param(params, 0);
	if (mode == 0 && params->nr_params >= 4) {
		int seat = (int)vm_expr_param(params, 1);
		int char_id = (int)vm_expr_param(params, 2);
		int stage = (int)vm_expr_param(params, 3);
		if (seat < 0 || seat >= 4)
			return;
		mj_free_seat_assets(seat);
		mj_assets[seat].char_id = char_id;
		mj_assets[seat].dress_stage = stage;
		dj3_char_code(char_id, mj_assets[seat].code);

		if (char_id > 0 && char_id <= 39) {
			char fn[64];
			int st = (stage < 0) ? 0 : (stage > 4 ? 4 : stage);
			if (dj3_char_is_heroine(char_id)) {
				snprintf(fn, sizeof(fn), "f_%s0%d.gcc", mj_assets[seat].code, st);
				mj_assets[seat].face = asset_cg_load(fn);
				if (!mj_assets[seat].face) {
					snprintf(fn, sizeof(fn), "f_%s00.gcc", mj_assets[seat].code);
					mj_assets[seat].face = asset_cg_load(fn);
				}
				snprintf(fn, sizeof(fn), "cut_%s0%d.gcc", mj_assets[seat].code, st);
				mj_assets[seat].cutin = asset_cg_load(fn);
				if (!mj_assets[seat].cutin) {
					snprintf(fn, sizeof(fn), "cut_%s00.gcc", mj_assets[seat].code);
					mj_assets[seat].cutin = asset_cg_load(fn);
				}
			} else {
				snprintf(fn, sizeof(fn), "f_%s.gcc", mj_assets[seat].code);
				mj_assets[seat].face = asset_cg_load(fn);
				snprintf(fn, sizeof(fn), "cut_%s.gcc", mj_assets[seat].code);
				mj_assets[seat].cutin = asset_cg_load(fn);
			}
		}
	}
}

/* ======================== SYS[41]: CRanking Post-Match & Strip Selector ======================== */

void dj3_sys_ranking(struct param_list *params)
{
	(void)params;
	int building = (int)mem_get_var4(4);
	bool is_net = (mem_get_var4(49) != 0);

	/* Apply exact AI5WIN.exe 0x493025..0x4934bf progression rules */
	int player_rank = 3;
	bool seen_player = false;
	bool can_hscene[4] = { false, false, false, false };
	bool any_eligible = false;
	int rank_cid[4];

	for (int r = 0; r < 4; r++) {
		rank_cid[r] = (int)mem_get_var4((uint32_t)(12 + r));
	}

	if (building != 7 && !is_net) {
		for (int r = 0; r < 4; r++) {
			int cid = rank_cid[r];
			if (cid == 0) {
				player_rank = r;
				seen_player = true;
				mem_set_var4(17, (uint8_t)(r + 1));
			} else if (cid >= 1 && cid <= 39) {
				uint32_t base = (uint32_t)(cid * 100);
				if (!dj3_char_is_heroine(cid)) {
					if (seen_player) {
						mem_set_var4(base + 1, 1);
						mem_set_var4(base + 33, 1);
						mem_set_var4((uint32_t)(5699 + cid), 1);
					}
				} else {
					if (r == 3) {
						uint8_t mood = mem_get_var4(base);
						mem_set_var4(base, (mood >= 2) ? (uint8_t)(mood - 1) : 0);
					}
					if (seen_player) {
						can_hscene[r] = true;
						any_eligible = true;
						mem_set_var4(base + 33, 1);
					} else {
						uint8_t mood = mem_get_var4(base);
						if (mood < 5) mem_set_var4(base, (uint8_t)(mood + 1));
					}
				}
			}
		}
	}

	/* Load ranking UI assets: bg_x02.gcc, part04.gcc, ranking.a6, and j_<xx>*.gcc portraits */
	static const char bg_letters[8] = { 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h' };
	char bg_fn[32];
	snprintf(bg_fn, sizeof(bg_fn), "bg_%c02.gcc", bg_letters[building & 7]);
	struct cg *bg = asset_cg_load(bg_fn);
	struct cg *part4 = asset_cg_load("part04.gcc");
	struct archive_data *a6 = asset_data_load("ranking.a6");
	struct cg *portraits[4] = {0};

	for (int r = 0; r < 4; r++) {
		int cid = rank_cid[r];
		char fn[64];
		if (cid == 0) {
			strcpy(fn, "j_ha.gcc");
		} else {
			char code[4];
			dj3_char_code(cid, code);
			if (dj3_char_is_heroine(cid)) {
				int st = (int)mem_get_var4((uint32_t)(cid * 100 + 1));
				if (st > 4) st = 4;
				snprintf(fn, sizeof(fn), "j_%s0%d.gcc", code, st);
				portraits[r] = asset_cg_load(fn);
				if (!portraits[r]) {
					snprintf(fn, sizeof(fn), "j_%s00.gcc", code);
					portraits[r] = asset_cg_load(fn);
				}
				continue;
			} else {
				snprintf(fn, sizeof(fn), "j_%s.gcc", code);
			}
		}
		portraits[r] = asset_cg_load(fn);
	}

	audio_se_play("janse3_32.wav", 0);
	uint32_t result = 1;
	/* Build focusable target list for D-pad / virtual gamepad: eligible heroines first, then REMATCH, EXIT */
	int focus_ids[6];
	int focus_n = 0;
	if (building != 7) {
		for (int r = 0; r < 4; r++) {
			if (can_hscene[r])
				focus_ids[focus_n++] = 10 + r;
		}
	}
	focus_ids[focus_n++] = 0; /* REMATCH */
	focus_ids[focus_n++] = 1; /* EXIT */

	int focus_idx = 0;
	int hover = -1;
	bool pointer_mode = false;
	bool pending_touch_tap = false;
	bool dirty = true;
	bool prev_lmb = false, prev_rmb = false;
	bool prev_left = false, prev_right = false, prev_up = false, prev_down = false;

	_input_wait_until_up(INPUT_ACTIVATE);
	_input_wait_until_up(INPUT_CANCEL);
	unsigned prev_mx = 0, prev_my = 0;
	cursor_get_pos(&prev_mx, &prev_my);
	uint32_t prev_tap_seq = ai5_touch_get_tap_seq();

	static const int slot_x[4] = { 8, 208, 408, 608 };
	static const int badge_sx[4] = { 0, 144, 296, 448 };
	static const int badge_w[4]  = { 144, 152, 152, 152 };

	while (!vm_restart_requested()) {
		vm_peek();
		unsigned ux = 0, uy = 0;
		cursor_get_pos(&ux, &uy);
		int mx = (int)ux, my = (int)uy;
		uint32_t cur_tap_seq = ai5_touch_get_tap_seq();

		int nh = -1;
		if (a6) {
			for (size_t off = 0; off + 10 <= a6->size; off += 10) {
				uint16_t id = le_get16(a6->data, off);
				if (id == 0xffff) break;
				int x1 = le_get16(a6->data, off + 2);
				int y1 = le_get16(a6->data, off + 4);
				int x2 = le_get16(a6->data, off + 6);
				int y2 = le_get16(a6->data, off + 8);
				if (mx >= x1 && mx <= x2 && my >= y1 && my <= y2) {
					nh = (int)id;
					break;
				}
			}
		} else {
			if (mx >= 14 && mx <= 193 && my >= 545 && my <= 587) nh = 0;
			else if (mx >= 607 && mx <= 785 && my >= 545 && my <= 588) nh = 1;
			else if (my < 528) nh = 10 + min(3, mx / 200);
		}

		bool lmb = input_down(INPUT_ACTIVATE);
		bool rmb = input_down(INPUT_CANCEL);
		bool lt = input_down(INPUT_LEFT);
		bool rt = input_down(INPUT_RIGHT);
		bool up = input_down(INPUT_UP);
		bool dn = input_down(INPUT_DOWN);

		bool fresh_touch = (cur_tap_seq != prev_tap_seq);
		if (fresh_touch) {
			prev_tap_seq = cur_tap_seq;
			prev_mx = ux;
			prev_my = uy;
			pointer_mode = true;
			pending_touch_tap = true;
			if (nh != hover) { hover = nh; dirty = true; }
		} else if (!lmb && (ux != prev_mx || uy != prev_my)) {
			prev_mx = ux;
			prev_my = uy;
			pointer_mode = true;
			pending_touch_tap = false;
			if (nh != hover) { hover = nh; dirty = true; }
		} else if (pointer_mode) {
			prev_mx = ux;
			prev_my = uy;
			if (nh != hover) { hover = nh; dirty = true; }
		}

		if ((lt && !prev_left) || (up && !prev_up)) {
			pointer_mode = false;
			pending_touch_tap = false;
			hover = -1;
			focus_idx = (focus_idx + focus_n - 1) % focus_n;
			dirty = true;
		} else if ((rt && !prev_right) || (dn && !prev_down)) {
			pointer_mode = false;
			pending_touch_tap = false;
			hover = -1;
			focus_idx = (focus_idx + 1) % focus_n;
			dirty = true;
		}
		prev_left = lt;
		prev_right = rt;
		prev_up = up;
		prev_down = dn;

		if (rmb && !prev_rmb) {
			_input_wait_until_up(INPUT_CANCEL);
			mem_set_var4(1, 0);
			result = 1;
			break;
		}
		if (lmb && !prev_lmb) {
			bool touch_activate = fresh_touch || pending_touch_tap;
			pending_touch_tap = false;
			int pick = touch_activate ? nh : (pointer_mode && nh >= 0 ? nh : focus_ids[focus_idx]);
			if (pick == 0) {
				/* Rematch */
				_input_wait_until_up(INPUT_ACTIVATE);
				mem_set_var4(1, 0);
				result = 0;
				break;
			} else if (pick == 1) {
				/* Exit parlour */
				_input_wait_until_up(INPUT_ACTIVATE);
				mem_set_var4(1, 0);
				result = 1;
				break;
			} else if (pick >= 10 && pick <= 13) {
				int r = pick - 10;
				if (building != 7 && can_hscene[r]) {
					_input_wait_until_up(INPUT_ACTIVATE);
					int cid = rank_cid[r];
					mem_set_var4(1, (uint8_t)(((cid - 1) % 6) + 1));
					mem_set_var4(16, (uint8_t)max(1, r - player_rank));
					result = (uint32_t)pick;
					break;
				}
			}
		}
		prev_lmb = lmb;
		prev_rmb = rmb;

		if (dirty) {
			int active_hi = pointer_mode ? hover : focus_ids[focus_idx];
			if (bg) gfx_draw_cg_at(0, bg, 0, 0);
			else gfx_fill(0, 0, MJ_W, MJ_H, 0, 0x101828);

			for (int r = 0; r < 4; r++) {
				int sx = slot_x[r];
				if (part4) {
					/* Card gradient background */
					mj_blit_cg_alpha(part4, 0, 0, 184, 528, 0, sx, 0);
				} else {
					gfx_blend_fill(sx, 0, 184, 528, 0, 0x182438, 200);
				}
				/* Character standing portrait clipped into card */
				if (portraits[r]) {
					int pw = min(184, (int)portraits[r]->metrics.w);
					int ph = min(520, (int)portraits[r]->metrics.h);
					mj_blit_cg_alpha(portraits[r], 0, 0, pw, ph, 0, sx, 8);
				}
				/* Frame highlight: pink for eligible beaten heroine, white on hover */
				if (part4) {
					if (can_hscene[r]) {
						mj_blit_cg_alpha(part4, 376, 0, 184, 528, 0, sx, 0);
					} else if (active_hi == 10 + r) {
						mj_blit_cg_alpha(part4, 192, 0, 184, 528, 0, sx, 0);
					}
					/* Rank badge TOP/2ND/3RD/4TH */
					mj_blit_cg_alpha(part4, badge_sx[r], 720, badge_w[r], 80, 0, sx + 16, 4);
				}
				if (can_hscene[r] && active_hi == 10 + r) {
					mj_stroke_rect(0, sx + 2, 2, 180, 524, 0xffd060, 4);
				}
				/* Score box */
				gfx_blend_fill(sx + 10, 480, 164, 36, 0, 0x101824, 210);
				char scbuf[48];
				snprintf(scbuf, sizeof(scbuf), "%d pts", mj_last_scores[r]);
				ui_draw_text(gfx_get_surface(0), sx + 32, 490, scbuf,
						(SDL_Color){ 255, 240, 120, 255 });
			}

			/* Wooden bottom bar + buttons */
			if (part4) {
				mj_blit_cg_alpha(part4, 0, 648, 800, 72, 0, 0, 528);
				int st0 = (active_hi == 0) ? 1 : 0;
				int st1 = (active_hi == 1) ? 1 : 0;
				mj_blit_cg_alpha(part4, 560, st0 * 64, 192, 64, 0, 8, 534);
				mj_blit_cg_alpha(part4, 752, st1 * 64, 192, 64, 0, 600, 534);
				if (any_eligible) {
					mj_blit_cg_alpha(part4, 376, 528, 400, 56, 0, 200, 538);
				}
			} else {
				gfx_fill(0, 528, 800, 72, 0, 0x382010);
				ui_draw_text(gfx_get_surface(0), 36, 556, "REMATCH", (SDL_Color){ 255, 255, 255, 255 });
				ui_draw_text(gfx_get_surface(0), 640, 556, "EXIT", (SDL_Color){ 255, 255, 255, 255 });
			}
			if (!pointer_mode && active_hi == 0) {
				mj_stroke_rect(0, 8, 534, 192, 64, 0xffd060, 3);
			} else if (!pointer_mode && active_hi == 1) {
				mj_stroke_rect(0, 600, 534, 192, 64, 0xffd060, 3);
			}
			gfx_update();
			dirty = false;
		}
		vm_delay(16);
	}

	if (bg) cg_free(bg);
	if (part4) cg_free(part4);
	if (a6) archive_data_release(a6);
	for (int r = 0; r < 4; r++) {
		if (portraits[r]) cg_free(portraits[r]);
	}

	mem_set_var32(18, result);
	mem_set_var4(88, (result == 0) ? 1 : 0);
}

/* ======================== Lifecycle ======================== */

void dj3_mj_init(void)
{
	dj3_mj_fini();
}

void dj3_mj_fini(void)
{
	for (int s = 0; s < 4; s++)
		mj_free_seat_assets(s);
}
