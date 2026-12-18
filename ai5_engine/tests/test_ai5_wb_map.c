#include "../ai5-sdl2/src/map.c"
#include "test_ai5_audit.h"

void run_test_ai5_03_map(void)
{
	map_reset();

	map.cols = 10;
	map.rows = 10;
	ensure_map_tiles();

	struct ccd_sprite sp0 = {0};
	sp0.x = 1;
	sp0.y = 1;
	sp0.state = MAP_SP_ENABLED | MAP_SP_CAMERA;
	sp0.script_cmd = 5;
	sp0.script_repetitions = 3;

	struct ccd_sprite sp1 = {0};
	sp1.x = 1;
	sp1.y = 5;
	sp1.state = MAP_SP_ENABLED;
	sp1.script_cmd = 7;
	sp1.script_repetitions = 9;

	vector_set(struct ccd_sprite, map.sprites, 0, sp0);
	vector_set(struct ccd_sprite, map.sprites, 1, sp1);

	/* First pathing call on sprite 0 */
	map_path_sprite(0, 5, 3);
	CHECK(map.path.active);
	CHECK(vector_A(map.sprites, 0).script_cmd == 13);
	CHECK(vector_A(map.sprites, 0).script_repetitions == 0xff);
	CHECK(map.path.saved.cmd == 5);
	CHECK(map.path.saved.repetitions == 3);

	/* Re-entrant pathing call on same sprite 0 while active */
	map_path_sprite(0, 6, 4);
	CHECK(map.path.active);
	CHECK(map.path.saved.cmd == 5);
	CHECK(map.path.saved.repetitions == 3);
	CHECK(map.path.saved.state == (MAP_SP_ENABLED | MAP_SP_CAMERA));

	/* Re-entrant pathing call on different sprite 1 restores sprite 0 first */
	map_path_sprite(1, 5, 6);
	CHECK(map.path.active);
	CHECK(vector_A(map.sprites, 0).script_cmd == 5);
	CHECK(vector_A(map.sprites, 0).script_repetitions == 3);
	CHECK(vector_A(map.sprites, 0).state == (MAP_SP_ENABLED | MAP_SP_CAMERA));
	CHECK(vector_A(map.sprites, 1).script_cmd == 13);
	CHECK(map.path.saved.cmd == 7);
	CHECK(map.path.saved.repetitions == 9);

	/* Stop pathing restores sprite 1 */
	map_stop_pathing();
	CHECK(!map.path.active);
	CHECK(vector_A(map.sprites, 1).script_cmd == 7);
	CHECK(vector_A(map.sprites, 1).script_repetitions == 9);

	map_reset();
	printf("[PASS] AI5-03 map_path_sprite re-entrancy restores saved state\n");
}
