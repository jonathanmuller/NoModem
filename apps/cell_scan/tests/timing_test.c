/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* From apps/cell_scan: cc -std=c11 -Imain tests/timing_test.c -o timing_test && ./timing_test */
#include <assert.h>

#include "scan.h"

/* Build a PSS timestamp from OFDM symbol lengths in 30.72 MHz samples, not the scanner offsets. */
static void check_frame(enum cs_layout layout, int half)
{
	const uint64_t base = UINT64_C(5000000000);
	const int tdd = layout == CS_TDD_NORMAL;
	const int samples = (half + tdd) * 30720 + 160 + (tdd ? 2 : 6) * (2048 + 144);
	const uint64_t cycles = (uint64_t)samples * 240000 / 30720;
	struct cell c = {.layout = layout, .sf = half, .t_pss = base + cycles, .nprb = 50, .ports = 2};
	uint64_t start;
	assert(scan_frame_start(&c, &start) && start == base);
	c.t_pss = cycles;
	assert(scan_frame_start(&c, &start) && start == 0);
	c.t_pss--;
	assert(scan_frame_start(&c, &start) && start == 2399999);
	assert(scan_sib1_supported(&c) == !tdd);
	c.ports = 1;
	assert(!scan_sib1_supported(&c));
	c.ports = 2;
	c.nprb = 100;
	assert(!scan_sib1_supported(&c));
}

int main(void)
{
	for (int half = 0; half <= 5; half += 5) {
		check_frame(CS_FDD_NORMAL, half);
		check_frame(CS_TDD_NORMAL, half);
	}
	uint64_t start;
	struct cell c = {.layout = CS_FDD_EXT, .nprb = 50, .ports = 2};
	assert(!scan_frame_start(&c, &start) && !scan_sib1_supported(&c));
	c.layout = CS_TDD_EXT;
	assert(!scan_frame_start(&c, &start) && !scan_sib1_supported(&c));
	c.layout = CS_TDD_NORMAL;
	c.sf = 1;
	assert(!scan_frame_start(&c, &start));
	return 0;
}
