#define main ai5_host_main_unused
#include "../ai5-sdl2/src/main.c"
#undef main

#include "test_ai5_audit.h"

void test_call_ai5_reset_subsystems(void)
{
	ai5_reset_subsystems();
}
