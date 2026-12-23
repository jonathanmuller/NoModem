/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "cell_regs.h"
#include "l20_tables.h"

int main(void)
{
	const uint16_t *ref[] = {l20_pdcch_regs_cfi1, l20_pdcch_regs_cfi2, l20_pdcch_regs_cfi3};
	uint16_t regs[3 * 800], n[3];
	assert(!cell_regs_make_mi(L20_TAB_PCI, 2, false, 2, 100, 1, regs, 800, n));
	for (int i = 0; i < 3; i++) {
		assert(n[i] == l20_pdcch_nregs[i]);
		assert(!memcmp(ref[i], regs + 800 * i, n[i] * sizeof(uint16_t)));
	}
	assert(cell_regs_make_mi(0, 2, false, 2, 100, 3, regs, 800, n) < 0);
	for (int mi = 0; mi <= 2; mi++)
		for (int pci = 0; pci < 504; pci++)
			for (int h = 0; h < 8; h++) {
				static const int groups[] = {3, 7, 13, 25};
				assert(!cell_regs_make_mi(pci, h / 2, h % 2, 2, 100, mi, regs, 800, n));
				for (int i = 0; i < 3; i++) {
					bool used[3600] = {0};
					int phich = mi * groups[h / 2] * (h % 2 ? i + 1 : 3);
					assert(n[i] == (196 + 300 * i - phich) / 9 * 9);
					for (int r = 0; r < n[i]; r++) {
						int k = regs[800 * i + r];
						assert(k < 1200 * (i + 1) && !used[k]);
						used[k] = true;
					}
				}
			}
	puts("20 MHz REGs: all PCIs, PHICH resources, durations and multipliers passed");
}
