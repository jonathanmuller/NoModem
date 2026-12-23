/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* lte20: the 20 MHz cell (100 PRB, two ports, normal CP, Ng=1), captured at 40 MS/s (6 cycles a
 * sample). `start` is where the subframe's first CP begins, in capture samples. */
#ifndef LTE20_H_
#define LTE20_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <esp_sdr/esp_sdr.h>

#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The 20 MHz cell (menuconfig "LTE 20 MHz cell"), the values the code cannot read from the cell before it
 * needs them (its SIB2). */
enum {
	LTE20_DL_KHZ = CONFIG_LTE20_CELL_DL_MHZ * 1000 + CONFIG_LTE20_CELL_DL_FRAC_KHZ,
	LTE20_UL_KHZ = CONFIG_LTE20_CELL_UL_MHZ * 1000 + CONFIG_LTE20_CELL_UL_FRAC_KHZ,
	LTE20_DL_MHZ = (LTE20_DL_KHZ + 500) / 1000,
	LTE20_UL_MHZ = (LTE20_UL_KHZ + 500) / 1000,
	LTE20_DL_FRAC_KHZ = CONFIG_LTE20_CELL_DL_FRAC_KHZ,
	LTE20_UL_FRAC_KHZ = CONFIG_LTE20_CELL_UL_FRAC_KHZ,
	LTE20_PCI = CONFIG_LTE20_CELL_PCI,
	LTE20_NPRB = 100,
	LTE20_PORTS = CONFIG_LTE20_CELL_PORTS,
	LTE20_PHICH_RES = CONFIG_LTE20_CELL_PHICH_RES,
#ifdef CONFIG_LTE20_CELL_PHICH_EXT
	LTE20_PHICH_EXT = 1,
#else
	LTE20_PHICH_EXT = 0,
#endif
	LTE20_PRACH_ROOT = CONFIG_LTE20_CELL_PRACH_ROOT,
	LTE20_PRACH_ZCZ = CONFIG_LTE20_CELL_PRACH_ZCZ,
	LTE20_PRACH_INDEX = CONFIG_LTE20_CELL_PRACH_INDEX,
	LTE20_PRACH_FORMAT = CONFIG_LTE20_CELL_PRACH_FORMAT,
	LTE20_DMRS_DELTA_SS = CONFIG_LTE20_CELL_DMRS_DELTA_SS,
	LTE20_DMRS_CYCLIC_SHIFT = CONFIG_LTE20_CELL_DMRS_CYCLIC_SHIFT,
#ifdef CONFIG_LTE20_CELL_DMRS_GROUP_HOPPING
	LTE20_DMRS_GROUP_HOPPING = 1,
#else
	LTE20_DMRS_GROUP_HOPPING = 0,
#endif
#ifdef CONFIG_LTE20_CELL_DMRS_SEQ_HOPPING
	LTE20_DMRS_SEQ_HOPPING = 1,
#else
	LTE20_DMRS_SEQ_HOPPING = 0,
#endif
	/* SIB2 values (the PRACH waveform in flash, prach20.bin, is made for the cell's root and zone, config 3). */
	LTE20_PRACH_RB = CONFIG_LTE20_CELL_PRACH_RB,
	LTE20_NRB_CQI = CONFIG_LTE20_CELL_NRB_CQI,
	LTE20_N1_PUCCH_AN = CONFIG_LTE20_CELL_N1_PUCCH_AN,
	LTE20_DELTA_SHIFT = CONFIG_LTE20_CELL_DELTA_SHIFT,
	/* The uplink is rendered on the 50 PRB grid (FFT 1024) and moved: 100-grid PRB = 50-grid PRB + 25 + shift. */
	LTE20_RENDER_PRB = 50,
	LTE20_RENDER_OFFSET = (LTE20_NPRB - LTE20_RENDER_PRB) / 2,
	/* PRACH: the LO sits 7 MHz under the carrier (0.2 MHz from a preamble at RB 7). The waveform is made for
	 * 50 PRB / RB 7 (2.7 MHz under the carrier): on 100 PRB that place is RB 7 + 25. */
	LTE20_PRACH_LO_KHZ = LTE20_UL_KHZ - 7000,
	LTE20_PRACH_LO_MHZ = (LTE20_PRACH_LO_KHZ + 500) / 1000,
	LTE20_PRACH_FIXTURE_RB = 7 + LTE20_RENDER_OFFSET,
};

#define LTE20_RATE ESP_SDR_RATE_40MSPS
#define LTE20_RATE_HZ 40000000U
#define LTE20_CYCLES_PER_SAMPLE 6U
#define LTE20_SF_CYCLES 240000U
/* A capture starts this many samples before the subframe (timing drift and the refine's range). */
#define LTE20_LEAD_SAMPLES 400U
/* Control capture: lead + 3 symbols + a margin, in one bank. */
#define LTE20_CTRL_SAMPLES 9600U
/* Subframe capture: lead + 14 symbols + a margin, across the three banks. */
#define LTE20_SF_CAPTURE 41200U

/* The cell to decode (any-cell builds, the scanner): PCI, antenna ports (2 or 4), the MIB's PHICH resource (0..3)
 * and duration, and its width: 75 (15 MHz) or 100 PRB, on the same 30.72 MS/s grid. Makes its REG tables. Other
 * builds take only LTE20_PCI, 2 ports, 100 PRB. 0, -EINVAL, -ENOTSUP, -ENOMEM. */
int lte20_cell_set(int pci, int ports, int phich_res, bool phich_ext, int nprb);
int lte20_cell_prbs(void);
int lte20_cell_ports(void);
int lte20_cell_pci(void);
int lte20_cell_offset_prb(void);
int lte20_render_prbs(void);

/* One-time tables (FFT twiddles, bin map) and the work buffers: about 31 KB of heap. 0 or -ENOMEM. */
int lte20_init(void);

/* Set esp_sdr_fofs_khz for the fractional part of a tune to kHz (before esp_sdr_set_freq / TX on that MHz). */
void lte20_set_fofs(uint32_t khz);

/* What lte20_control() looks for. */
#define LTE20_WANT_DL 0x1U    /* DCI 1A/2/2A for rnti (SI/P/RA-RNTI: common space; else UE space too) */
#define LTE20_WANT_UL 0x2U    /* DCI 0 for rnti (C-RNTI or temporary C-RNTI) */
#define LTE20_WANT_PHICH 0x4U /* PHICH for (phich_prb, phich_dmrs) */
#define LTE20_WANT_FAST 0x8U  /* the UE space before the common space, wide candidates first */

struct lte20_dl_grant {
	uint16_t rnti;
	uint8_t cce, aggregation; /* first CCE (PUCCH n1 = n1PUCCH-AN + cce) and level 1, 2, 4, 8 */
	uint8_t rb_start, nprb;   /* lowest PRB and the number of PRBs */
	uint8_t mcs, rv, ndi, harq, tpc;
	uint8_t modulation;       /* bits per symbol: 2, 4, 6 */
	uint16_t tbs;             /* transport block bits, without the CRC; 0: MCS 29..31, the block's first DCI tells */
	uint8_t format;           /* 1: DCI 1A; 2: DCI 2 (TM4, one TB); 3: DCI 2A (TM3, one TB) */
	uint8_t precoding;        /* 2 ports DCI 2: 0 transmit diversity, 1..4 one-layer weights; 4 ports DCI 2:
				   * 0 transmit diversity, 1..16 one-layer TPMI 0..15; supported DCI 2A/1A: 0 */
	bool unsupported;         /* two TBs, or a DCI 2/2A precoding this receiver cannot decode */
	uint32_t prb[4];          /* the allocation: bit (p % 32) of prb[p / 32] */
};

struct lte20_ul_grant {
	uint16_t rnti;
	uint8_t cce, aggregation;
	uint16_t riv;
	uint8_t rb_start, nprb;
	uint8_t mcs, ndi, tpc, dmrs, cqi, hopping;
};

struct lte20_control {
	uint8_t cfi;
	bool dl_found, ul_found;
	int8_t phich;         /* 1 ACK, 0 NACK, -1 not asked or not decodable */
	bool order;           /* a PDCCH order (DCI 1A, RIV all ones) for rnti: random access; not a block (dl_found
			       * false) */
	uint8_t dl_crc;       /* bit0/1/2: DCI 0/1A, DCI 2, DCI 2A CRC matched rnti (diagnostic) */
	float pcfich_quality; /* 0..1 */
	float phich_corr;
	float snr_db;         /* CRS SNR of symbol 0 */
	struct lte20_dl_grant dl;
	struct lte20_ul_grant ul;
};

struct lte20_request {
	uint16_t rnti;
	uint8_t want;         /* LTE20_WANT_* */
	uint8_t phich_prb;    /* lowest PRB of the PUSCH the PHICH answers */
	uint8_t phich_dmrs;   /* its DMRS cyclic shift field */
};

/* PCFICH, then PHICH and the PDCCH search of req (sf 0..9); CFI 3 in a two-symbol capture reads symbol 2 as
 * erasures. Returns 0 (out filled), -ENODATA (capture too short), -EIO (PCFICH), -EINVAL. */
int lte20_control(const struct esp_sdr_rx_span *span, int start, unsigned sf,
		  const struct lte20_request *req, struct lte20_control *out);

/* The PDSCH of grant (after lte20_control() on the same capture). Returns the TB length with the block in out,
 * or -EBADMSG (CRC), -ENOTSUP, -ENOSPC, -ENODATA, -ENOMEM. */
int lte20_pdsch(const struct esp_sdr_rx_span *span, int start, unsigned sf,
		const struct lte20_control *control, const struct lte20_dl_grant *grant,
		uint8_t *out, size_t cap);

/* HARQ: a failed C-RNTI block is kept (int8, <= 4 KB heap) and its next copy within 40 ms added. */

/* Cell timing: sf_abs 0 = subframe 0 of frame sfn0; SFN = (sfn0 + sf_abs / 10) % 1024. Steered by every locked
 * capture. */
struct lte20_cell {
	uint64_t ref_cycle;   /* cycle count (sdr_cycles64) at the start of subframe ref_sf */
	uint32_t ref_sf;
	int32_t rate_q16;     /* cycles per subframe on top of 240,000, Q16 (the eNB's clock against ours) */
	uint16_t sfn0;
	int16_t cal[2];       /* capture pipeline offsets in samples: control, subframe capture */
	bool cal_known[2];
	bool synced;
	float cfo_hz;         /* downlink CFO (the sync's, then pulled by every locked capture) */
};

/* LO to the downlink and the analog low-pass of the 40 MS/s captures. */
int lte20_rx_tune(void);
/* PSS/SSS + MIB (carrier centre, 16 MS/s, 10 MHz code): frame timing and SFN. 0, -ENOMSG, -ENOTSUP (MIB not
 * 100 PRB / 2 ports / Ng=1). */
int lte20_rx_sync(struct lte20_cell *cell);
/* The cycle count at which subframe sf_abs starts at the antenna (the send side's time base). */
uint64_t lte20_rx_cycle(const struct lte20_cell *cell, uint32_t sf_abs);
/* The first subframe at least lead_us ahead with sf_abs % period == phase. */
uint32_t lte20_rx_next(const struct lte20_cell *cell, unsigned period, unsigned phase, uint32_t lead_us);
/* Capture subframe sf_abs (>= 0.3 ms ahead for control, 0.9 ms for full, else -ETIME; sleeps if further) and
 * refine its start into *start. full: all three banks, else the capture bank. */
int lte20_rx_capture(struct lte20_cell *cell, uint32_t sf_abs, bool full,
		     struct esp_sdr_rx_span *span, int *start);
/* Capture length in samples: above ESP_SDR_SAMPLES_MAX a subframe capture, else the capture bank (= DAC bank 0:
 * save/restore a staged frame's first words). LTE20_CTRL2_SAMPLES holds two control symbols. */
#define LTE20_CTRL2_SAMPLES 6400U
int lte20_rx_capture_n(struct lte20_cell *cell, uint32_t sf_abs, unsigned samples,
		       struct esp_sdr_rx_span *span, int *start);
/* A two-symbol capture is not refined; this steers the cell clock by it afterwards. */
void lte20_rx_track(struct lte20_cell *cell, uint32_t sf_abs, const struct esp_sdr_rx_span *span, int start);
/* One TB for rnti from subframe sf_abs (subframe capture, control, PDSCH). Returns its length with *control
 * filled, -ENOMSG (no DCI 1A), -EBADMSG (CRC), or the errors above. A RAR is known ~12 ms after its subframe. */
int lte20_rx_block(struct lte20_cell *cell, uint32_t sf_abs, uint16_t rnti, uint8_t *out, size_t cap,
		   struct lte20_control *control);

/* ==== The send side (lte20_ul.c): the 100 PRB uplink on the 10 MHz renderer. ==== */

/* ---- Frequency ------------------------------------------------------------------------------ */

/* The LO's rest (esp_sdr_get_lo_residual_hz) after tuning to the downlink, the uplink carrier and the PRACH LO.
 * Read once per attempt, after the three tunes that also teach the fast lock. */
struct lte20_lo_rest {
	int32_t dl_hz, ul_hz, prach_hz;
};
/* Tune to the PRACH LO, the uplink and the downlink in turn (ends on the downlink) and note each rest.
 * 0, or the first tune error (-ERANGE counts as tuned). */
int lte20_tune_all(struct lte20_lo_rest *rest);
/* The shift that puts a transmission on its nominal frequency: the downlink CFO the receiver measured
 * (cell minus board, Hz) holds the crystal's error and the downlink LO's rest; the uplink LO has its own rest.
 * tx_rest_hz: rest->ul_hz for PUSCH/PUCCH, rest->prach_hz for the PRACH. */
float lte20_ul_cfo_hz(float dl_cfo_hz, int32_t dl_rest_hz, int32_t tx_rest_hz);

/* ---- PRACH ---------------------------------------------------------------------------------- */

/* Send the preamble (RAPID 10: the one in flash) so that its first sample leaves at target_cycle (calling CPU's
 * cycle counter): TX session on the PRACH LO, stage with the frequency shift for prach_rb, fire, back to receive
 * on the downlink. gaps: the two bank seams in cycles (may be NULL). 0, -ENOENT (another RAPID) or the radio's
 * error. */
int lte20_prach_send(unsigned rapid, unsigned prach_rb, float cfo_hz, uint32_t target_cycle);

/* ---- PUSCH and PUCCH on 100 PRB ---------------------------------------------------------------
 * The renderer works on the 50 PRB grid (FFT 1024). A frame is rendered near the centre of that grid and then
 * moved by whole resource blocks with the RB rotator (it keeps each symbol's phase at the end of its CP):
 * 100-grid PRB = 50-grid PRB + 25 + shift, shift within +-49. */

/* PUSCH: where to render a 100-grid allocation (grant.rb_start = *render_rb, grant.bandwidth_prbs = 50) and the
 * shift for msg3_real_stage_shift_rb*() after staging. -EINVAL outside the cell or wider than the renderer takes. */
int lte20_pusch_map(unsigned rb_start, unsigned rb_count, unsigned *render_rb, int *shift_rb);

/* PUCCH format 1/1a of the cell (nRB-CQI, deltaShift, nCS of the profile). A resource n1 is n1PUCCH-AN + the
 * first CCE of the downlink DCI, or the SR resource. */
/* The PRB of each slot on the 100 PRB grid. */
int lte20_pucch_prb(unsigned resource, unsigned prb[2]);
/* Render the 1 ms frame into the three DAC banks at its place: counts for esp_sdr_tx_fire_frame(). The same bit
 * (ack true: format 1a ACK; false: NACK, which is also the format 1 SR) on up to 4 resources; those outside the
 * PRB pair of resources[0] are left out. Takes the render (4.7 ms) plus the rotation of both slots (0.7 ms). */
int lte20_pucch_stage(const uint16_t *resources, unsigned count, unsigned subframe, bool ack, float cfo_hz,
		      size_t counts[3]);

#ifdef __cplusplus
}
#endif

#endif /* LTE20_H_ */
