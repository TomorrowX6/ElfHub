#include "../ai5-sdl2/src/aishimai.c"
#include "test_ai5_audit.h"

#include <string.h>

void run_test_ai5_10_aishimai(void)
{
	yukino_grad.active = true;
	yukino_grad.w = 100;
	yukino_grad.h = 50;
	yukino_grad.src_i = 2;
	strcpy(ime_unread, "stale_input");
	ime_disable_ticks = 123456;
	ime_enabled = true;

	ai_shimai_fini();
	CHECK(!yukino_grad.active);
	CHECK(yukino_grad.w == 0 && yukino_grad.h == 0 && yukino_grad.src_i == 0);
	CHECK(ime_unread[0] == '\0');
	CHECK(ime_disable_ticks == 0);

	yukino_grad.active = true;
	yukino_grad.dst_i = 3;
	strcpy(ime_unread, "stale_yukino");
	ime_disable_ticks = 987654;

	yukinojou_init();
	CHECK(!yukino_grad.active);
	CHECK(yukino_grad.dst_i == 0);
	CHECK(ime_unread[0] == '\0');
	CHECK(ime_disable_ticks == 0);

	printf("[PASS] AI5-10 aishimai ai_shimai_fini & yukinojou_init state reset\n");
}
