/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stddef.h>

#include "scan.h"

/* Downlink ranges in 100 kHz units. Within a duplex mode, prefer the first match. */
static const struct { uint8_t band; uint16_t lo, hi; bool tdd; } bands[] = {
	{3, 18050, 18800, false}, {2, 19300, 19900, false}, {25, 19300, 19950, false},
	{70, 19950, 20200, false}, {1, 21100, 21700, false}, {4, 21100, 21550, false},
	{66, 21100, 22000, false}, {23, 21800, 22000, false},
	{30, 23500, 23600, false}, {7, 26200, 26900, false},
	{38, 25700, 26200, true}, {40, 23000, 24000, true}, {41, 24960, 26900, true},
};

int scan_band(int32_t khz, bool tdd)
{
	for (size_t i = 0; i < sizeof(bands) / sizeof(bands[0]); i++)
		if (bands[i].tdd == tdd && khz >= bands[i].lo * 100 && khz <= bands[i].hi * 100) return bands[i].band;
	return 0;
}

/* A requested band can be completely hidden by another in scan_band(). */
bool scan_band_range(int band, int32_t range[2])
{
	for (size_t i = 0; i < sizeof(bands) / sizeof(bands[0]); i++) {
		if (bands[i].band != band) continue;
		const int32_t lo = bands[i].lo * 100, hi = bands[i].hi * 100;
		range[0] = lo < 1840000 ? 1840000 : lo;
		range[1] = hi > 2780000 ? 2780000 : hi;
		return range[0] <= range[1];
	}
	return false;
}
