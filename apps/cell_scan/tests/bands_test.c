/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* From apps/cell_scan: cc -std=c11 -Imain main/bands.c tests/bands_test.c -o bands_test && ./bands_test */
#include <assert.h>
#include <stddef.h>

#include "scan.h"

/* Nominal timing at 1 MS/s, 1022 full decimated samples. Round SSS leads up. */
static void check_coverage(int32_t khz, int lead, int bursts)
{
	const struct scan_cadence c = scan_cadence_for(khz);
	assert(c.bursts == bursts);
	for (int t = 0; t < 5000; t++) {
		bool covered = false;
		for (int k = 0; k < c.bursts; k++) {
			const int pos = (t + 5000 - k * c.step_us) % 5000;
			if (pos >= lead && pos + CS_PSS_LEN <= 1022) covered = true;
		}
		assert(covered);
	}
}

int main(void)
{
	static const int expected[][3] = {
		{1, 2110, 2170}, {2, 1930, 1990}, {3, 1840, 1880}, {4, 2110, 2155}, {7, 2620, 2690},
		{23, 2180, 2200}, {25, 1930, 1995}, {30, 2350, 2360},
		{38, 2570, 2620}, {40, 2300, 2400}, {41, 2496, 2690}, {66, 2110, 2200}, {70, 1995, 2020},
	};
	int32_t range[2];
	for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
		assert(scan_band_range(expected[i][0], range));
		assert(range[0] == expected[i][1] * 1000);
		assert(range[1] == expected[i][2] * 1000);
	}
	assert(!scan_band_range(0, range));
	assert(!scan_band_range(99, range));
	/* A label is a best guess, not the inverse of a range lookup. */
	assert(scan_band(2110000, false) == 1);
	assert(scan_band(1995000, false) == 25);
	assert(scan_band(2200100, false) == 0);
	assert(scan_band(2590000, true) == 38);
	assert(scan_band(2590000, false) == 0);
	assert(scan_band(2355000, true) == 40);
	assert(scan_band(2355000, false) == 30);
	assert(scan_band(2650000, true) == 41);
	assert(scan_band(2650000, false) == 7);
	assert(scan_band(2110000, true) == 0);
	check_coverage(2110000, 72, 6);
	check_coverage(2110000, 84, 6);
	check_coverage(2590000, 215, 8);
	check_coverage(2355000, 250, 8);
	check_coverage(2650000, 250, 8);
	return 0;
}
