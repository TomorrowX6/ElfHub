#include "../ai5-sdl2/src/datsuijan3.c"
#include "test_ai5_audit.h"

#include <limits.h>
#include <unistd.h>

static void make_rule_params(struct param_list *p, uint32_t rx, uint32_t ry,
		uint32_t rw, uint32_t rh, uint32_t pat)
{
	memset(p, 0, sizeof(*p));
	p->nr_params = 6;
	p->params[0].type = MES_PARAM_EXPRESSION; p->params[0].val = 20;
	p->params[1].type = MES_PARAM_EXPRESSION; p->params[1].val = rx;
	p->params[2].type = MES_PARAM_EXPRESSION; p->params[2].val = ry;
	p->params[3].type = MES_PARAM_EXPRESSION; p->params[3].val = rw;
	p->params[4].type = MES_PARAM_EXPRESSION; p->params[4].val = rh;
	p->params[5].type = MES_PARAM_EXPRESSION; p->params[5].val = pat;
}

void run_test_ai5_04_and_07_datsuijan3(void)
{
	/* AI5-07: dj3_tm_bfs_path hitbox larger than grid must not underflow */
	{
		memset(&dj3_tm, 0, sizeof(dj3_tm));
		dj3_tm.grid_w = 16;
		dj3_tm.grid_h = 16;
		dj3_tm.cell_w = 4;
		dj3_tm.cell_h = 4;
		dj3_tm.walk_bits_sz = (size_t)dj3_tm.grid_h * (size_t)(dj3_tm.grid_w / 8);
		dj3_tm.walk_bits = xcalloc(1, dj3_tm.walk_bits_sz);
		dj3_tm.nr_chr = 1;
		dj3_tm.chr[0].x = 40;
		dj3_tm.chr[0].y = 40;
		dj3_tm.chr[0].col.l = 0;
		dj3_tm.chr[0].col.t = 0;
		dj3_tm.chr[0].col.r = 400;
		dj3_tm.chr[0].col.b = 400;
		dj3_tm.chr[0].flags = 0x02;

		uint8_t dirs[64];
		int len = dj3_tm_bfs_path(0, 5, 5, false, dirs, 64);
		CHECK(len >= 0 && len <= 64);
		len = dj3_tm_bfs_path(0, -100, -100, false, dirs, 64);
		CHECK(len >= 0 && len <= 64);
		len = dj3_tm_bfs_path(0, 9999, 9999, false, dirs, 64);
		CHECK(len >= 0 && len <= 64);

		/* Valid pathing still works */
		dj3_tm.chr[0].x = 0;
		dj3_tm.chr[0].y = 0;
		dj3_tm.chr[0].col.r = 4;
		dj3_tm.chr[0].col.b = 4;
		len = dj3_tm_bfs_path(0, 4, 0, false, dirs, 64);
		CHECK(len == 4);

		dj3_tm_free();
		printf("[PASS] AI5-07 dj3_tm_bfs_path hitbox > grid clamp & underflow\n");
	}

	/* AI5-04: dj3_util_rule_wipe NULL surface & int64 bounds clipping */
	{
		char tmpdir[] = "/tmp/ai5_dj3_test_XXXXXX";
		CHECK(mkdtemp(tmpdir) != NULL);
		char old_cwd[1024];
		CHECK(getcwd(old_cwd, sizeof(old_cwd)) != NULL);
		CHECK(chdir(tmpdir) == 0);

		uint8_t *rule_buf = calloc(1, (size_t)DJ3_VIEW_W * DJ3_VIEW_H);
		CHECK(rule_buf != NULL);
		FILE *f = fopen("99.bin", "wb");
		CHECK(f != NULL);
		CHECK(fwrite(rule_buf, 1, (size_t)DJ3_VIEW_W * DJ3_VIEW_H, f)
				== (size_t)DJ3_VIEW_W * DJ3_VIEW_H);
		fclose(f);
		free(rule_buf);

		game = cai5_get_game(GAME_DATSUIJAN3);
		struct param_list params;

		/* NULL surface[13].s with non-NULL alpha must not crash */
		gfx.surface[13].s = NULL;
		gfx.surface[13].alpha = calloc(1, 64);
		CHECK(gfx.surface[13].alpha != NULL);
		make_rule_params(&params, 0, 0, 100, 100, 99);
		dj3_util_rule_wipe(&params);
		free(gfx.surface[13].alpha);
		gfx.surface[13].alpha = NULL;

		/* Surface 13 smaller than view + negative/overflow coordinates */
		gfx.surface[0].s = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 24, SDL_PIXELFORMAT_RGB24);
		gfx.surface[13].s = SDL_CreateRGBSurfaceWithFormat(0, 32, 32, 24, SDL_PIXELFORMAT_RGB24);
		gfx.surface[14].s = SDL_CreateRGBSurfaceWithFormat(0, 64, 64, 24, SDL_PIXELFORMAT_RGB24);
		gfx.surface[13].alpha = calloc(1, 32 * 32);
		CHECK(gfx.surface[0].s && gfx.surface[13].s && gfx.surface[14].s && gfx.surface[13].alpha);

		make_rule_params(&params, 0, 0, (uint32_t)-10, 10, 99);
		dj3_util_rule_wipe(&params);
		make_rule_params(&params, (uint32_t)INT_MAX, 0, 100, 100, 99);
		dj3_util_rule_wipe(&params);
		make_rule_params(&params, (uint32_t)INT_MIN, 0, 10, 10, 99);
		dj3_util_rule_wipe(&params);
		make_rule_params(&params, (uint32_t)-5, (uint32_t)-5, (uint32_t)INT_MAX, (uint32_t)INT_MAX, 99);
		dj3_util_rule_wipe(&params);
		CHECK(gfx.surface[13].alpha[0] == 255);
		CHECK(gfx.surface[13].alpha[31 * 32 + 31] == 255);

		SDL_FreeSurface(gfx.surface[0].s); gfx.surface[0].s = NULL;
		SDL_FreeSurface(gfx.surface[13].s); gfx.surface[13].s = NULL;
		SDL_FreeSurface(gfx.surface[14].s); gfx.surface[14].s = NULL;
		free(gfx.surface[13].alpha); gfx.surface[13].alpha = NULL;

		unlink("99.bin");
		CHECK(chdir(old_cwd) == 0);
		rmdir(tmpdir);
		printf("[PASS] AI5-04 dj3_util_rule_wipe NULL surface & int64 clipping\n");
	}
}
