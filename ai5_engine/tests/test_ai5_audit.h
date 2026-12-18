#ifndef AI5_TEST_AUDIT_H
#define AI5_TEST_AUDIT_H

#include <stdio.h>
#include <stdlib.h>

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		abort(); \
	} \
} while (0)

void run_test_ai5_03_map(void);
void run_test_ai5_04_and_07_datsuijan3(void);
void run_test_ai5_10_aishimai(void);
void run_test_ai5_10_debug_wb(void);
void test_call_ai5_reset_subsystems(void);

#endif /* AI5_TEST_AUDIT_H */
