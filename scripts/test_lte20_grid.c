/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host check: cc -std=c11 -Icomponents/modem/lte20 scripts/test_lte20_grid.c && ./a.out */
#include <assert.h>
#include <stdio.h>

#include "lte20_grid.h"

int main(void)
{
	/* 75 PRB: the central 72 REs cover five PRBs and half of each boundary PRB. */
	assert(lte20_pdsch_re_mask(900, 33, true, false, 0) == 0xfffU);
	assert(lte20_pdsch_re_mask(900, 34, true, false, 0) == 0x03fU);
	assert(lte20_pdsch_re_mask(900, 35, true, false, 0) == 0);
	assert(lte20_pdsch_re_mask(900, 39, true, false, 0) == 0);
	assert(lte20_pdsch_re_mask(900, 40, true, false, 0) == 0xfc0U);
	assert(lte20_pdsch_re_mask(900, 41, true, false, 0) == 0xfffU);
	assert(lte20_pdsch_re_mask(900, 34, true, true, 1) == 0x02dU);
	assert(lte20_pdsch_re_mask(900, 40, true, true, 1) == 0xb40U);
	assert(lte20_pdsch_re_mask(900, 34, false, true, 1) == 0xb6dU);

	/* 100 PRB: no half PRBs at the edges. */
	assert(lte20_pdsch_re_mask(1200, 46, true, false, 0) == 0xfffU);
	assert(lte20_pdsch_re_mask(1200, 47, true, false, 0) == 0);
	assert(lte20_pdsch_re_mask(1200, 52, true, false, 0) == 0);
	assert(lte20_pdsch_re_mask(1200, 53, true, false, 0) == 0xfffU);

	/* 1-port CRS: 2 CRS REs per PRB (10 data REs); intersecting v=0 and v=3 gives the 2-port mask. */
	for (int pci6 = 0; pci6 < 6; pci6++) {
		const int v0 = pci6, v3 = (pci6 + 3) % 6, vs3 = pci6 % 3;
		const unsigned m0 = lte20_pdsch_re_mask_1p(1200, 0, false, true, v0);
		const unsigned m3 = lte20_pdsch_re_mask_1p(1200, 0, false, true, v3);
		assert(__builtin_popcount(m0) == 10 && __builtin_popcount(m3) == 10);
		assert((m0 & m3) == lte20_pdsch_re_mask(1200, 0, false, true, vs3));
		assert((lte20_pdsch_re_mask_1p(900, 34, true, true, v0) &
			lte20_pdsch_re_mask_1p(900, 34, true, true, v3)) ==
		       lte20_pdsch_re_mask(900, 34, true, true, vs3));
		assert((lte20_pdsch_re_mask_1p(900, 40, true, true, v0) &
			lte20_pdsch_re_mask_1p(900, 40, true, true, v3)) ==
		       lte20_pdsch_re_mask(900, 40, true, true, vs3));
	}
	puts("ok: PDSCH center-band and 1-port resource elements");
	return 0;
}
