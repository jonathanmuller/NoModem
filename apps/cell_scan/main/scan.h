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
};
int sib1_cell(const uint8_t *b, int size, struct sib1_info *out);

struct cell {
	int32_t khz;		/* the raster point */
	int pci, sf, band;	/* sf: half-frame indicated by SSS (0 or 5) */
	enum cs_layout layout;
	float signal_db, snr_db, cfo_hz, sss;
	uint64_t t_pss;		/* cycle count at the PSS's useful part */
	int nprb, ports, sfn;	/* nprb 0: no MIB */
	int32_t ppb;		/* the crystal value this cell gives (with a MIB) */
	bool xtal_ok;		/* precise CRS sync and valid MIB on normal FDD */
	bool weak;		/* a weak SSS: kept only with a MIB */
	bool sib1;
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
/* Best frequency match within the detected duplex mode, 0 if unknown. */
int scan_band(int32_t khz, bool tdd);
/* Inclusive downlink range in kHz, clipped to the radio. False if unavailable. */
bool scan_band_range(int band, int32_t range[2]);

/* A 1.02 ms capture must contain the full sync pair. FDD needs up to 151 us;
 * TDD needs up to 317 us. Cover the 5 ms cycle even where the bands overlap. */
struct scan_cadence { int bursts, step_us; };
static inline struct scan_cadence scan_cadence_for(int32_t khz)
{
	return scan_band(khz, true) ? (struct scan_cadence){8, 625} : (struct scan_cadence){6, 850};
}

#define SCAN_CYCLES_MS 240000U
/* TS 36.211 6.11.1.2, normal CP. From the half-frame boundary to the useful PSS:
 * FDD symbol 6: 13312 Ts; TDD symbol 2 of the next subframe: 30720 + 4544 Ts.
 * Use an equivalent boundary one frame later if the counter started mid-frame. */
static inline bool scan_frame_start(const struct cell *c, uint64_t *start)
{
	if (c->sf != 0 && c->sf != 5) return false;
	uint32_t offset = (uint32_t)c->sf * SCAN_CYCLES_MS;
	if (c->layout == CS_FDD_NORMAL) offset += 104000U;
	else if (c->layout == CS_TDD_NORMAL) offset += SCAN_CYCLES_MS + 35500U;
	else return false;
	*start = c->t_pss < offset ? c->t_pss + 10U * SCAN_CYCLES_MS - offset : c->t_pss - offset;
	return true;
}

static inline bool scan_sib1_supported(const struct cell *c)
{
	return c->layout == CS_FDD_NORMAL && c->nprb == 50 && c->ports == 2;
}

/* The crystal: the strongest cell's offset measured again (4 subframes); 0 and *ppb, or -1 (no cell with a MIB). */
int scan_xtal_measure(const struct cell *cells, int n, int32_t *ppb, int *which);
void scan_print(const struct cell *c, int n);
#endif
