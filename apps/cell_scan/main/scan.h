/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* cell_scan: the scan (scan.c) and SIB1's fields (sib1.c). */
#ifndef SCAN_H_
#define SCAN_H_

#include <stdbool.h>
#include <stdint.h>

#include "cell_search.h"

struct sib1_info {
	int nplmn, band;
	struct {
		int mcc, mnc, mnc_digits;
	} plmn[6];
	unsigned tac, cell_id;
	bool barred, tdd;
	uint8_t assignment, special_pattern; /* TDD-Config */
};
int sib1_cell(const uint8_t *b, int size, struct sib1_info *out);

struct cell {
	int32_t khz;		/* the raster point */
	int pci, sf, band;
	enum cs_layout layout;
	float signal_db, snr_db, cfo_hz, sss;
	uint64_t t_pss;		/* cycle count at the PSS's useful part (subframe sf, TDD: sf + 1) */
	int nprb, ports, sfn;	/* nprb 0: no MIB */
	int32_t ppb;		/* the crystal value this cell gives (with a MIB) */
	bool xtal_ok;		/* ppb from the CRS sync (precise), not only the PSS */
	bool weak;		/* a weak SSS: kept only with a MIB */
	uint8_t phich_res;	/* TDD: build the REGs once per PHICH multiplier */
	bool phich_ext;
	bool sib1;
	bool sib1_no_mem; /* 15/20 MHz: no memory for the decoder (no PSRAM) */
	struct sib1_info si;
};

#define SCAN_CELLS_MAX 32
#define SCAN_XTAL_MAX_PPB 25000 /* boards are about 10 ppm off; beyond 25 the raster point may be the wrong one */
/* Scan [lo, hi] kHz ranges on the 100 kHz raster; the cells (by frequency) into out, their count. The PSS search
 * spans +-shifts x 4.9 kHz (CS_SHIFTS_WIDE: an unknown crystal) and narrows once a MIB gives the crystal. */
int scan_run(const int32_t (*ranges)[2], int nranges, int shifts, struct cell *out, int max);
/* Signal meter: a line per PSS round (about a second) for cell pci (-1: the strongest) at khz until a key comes. */
void scan_lock(int32_t khz, int pci, int shifts);
/* Synthetic cells through the search on the chip: wrong ones, time per burst. */
void scan_selftest(void);
/* Non-zero: the scan prints each burst (power, PSS per root), each SSS verdict and each MIB try (`diag`). */
extern int scan_diag;
int scan_init(void);
/* The band of a downlink frequency (the common one when bands overlap), 0 if none. */
int scan_band(int32_t khz);

/* The crystal: the strongest cell's offset measured again (4 subframes); 0 and *ppb, or -1 (no cell with a MIB). */
int scan_xtal_measure(const struct cell *cells, int n, int32_t *ppb, int *which);
void scan_print(const struct cell *c, int n);
#endif
