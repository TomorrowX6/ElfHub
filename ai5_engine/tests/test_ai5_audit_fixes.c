#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <SDL.h>
#include <SDL_ttf.h>
#ifdef AI5_HAVE_VORBISENC
#include <ogg/ogg.h>
#include <vorbis/codec.h>
#include <vorbis/vorbisenc.h>
#endif

#include "ai5.h"
#include "ai5/cg.h"
#include "ai5/mes.h"
#include "ai5_android.h"
#include "ai5_bridge.h"
#include "cursor.h"
#include "debug.h"
#include "dungeon.h"
#include "game.h"
#include "gfx_private.h"
#include "memory.h"
#include "sndfile.h"
#include "sys.h"
#include "vm.h"
#include "vm_private.h"

#include "test_ai5_audit.h"

extern void dungeon_reset(void);

/* ================= AI5-01: doukyuusei_2008 savedata cases 5 & 6 ================= */

static void test_ai5_01_d2008_savedata(void)
{
	char tmpdir[] = "/tmp/ai5_d2008_test_XXXXXX";
	CHECK(mkdtemp(tmpdir) != NULL);
	char old_cwd[1024];
	CHECK(getcwd(old_cwd, sizeof(old_cwd)) != NULL);
	CHECK(chdir(tmpdir) == 0);

	game = &game_doukyuusei_2008;
	game->mem_init();

	const uint32_t xoff = 0x1180;
	const uint32_t hoff = 0x1248;

	memset(memory_raw, 0xAA, 0x2000);
	for (uint32_t i = 0; i < 100; i++)
		le_put16(memory_raw, xoff + i * 2, (uint16_t)(0x1000 + i));

	/* Case 6 (Save extra_vars): normal range start=10, count=5 */
	struct param_list p = {0};
	p.nr_params = 4;
	p.params[0].type = MES_PARAM_EXPRESSION; p.params[0].val = 6;
	p.params[1].type = MES_PARAM_EXPRESSION; p.params[1].val = 1;
	p.params[2].type = MES_PARAM_EXPRESSION; p.params[2].val = 10;
	p.params[3].type = MES_PARAM_EXPRESSION; p.params[3].val = 5;
	game->sys[4](&p);

	/* Case 6 wraparound: start = 0x80000000, count = 16 -> must NOT wrap & overwrite */
	le_put16(memory_raw, xoff + 0, 0xDEAD);
	p.params[0].val = 6;
	p.params[2].val = 0x80000000u;
	p.params[3].val = 16;
	game->sys[4](&p);

	/* Case 6 clamping: start = 98, count = 0xffffffff -> clamps to 2 entries */
	p.params[0].val = 6;
	p.params[2].val = 98;
	p.params[3].val = 0xffffffffu;
	game->sys[4](&p);

	/* Clear memory_raw and test Case 5 (Load extra_vars) */
	memset(memory_raw, 0x55, 0x2000);
	p.params[0].val = 5;
	p.params[2].val = 0x80000000u;
	p.params[3].val = 16;
	game->sys[4](&p);
	CHECK(memory_raw[xoff] == 0x55 && memory_raw[xoff - 1] == 0x55);

	p.params[0].val = 5;
	p.params[2].val = 0;
	p.params[3].val = 0xffffffffu;
	game->sys[4](&p);

	CHECK(memory_raw[xoff - 1] == 0x55);
	CHECK(memory_raw[hoff] == 0x55);
	CHECK(le_get16(memory_raw, xoff + 0) == 0);
	for (uint32_t i = 10; i < 15; i++)
		CHECK(le_get16(memory_raw, xoff + i * 2) == (uint16_t)(0x1000 + i));
	CHECK(le_get16(memory_raw, xoff + 98 * 2) == 0x1000 + 98);
	CHECK(le_get16(memory_raw, xoff + 99 * 2) == 0x1000 + 99);

	unlink("FLAG01");
	CHECK(chdir(old_cwd) == 0);
	rmdir(tmpdir);
	printf("[PASS] AI5-01 d2008_sys_savedata cases 5 & 6 wraparound + clamping\n");
}

/* ================= AI5-02: gfx_copy_clip, gfx_fill_clip, gfx_direct_draw_cg_at ================= */

static void test_ai5_02_gfx_clip(void)
{
	SDL_Surface *src = SDL_CreateRGBSurfaceWithFormat(0, 64, 48, 24, SDL_PIXELFORMAT_RGB24);
	SDL_Surface *dst = SDL_CreateRGBSurfaceWithFormat(0, 80, 60, 24, SDL_PIXELFORMAT_RGB24);
	CHECK(src && dst);

	/* Reject w <= 0 || h <= 0 */
	{
		SDL_Rect sr = { 0, 0, 0, 10 };
		SDL_Point dp = { 0, 0 };
		CHECK(!gfx_copy_clip(src, &sr, dst, &dp));
		sr = (SDL_Rect){ 0, 0, -5, 10 };
		CHECK(!gfx_copy_clip(src, &sr, dst, &dp));
		sr = (SDL_Rect){ 0, 0, 10, INT_MIN };
		CHECK(!gfx_copy_clip(src, &sr, dst, &dp));
	}

	/* Signed 32-bit overflow cases */
	{
		SDL_Rect sr = { 10, 5, INT_MAX, INT_MAX };
		SDL_Point dp = { 2, 3 };
		CHECK(gfx_copy_clip(src, &sr, dst, &dp));
		CHECK(sr.x == 10 && sr.y == 5 && dp.x == 2 && dp.y == 3);
		CHECK(sr.w == 54 && sr.h == 43);

		sr = (SDL_Rect){ INT_MAX, 0, 100, 10 };
		dp = (SDL_Point){ 0, 0 };
		CHECK(!gfx_copy_clip(src, &sr, dst, &dp));

		sr = (SDL_Rect){ 0, 0, 100, 10 };
		dp = (SDL_Point){ INT_MAX, 0 };
		CHECK(!gfx_copy_clip(src, &sr, dst, &dp));

		sr = (SDL_Rect){ INT_MIN, 0, 100, 10 };
		dp = (SDL_Point){ 10, 0 };
		CHECK(!gfx_copy_clip(src, &sr, dst, &dp));

		sr = (SDL_Rect){ 10, 0, 100, 10 };
		dp = (SDL_Point){ INT_MIN, 0 };
		CHECK(!gfx_copy_clip(src, &sr, dst, &dp));
	}

	/* Valid negative-coordinate clipping */
	{
		SDL_Rect sr = { -10, -4, 20, 12 };
		SDL_Point dp = { -5, -8 };
		CHECK(gfx_copy_clip(src, &sr, dst, &dp));
		CHECK(sr.x == 0 && dp.x == 5 && sr.w == 10);
		CHECK(sr.y == 4 && dp.y == 0 && sr.h == 4);

		sr = (SDL_Rect){ -5, -8, 20, 12 };
		dp = (SDL_Point){ -10, -4 };
		CHECK(gfx_copy_clip(src, &sr, dst, &dp));
		CHECK(sr.x == 5 && dp.x == 0 && sr.w == 10);
		CHECK(sr.y == 0 && dp.y == 4 && sr.h == 4);
	}

	/* gfx_fill_clip */
	{
		SDL_Rect r = { 0, 0, 0, 10 };
		CHECK(!gfx_fill_clip(dst, &r));
		r = (SDL_Rect){ 0, 0, -1, 10 };
		CHECK(!gfx_fill_clip(dst, &r));
		r = (SDL_Rect){ INT_MAX, 0, 100, 10 };
		CHECK(!gfx_fill_clip(dst, &r));
		r = (SDL_Rect){ INT_MIN, 0, 100, 10 };
		CHECK(!gfx_fill_clip(dst, &r));
		r = (SDL_Rect){ 10, 20, INT_MAX, INT_MAX };
		CHECK(gfx_fill_clip(dst, &r));
		CHECK(r.x == 10 && r.y == 20 && r.w == 70 && r.h == 40);
		r = (SDL_Rect){ -5, -10, 20, 25 };
		CHECK(gfx_fill_clip(dst, &r));
		CHECK(r.x == 0 && r.y == 0 && r.w == 15 && r.h == 15);
	}

	/* gfx_direct_draw_cg_at via gfx_draw_cg_at on 24-bit surface with alpha plane */
	{
		game = &game_doukyuusei_2008;
		gfx.surface[0].s = dst;
		gfx.surface[0].alpha = calloc(1, (size_t)dst->w * dst->h);
		CHECK(gfx.surface[0].alpha != NULL);

		struct cg cg = {0};
		cg.metrics.w = 16;
		cg.metrics.h = 12;
		cg.metrics.has_alpha = true;
		cg.pixels = calloc(1, 16 * 12 * 4);
		CHECK(cg.pixels != NULL);
		for (int i = 0; i < 16 * 12; i++) {
			cg.pixels[i * 4 + 0] = 0x11;
			cg.pixels[i * 4 + 1] = 0x22;
			cg.pixels[i * 4 + 2] = 0x33;
			cg.pixels[i * 4 + 3] = 0x77;
		}

		gfx_draw_cg_at(0, &cg, INT_MIN, 0);
		gfx_draw_cg_at(0, &cg, 0, INT_MIN);
		gfx_draw_cg_at(0, &cg, INT_MAX, 0);
		gfx_draw_cg_at(0, &cg, 0, INT_MAX);
		gfx_draw_cg_at(0, &cg, -16, 0);
		gfx_draw_cg_at(0, &cg, 80, 0);
		for (int i = 0; i < dst->w * dst->h; i++)
			CHECK(gfx.surface[0].alpha[i] == 0);

		gfx_draw_cg_at(0, &cg, -4, -2);
		CHECK(gfx.surface[0].alpha[0] == 0x77);
		CHECK(gfx.surface[0].alpha[9 * dst->w + 11] == 0x77);
		CHECK(gfx.surface[0].alpha[9 * dst->w + 12] == 0);
		CHECK(gfx.surface[0].alpha[10 * dst->w + 0] == 0);

		free(gfx.surface[0].alpha);
		gfx.surface[0].alpha = NULL;
		gfx_draw_cg_at(0, &cg, INT_MIN, INT_MAX);
		gfx_draw_cg_at(0, &cg, INT_MAX, 0);
		gfx_draw_cg_at(0, &cg, -4, -2);

		gfx.surface[0].s = NULL;
		free(cg.pixels);
	}

	SDL_FreeSurface(src);
	SDL_FreeSurface(dst);
	printf("[PASS] AI5-02 gfx_copy_clip / gfx_fill_clip / gfx_direct_draw_cg_at\n");
}

/* ================= AI5-05: aiwin_modern aiwm_eval 64-bit wraparound ================= */

static void test_ai5_05_aiwm_eval(void)
{
	game = &game_aiwin_16;
	memset(memory_raw, 0, sizeof(struct memory));
	game->mem_init();

	le_put16(memory_raw, 0x1400 + 4, 0xBEEF);
	memory_raw[0x1400 + 7] = 0x42;
	mem_set_var32(0, 0);

	uint8_t *code_u16 = memory.file_data + 0x100;
	code_u16[0] = 0xa0;
	code_u16[1] = 0xff;
	uint8_t *code_u8 = memory.file_data + 0x200;
	code_u8[0] = 0xc0;
	code_u8[1] = 0xff;

	/* Valid u16 */
	vm.ip.code = code_u16;
	vm.ip.ptr = 0;
	vm.stack_ptr = 1;
	vm.stack[0] = 2;
	CHECK(game->vm.eval() == 0xBEEF);

	/* Wraparound u16: off == -2 */
	vm.ip.code = code_u16;
	vm.ip.ptr = 0;
	vm.stack_ptr = 1;
	vm.stack[0] = (uint32_t)(-(0x1400 / 2 + 1));
	CHECK(game->vm.eval() == 0);

	/* Wraparound u8: off == -1 */
	vm.ip.code = code_u8;
	vm.ip.ptr = 0;
	vm.stack_ptr = 1;
	vm.stack[0] = (uint32_t)(-(0x1400 + 1));
	CHECK(game->vm.eval() == 0);

	/* Valid u8 */
	vm.ip.code = code_u8;
	vm.ip.ptr = 0;
	vm.stack_ptr = 1;
	vm.stack[0] = 7;
	CHECK(game->vm.eval() == 0x42);

	/* Boundary u16 at sizeof(memory) - 1 -> rejected */
	mem_set_var32(0, (uint32_t)(sizeof(struct memory) - 0x1400 - 1));
	vm.ip.code = code_u16;
	vm.ip.ptr = 0;
	vm.stack_ptr = 1;
	vm.stack[0] = 0;
	CHECK(game->vm.eval() == 0);

	/* Exact last valid u16 at sizeof(memory) - 2 */
	le_put16(memory_raw, sizeof(struct memory) - 2, 0xCAFE);
	mem_set_var32(0, (uint32_t)(sizeof(struct memory) - 0x1400 - 2));
	vm.ip.code = code_u16;
	vm.ip.ptr = 0;
	vm.stack_ptr = 1;
	vm.stack[0] = 0;
	CHECK(game->vm.eval() == 0xCAFE);

	/* Extreme var32 + INT32_MIN */
	mem_set_var32(0, 0xffffffffu);
	vm.ip.code = code_u16;
	vm.ip.ptr = 0;
	vm.stack_ptr = 1;
	vm.stack[0] = (uint32_t)INT32_MIN;
	(void)game->vm.eval();

	printf("[PASS] AI5-05 aiwm_eval 64-bit signed offset bounds check\n");
}

/* ================= AI5-06: dungeon.c & isaku.c bounds validation ================= */

static void test_ai5_06_dungeon(void)
{
	game = &game_isaku;
	game->mem_init();
	dungeon_reset();

	gfx.surface[0].s = SDL_CreateRGBSurfaceWithFormat(0, 640, 480, 24, SDL_PIXELFORMAT_RGB24);
	CHECK(gfx.surface[0].s != NULL);
	mem_set_sysvar16(mes_sysvar16_dst_surface, 0);

	/* Truncated MP3 header & truncated palette */
	dungeon_load(memory_end - 2, memory_raw, memory_raw, memory_raw, memory_end - 10, memory_raw);

	/* Valid 4-byte MP3 header claiming 10x10 tiles, truncated tile payload */
	uint8_t *mp3_trunc = memory_end - 16;
	le_put16(mp3_trunc, 0, 10);
	le_put16(mp3_trunc, 2, 10);
	dungeon_load(mp3_trunc, memory_raw, memory_raw, memory_raw, memory_end - 16, memory_raw);

	/* Valid 2x2 MP3 + PAL, truncated KABE buffers -> dungeon_draw skips OOB CGs */
	uint8_t *mp3_ok = memory_raw + 0x20000;
	le_put16(mp3_ok, 0, 2);
	le_put16(mp3_ok, 2, 2);
	le_put16(mp3_ok + 4, 0, 0x1111);
	le_put16(mp3_ok + 8, 0, 0x1111);
	le_put16(mp3_ok + 12, 0, 0x1111);
	le_put16(mp3_ok + 16, 0, 0x1111);
	uint8_t *pal_ok = memory_raw + 0x20100;
	memset(pal_ok, 0x7f, 32);

	dungeon_load(mp3_ok, memory_end - 16, memory_end - 16, memory_end - 16, pal_ok, memory_raw);
	dungeon_draw();

	/* Valid KABE buffers draw cleanly */
	uint8_t *kabe_ok = memory_raw + 0x30000;
	memset(kabe_ok, 0x12, 0x100000);
	dungeon_load(mp3_ok, kabe_ok, kabe_ok, kabe_ok, pal_ok, memory_raw);
	dungeon_draw();

	/* isaku System.Dungeon[0] rejects near-end offsets */
	struct param_list p = {0};
	p.nr_params = 10;
	for (int i = 0; i < 10; i++)
		p.params[i].type = MES_PARAM_EXPRESSION;
	p.params[0].val = 0;
	p.params[1].val = (uint32_t)(sizeof(struct memory) - 2);
	p.params[5].val = 0x30000;
	p.params[6].val = 0x30000;
	p.params[7].val = 0x30000;
	p.params[8].val = (uint32_t)(sizeof(struct memory) - 16);
	p.params[9].val = 0x30000;
	game->sys[16](&p);

	SDL_FreeSurface(gfx.surface[0].s);
	gfx.surface[0].s = NULL;
	dungeon_reset();
	printf("[PASS] AI5-06 dungeon_load_mp3 / dungeon_load_pal / dungeon_draw_cg & isaku\n");
}

/* ================= AI5-08: sndfile_shim chained Ogg Vorbis & OV_HOLE ================= */

#ifdef AI5_HAVE_VORBISENC
struct mem_buf {
	uint8_t *data;
	size_t len;
	size_t cap;
};

static void mem_buf_append(struct mem_buf *b, const void *src, size_t n)
{
	if (b->len + n > b->cap) {
		b->cap = (b->cap ? b->cap * 2 : 4096);
		while (b->cap < b->len + n) b->cap *= 2;
		b->data = realloc(b->data, b->cap);
		CHECK(b->data != NULL);
	}
	memcpy(b->data + b->len, src, n);
	b->len += n;
}

static void encode_vorbis_link(struct mem_buf *out, int serial, int channels, int rate,
		int nframes, float val_ch0, float val_ch1, int flush_every_packet)
{
	ogg_stream_state os;
	ogg_page og;
	ogg_packet op;
	vorbis_info vi;
	vorbis_comment vc;
	vorbis_dsp_state vd;
	vorbis_block vb;

	vorbis_info_init(&vi);
	CHECK(vorbis_encode_init_vbr(&vi, channels, rate, 0.4f) == 0);
	vorbis_comment_init(&vc);
	vorbis_analysis_init(&vd, &vi);
	vorbis_block_init(&vd, &vb);
	ogg_stream_init(&os, serial);

	ogg_packet hdr, hdr_comm, hdr_code;
	vorbis_analysis_headerout(&vd, &vc, &hdr, &hdr_comm, &hdr_code);
	ogg_stream_packetin(&os, &hdr);
	ogg_stream_packetin(&os, &hdr_comm);
	ogg_stream_packetin(&os, &hdr_code);
	while (ogg_stream_flush(&os, &og)) {
		mem_buf_append(out, og.header, (size_t)og.header_len);
		mem_buf_append(out, og.body, (size_t)og.body_len);
	}

	int phase = 0;
	int remaining = nframes;
	while (remaining > 0) {
		int chunk = remaining > 1024 ? 1024 : remaining;
		float **buf = vorbis_analysis_buffer(&vd, chunk);
		for (int i = 0; i < chunk; i++, phase++) {
			if (flush_every_packet) {
				buf[0][i] = 0.5f * sinf(phase * 0.05f) + 0.25f * sinf(phase * 0.37f);
				if (channels > 1)
					buf[1][i] = 0.5f * cosf(phase * 0.09f) + 0.25f * cosf(phase * 0.51f);
			} else {
				buf[0][i] = val_ch0;
				if (channels > 1)
					buf[1][i] = val_ch1;
			}
		}
		vorbis_analysis_wrote(&vd, chunk);
		while (vorbis_analysis_blockout(&vd, &vb) == 1) {
			vorbis_analysis(&vb, NULL);
			vorbis_bitrate_addblock(&vb);
			while (vorbis_bitrate_flushpacket(&vd, &op)) {
				ogg_stream_packetin(&os, &op);
				while (flush_every_packet ? ogg_stream_flush(&os, &og) : ogg_stream_pageout(&os, &og)) {
					mem_buf_append(out, og.header, (size_t)og.header_len);
					mem_buf_append(out, og.body, (size_t)og.body_len);
				}
			}
		}
		remaining -= chunk;
	}
	vorbis_analysis_wrote(&vd, 0);
	while (vorbis_analysis_blockout(&vd, &vb) == 1) {
		vorbis_analysis(&vb, NULL);
		vorbis_bitrate_addblock(&vb);
		while (vorbis_bitrate_flushpacket(&vd, &op)) {
			ogg_stream_packetin(&os, &op);
			while (ogg_stream_pageout(&os, &og)) {
				mem_buf_append(out, og.header, (size_t)og.header_len);
				mem_buf_append(out, og.body, (size_t)og.body_len);
			}
		}
	}
	while (ogg_stream_flush(&os, &og)) {
		mem_buf_append(out, og.header, (size_t)og.header_len);
		mem_buf_append(out, og.body, (size_t)og.body_len);
	}

	ogg_stream_clear(&os);
	vorbis_block_clear(&vb);
	vorbis_dsp_clear(&vd);
	vorbis_comment_clear(&vc);
	vorbis_info_clear(&vi);
}

struct mem_vio {
	const uint8_t *data;
	sf_count_t len;
	sf_count_t pos;
};

static sf_count_t mv_len(void *ud) { return ((struct mem_vio *)ud)->len; }
static sf_count_t mv_tell(void *ud) { return ((struct mem_vio *)ud)->pos; }
static sf_count_t mv_seek(sf_count_t off, int w, void *ud)
{
	struct mem_vio *m = (struct mem_vio *)ud;
	sf_count_t t = (w == SEEK_SET) ? off : (w == SEEK_CUR ? m->pos + off : m->len + off);
	if (t < 0) t = 0;
	if (t > m->len) t = m->len;
	m->pos = t;
	return t;
}
static sf_count_t mv_read(void *ptr, sf_count_t cnt, void *ud)
{
	struct mem_vio *m = (struct mem_vio *)ud;
	if (m->pos >= m->len) return 0;
	sf_count_t avail = m->len - m->pos;
	if (cnt > avail) cnt = avail;
	memcpy(ptr, m->data + m->pos, (size_t)cnt);
	m->pos += cnt;
	return cnt;
}

static void test_ai5_08_sndfile_ogg_chain(void)
{
	SF_VIRTUAL_IO vio = { mv_len, mv_seek, mv_read, NULL, mv_tell };

	/* Test A: 2-ch stereo chained with 1-ch mono */
	struct mem_buf ogg = {0};
	encode_vorbis_link(&ogg, 1001, 2, 44100, 2048, 0.25f, -0.25f, 0);
	encode_vorbis_link(&ogg, 2002, 1, 44100, 2048, 0.50f, 0.0f, 0);

	struct mem_vio vio_state = { ogg.data, (sf_count_t)ogg.len, 0 };
	SF_INFO info = {0};
	SNDFILE *sf = sf_open_virtual(&vio, SFM_READ, &info, &vio_state);
	CHECK(sf != NULL && info.channels == 2);
	CHECK(sf_seek(sf, 0, SEEK_SET) == 0);

	float *pcm = calloc(8192 * 2, sizeof(float));
	CHECK(pcm != NULL);
	sf_count_t total = 0;
	while (total < 8192) {
		sf_count_t n = sf_readf_float(sf, pcm + total * 2, 512);
		if (n <= 0) break;
		total += n;
	}
	CHECK(total == 4096);
	CHECK(pcm[1000 * 2 + 0] > 0.1f && pcm[1000 * 2 + 1] < -0.1f);
	CHECK(fabsf(pcm[3000 * 2 + 0] - pcm[3000 * 2 + 1]) < 1e-6f);
	CHECK(pcm[3000 * 2 + 0] > 0.3f);
	sf_close(sf);
	free(pcm);
	free(ogg.data);

	/* Test B: 4-ch chained with 2-ch (channels 2..3 zeroed) */
	struct mem_buf ogg4 = {0};
	encode_vorbis_link(&ogg4, 3001, 4, 44100, 1024, 0.2f, 0.3f, 0);
	encode_vorbis_link(&ogg4, 3002, 2, 44100, 1024, 0.4f, -0.4f, 0);
	vio_state = (struct mem_vio){ ogg4.data, (sf_count_t)ogg4.len, 0 };
	memset(&info, 0, sizeof(info));
	sf = sf_open_virtual(&vio, SFM_READ, &info, &vio_state);
	CHECK(sf != NULL && info.channels == 4);
	CHECK(sf_seek(sf, 0, SEEK_SET) == 0);
	pcm = calloc(4096 * 4, sizeof(float));
	CHECK(pcm != NULL);
	total = 0;
	while (total < 4096) {
		sf_count_t n = sf_readf_float(sf, pcm + total * 4, 256);
		if (n <= 0) break;
		total += n;
	}
	CHECK(total == 2048);
	CHECK(pcm[1500 * 4 + 2] == 0.0f && pcm[1500 * 4 + 3] == 0.0f);
	sf_close(sf);
	free(pcm);
	free(ogg4.data);

	/* Test C: OV_HOLE recovery past corrupted mid-stream page */
	struct mem_buf ogg_hole = {0};
	encode_vorbis_link(&ogg_hole, 4001, 2, 44100, 44100, 0.0f, 0.0f, 1);
	int page_cnt = 0;
	size_t corrupt_pos = 0;
	for (size_t i = 0; i + 4 < ogg_hole.len; i++) {
		if (memcmp(ogg_hole.data + i, "OggS", 4) == 0) {
			page_cnt++;
			if (page_cnt == 5 && i + 40 < ogg_hole.len) {
				corrupt_pos = i + 32;
				break;
			}
		}
	}
	CHECK(corrupt_pos > 0);
	ogg_hole.data[corrupt_pos] ^= 0xff;
	vio_state = (struct mem_vio){ ogg_hole.data, (sf_count_t)ogg_hole.len, 0 };
	memset(&info, 0, sizeof(info));
	sf = sf_open_virtual(&vio, SFM_READ, &info, &vio_state);
	CHECK(sf != NULL);
	pcm = calloc(50000 * 2, sizeof(float));
	CHECK(pcm != NULL);
	total = 0;
	while (total < 50000) {
		sf_count_t n = sf_readf_float(sf, pcm + total * 2, 1024);
		if (n <= 0) break;
		total += n;
	}
	CHECK(total > 30000);
	sf_close(sf);
	free(pcm);
	free(ogg_hole.data);

	printf("[PASS] AI5-08 sndfile_shim chained Ogg Vorbis (2->1, 4->2) & OV_HOLE\n");
}
#endif

/* ================= AI5-09: ai5_inject_mouse_button thread safety ================= */

static void *ui_thread_inject_fn(void *arg)
{
	(void)arg;
	ai5_inject_mouse_button(SDL_BUTTON_LEFT, 1, -1, -1);
	ai5_inject_mouse_button(SDL_BUTTON_LEFT, 0, -1, -1);
	return NULL;
}

static void test_ai5_09_cursor_atomic(void)
{
	SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
	gfx_view.w = 640;
	gfx_view.h = 480;
	gfx.renderer = NULL;
	ai5_android_reset_state();

	cursor_record_pos(123, 234);
	ai5_touch_clear_active();

	pthread_t tid;
	CHECK(pthread_create(&tid, NULL, ui_thread_inject_fn, NULL) == 0);
	CHECK(pthread_join(tid, NULL) == 0);

	SDL_Event ev;
	int got_down = 0, got_up = 0;
	while (SDL_PollEvent(&ev)) {
		if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.which == AI5_INJECTED_MOUSE_ID) {
			CHECK(ev.button.x == 123 && ev.button.y == 234);
			got_down++;
		} else if (ev.type == SDL_MOUSEBUTTONUP && ev.button.which == AI5_INJECTED_MOUSE_ID) {
			CHECK(ev.button.x == 123 && ev.button.y == 234);
			got_up++;
		}
	}
	CHECK(got_down == 1 && got_up == 1);

	ai5_touch_set_pos(321, 111);
	CHECK(pthread_create(&tid, NULL, ui_thread_inject_fn, NULL) == 0);
	CHECK(pthread_join(tid, NULL) == 0);
	got_down = 0;
	while (SDL_PollEvent(&ev)) {
		if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.which == AI5_INJECTED_MOUSE_ID) {
			CHECK(ev.button.x == 321 && ev.button.y == 111);
			got_down++;
		}
	}
	CHECK(got_down == 1);

	cursor_fini();
	unsigned lx = 999, ly = 999;
	ai5_touch_clear_active();
	cursor_get_last_pos(&lx, &ly);
	CHECK(lx == 0 && ly == 0);

	printf("[PASS] AI5-09 ai5_inject_mouse_button atomic cursor coordinates\n");
}

/* ================= AI5-11: SDL_ttf CJK probe & glyph rendering ================= */

static void test_ai5_11_font_cjk_probe(void)
{
	CHECK(TTF_Init() == 0);
	CHECK(TTF_FontFileCanOpen("/nonexistent/elfhub_missing_font.ttc", 0) == 0);
	CHECK(TTF_FontFileRendersCJK("/nonexistent/elfhub_missing_font.ttc", 0) == 0);

	/* Corrupt file must not report openable */
	char corrupt_path[] = "/tmp/ai5_corrupt_font_XXXXXX";
	int fd = mkstemp(corrupt_path);
	CHECK(fd >= 0);
	CHECK(write(fd, "not a valid font", 16) == 16);
	close(fd);
	CHECK(TTF_FontFileCanOpen(corrupt_path, 0) == 0);
	CHECK(TTF_FontFileRendersCJK(corrupt_path, 0) == 0);
	unlink(corrupt_path);

	const char *latin_path = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
	if (access(latin_path, R_OK) == 0) {
		CHECK(TTF_FontFileCanOpen(latin_path, 0) == 1);
		CHECK(TTF_FontFileRendersCJK(latin_path, 0) == 0);
	}

	const char *cjk_path = "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc";
	if (access(cjk_path, R_OK) == 0) {
		CHECK(TTF_FontFileCanOpen(cjk_path, 0) == 1);
		CHECK(TTF_FontFileRendersCJK(cjk_path, 0) == 1);
		CHECK(TTF_FontFileRendersCJK(cjk_path, 2) == 1);

		TTF_Font *f = TTF_OpenFontIndex(cjk_path, 16, 2);
		CHECK(f != NULL);
		CHECK(TTF_FontRendersCJK(f) == 1);

		SDL_Color white = { 255, 255, 255, 255 };
		static const Uint32 sample_cps[] = { 0x3042u, 0x4E3Bu, 0x540Du, 0x9057u, 0x4F5Cu }; /* あ 主 名 遗 作 */
		for (size_t i = 0; i < sizeof(sample_cps) / sizeof(sample_cps[0]); i++) {
			SDL_Surface *s = TTF_RenderGlyph32_Solid(f, sample_cps[i], white);
			CHECK(s != NULL && s->w > 4 && s->h > 4);
			size_t lit = 0;
			const uint8_t *px = (const uint8_t *)s->pixels;
			for (int y = 0; y < s->h; y++) {
				for (int x = 0; x < s->w; x++) {
					if (px[y * s->pitch + x] != 0) lit++;
				}
			}
			CHECK(lit > 0);
			SDL_FreeSurface(s);
		}
		TTF_CloseFont(f);
	}

	TTF_Quit();
	printf("[PASS] AI5-11 SDL_ttf CJK probe and glyph rendering\n");
}

int main(void)
{
	setenv("SDL_VIDEODRIVER", "dummy", 1);
	setenv("SDL_AUDIODRIVER", "dummy", 1);
	debug_on_error = false;
	CHECK(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) == 0);

	test_ai5_01_d2008_savedata();
	test_ai5_02_gfx_clip();
	run_test_ai5_03_map();
	run_test_ai5_04_and_07_datsuijan3();
	test_ai5_05_aiwm_eval();
	test_ai5_06_dungeon();
#ifdef AI5_HAVE_VORBISENC
	test_ai5_08_sndfile_ogg_chain();
#endif
	test_ai5_09_cursor_atomic();
	run_test_ai5_10_debug_wb();
	run_test_ai5_10_aishimai();
	test_ai5_11_font_cjk_probe();

	SDL_Quit();
	printf("ALL AI5 AUDIT FIX TESTS PASSED!\n");
	return 0;
}
