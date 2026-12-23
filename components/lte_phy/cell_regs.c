/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The PDCCH REG order of a 50 or 100 PRB cell on the chip (36.211 6.2.4, 6.7, 6.9, 6.8.5), as srsRAN's
 * srsran_regs_init: any PCI, PHICH resource and duration; 1, 2 or 4 ports, normal CP. CONFIG_LTE_PHY_ANY_CELL
 * builds only. */
#include <stdbool.h>
#include <stdlib.h>

#include "cell_regs.h"
#include "esp_sdr/dl_decode.h"

uint16_t cell_pdcch_regs[3][CELL_REGS_MAX];
uint16_t cell_pdcch_nregs[3];
int cell_regs_pci = -1;

int cell_regs_make_mi(int pci, int phich_res, bool phich_ext, int ports, int nprb, int mi,
		      uint16_t *out, int max, uint16_t nout[3])
{
	static const uint8_t perm[32] = {1, 17, 9, 25, 5, 21, 13, 29, 3, 19, 11, 27, 7, 23, 15, 31,
					 0, 16, 8, 24, 4, 20, 12, 28, 2, 18, 10, 26, 6, 22, 14, 30};
	static const uint8_t ng6[4] = {1, 3, 6, 12}; /* 6 Ng, Ng = 1/6, 1/2, 1, 2 */
	if (pci < 0 || pci > 503 || phich_res < 0 || phich_res > 3 || ports < 1 || ports > 4 || ports == 3 ||
	    nprb < 6 || nprb > 100 || mi < 0 || mi > 2)
		return -1;
	const int nsc = 12 * nprb, nregs = 8 * nprb;
	const int groups = mi * ((ng6[phich_res] * nprb + 47) / 48); /* mi times ceil(Ng N / 8) */
	/* Scratch: the REGs, their use, the free ones per symbol and the CFI's list (heap: ~6 KB at 100 PRB). */
	uint16_t *reg = malloc(sizeof(uint16_t) * (size_t)(nregs + 3 * 3 * nprb + nregs));
	bool *used = calloc((size_t)nregs, sizeof(bool));
	if (!reg || !used) {
		free(reg);
		free(used);
		return -1;
	}
	uint16_t *list[3] = {reg + nregs, reg + nregs + 3 * nprb, reg + nregs + 6 * nprb}, *tmp = reg + nregs + 9 * nprb;
	int n = 0, count[3] = {0, 0, 0};
	/* Per PRB: symbol 0 has 2 REGs (6 REs, 2 CRS), symbols 1 and 2 have 3 (4 REs); with 4 ports symbol 1 has 2 like
	 * symbol 0. In order of k, then the symbol (srsran_regs_init). */
	const bool four = ports == 4;
	for (int prb = 0; prb < nprb; prb++) {
		static const uint8_t order2[8][2] = {{0, 0}, {1, 0}, {2, 0}, {1, 1}, {2, 1}, {0, 1}, {1, 2}, {2, 2}};
		static const uint8_t order4[7][2] = {{0, 0}, {1, 0}, {2, 0}, {2, 1}, {0, 1}, {1, 1}, {2, 2}};
		for (int i = 0; i < (four ? 7 : 8); i++) {
			const int l = four ? order4[i][0] : order2[i][0], j = four ? order4[i][1] : order2[i][1];
			reg[n++] = (uint16_t)(nsc * l + 12 * prb + j * (l == 0 || (four && l == 1) ? 6 : 4));
		}
	}
	/* PCFICH: 4 REGs of symbol 0 from k = 6 (PCI mod 2 N), a quarter of the band apart. */
	for (int i = 0; i < 4; i++) {
		const int k = (6 * (pci % (2 * nprb)) + (i * nprb / 2) * 6) % nsc;
		for (int r = 0; r < n; r++) used[r] |= reg[r] == k;
	}
	/* PHICH: mapping units of 3 REGs over the REGs left in symbols 0..2 (extended duration: one per symbol). */
	for (int r = 0; r < n; r++) {
		if (!used[r]) list[reg[r] / nsc][count[reg[r] / nsc]++] = (uint16_t)r;
	}
	for (int m = 0; m < groups; m++) {
		for (int i = 0; i < 3; i++) {
			const int l = phich_ext ? i : 0, nl = count[l];
			used[list[l][(pci * nl / count[0] + m + i * nl / 3) % nl]] = true;
		}
	}
	/* PDCCH per CFI: the free REGs of its symbols, through the 32-column interleaver, turned by the PCI. */
	for (int cfi = 1; cfi <= 3; cfi++) {
		int m = 0;
		for (int r = 0; r < n; r++) {
			if (!used[r] && reg[r] / nsc < cfi && m < max) tmp[m++] = reg[r];
		}
		const int rows = (m - 1) / 32 + 1, dummy = 32 * rows - m;
		int k = 0;
		for (int j = 0; j < 32; j++) {
			for (int i = 0; i < rows; i++) {
				const int at = i * 32 + perm[j];
				if (at < dummy) continue;
				out[(cfi - 1) * max + at - dummy] = tmp[(k - pci % m + m) % m];
				k++;
			}
		}
		nout[cfi - 1] = (uint16_t)(m / 9 * 9);
	}
	free(reg);
	free(used);
	return 0;
}

int cell_regs_make(int pci, int phich_res, bool phich_ext, int ports, int nprb, uint16_t *out, int max,
		   uint16_t nout[3])
{
	return cell_regs_make_mi(pci, phich_res, phich_ext, ports, nprb, 1, out, max, nout);
}

int esp_sdr_cell_regs_build(int pci, int phich_res, bool phich_ext, int ports)
{
	if (cell_regs_make(pci, phich_res, phich_ext, ports, 50, cell_pdcch_regs[0], CELL_REGS_MAX, cell_pdcch_nregs))
		return -1;
	cell_regs_pci = pci;
	return 0;
}
