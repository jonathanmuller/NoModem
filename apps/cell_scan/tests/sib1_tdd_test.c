/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "scan.h"

/* Synthetic BCCH-DL-SCH, not a captured cell. Exercise both the root and
 * extended SIB-Type encodings before tdd-Config and optional p-Max. */
static unsigned pos;
static uint8_t data[64];

static void put(unsigned v, unsigned n)
{
	assert(pos + n <= sizeof(data) * 8);
	while (n--) {
		data[pos / 8] |= ((v >> n) & 1U) << (7 - pos % 8);
		pos++;
	}
}

static int generate(unsigned sa, unsigned ssp, unsigned w, bool extra)
{
	pos = 0;
	memset(data, 0, sizeof(data));
	put(1, 2);
	put(extra ? 6 : 2, 3);
	put(0, 1);
	put(0, 3);
	put(1, 1);
	put(0x001, 12);
	put(0, 1);
	put(0x01, 8);
	put(1, 1);
	put(1, 16);
	put(9, 28);
	put(4, 3);
	put(0, 1);
	put(10, 6);
	if (extra) put(50, 6);
	put(38, 6);
	put(extra ? 1 : 0, 5);
	put(1, 3);
	put(0, 5);
	if (extra) {
		put(3, 3);
		put(2, 5);
		put(0, 1);
		put(1, 4);
		put(1, 1);
		put(0, 1);
		put(2, 6);
	}
	put(sa, 3);
	put(ssp, 4);
	put(w, 3);
	put(9, 5);
	return (int)((pos + 7) / 8);
}

int main(void)
{
	struct sib1_info si;
	for (int sa = 0; sa < 7; sa++)
		for (int sp = 0; sp < 9; sp++)
			for (int extra = 0; extra <= 1; extra++) {
				int n = generate(sa, sp, 6, extra);
				assert(!sib1_cell(data, n, &si));
				assert(si.tdd && si.band == 39 && si.assignment == sa && si.special_pattern == sp);
				assert(si.nplmn == 1 && si.plmn[0].mcc == 1 && si.plmn[0].mnc == 1 && si.plmn[0].mnc_digits == 2);
				for (int len = 0; len < n; len++) assert(sib1_cell(data, len, &si) != 0);
			}
	int n = generate(7, 0, 6, false);
	assert(sib1_cell(data, n, &si) != 0);
	n = generate(0, 9, 6, false);
	assert(sib1_cell(data, n, &si) != 0);
	n = generate(0, 0, 7, false);
	assert(sib1_cell(data, n, &si) != 0);
	puts("126 TDD SIB1 encodings, truncation and reserved values passed");
}
