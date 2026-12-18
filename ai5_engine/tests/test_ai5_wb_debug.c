#include "../ai5-sdl2/src/debug.c"
#include "test_ai5_audit.h"

void run_test_ai5_10_debug_wb(void)
{
	dbg_load_file("START.MES", 0x1000, 0x200);
	dbg_load_file("MAIN.MES", 0x2000, 0x300);
	dbg_set_breakpoint("START.MES", 0x10, NULL, NULL);
	dbg_set_breakpoint("OTHER.MES", 0x20, NULL, NULL);
	CHECK(!TAILQ_EMPTY(&memory_map));
	CHECK(vector_length(breakpoints) == 2);

	/* Calling ai5_reset_subsystems() must invoke dbg_reset() */
	test_call_ai5_reset_subsystems();
	CHECK(TAILQ_EMPTY(&memory_map));
	CHECK(vector_length(breakpoints) == 0);
	CHECK(breakpoints.a == NULL);
	CHECK(current_breakpoint == NULL);

	/* Re-loading the same range and setting breakpoints again works cleanly */
	dbg_load_file("START.MES", 0x1000, 0x200);
	dbg_set_breakpoint("START.MES", 0x10, NULL, NULL);
	dbg_reset();
	CHECK(TAILQ_EMPTY(&memory_map));
	CHECK(vector_length(breakpoints) == 0);

	printf("[PASS] AI5-10 dbg_reset & ai5_reset_subsystems memory_map + breakpoints cleanup\n");
}
