/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The send side of the 20 MHz cell: PUSCH and PUCCH placement on the 100 PRB uplink with the 50 PRB renderer of
 * lte_phy, then the PRACH and the uplink frequency rule. */
#include <errno.h>

#include "lte_ue_priv.h"

#include "lte20.h"

enum {
	shift_max = 49,       /* msg3_real_stage_shift_rb */
	pusch_max_prb = 8,    /* the PUSCH encoder's limit */
	/* m = 48: slot 0 on PRB 24, slot 1 on PRB 25 of the 50 PRB grid, next to the carrier (weakest interpolation
	 * image). */
	pucch_render_m = 48,
	pucch_per_prb = 36 / LTE20_DELTA_SHIFT, /* resources per PRB: 12 shifts x 3 covers (nCS-AN 0) */
};

int lte20_pusch_map(unsigned rb_start, unsigned rb_count, unsigned *render_rb, int *shift_rb)
{
	const unsigned nrb = (unsigned)lte20_cell_prbs();
	const int offset = lte20_cell_offset_prb();

	if (rb_count < 1 || rb_count > pusch_max_prb || rb_start + rb_count > nrb) return -EINVAL;
	int render = LTE20_RENDER_PRB / 2 - (int)rb_count / 2;
	int shift = (int)rb_start - offset - render;

	if (shift > shift_max) {
		render += shift - shift_max;
		shift = shift_max;
	} else if (shift < -shift_max) {
		render -= -shift_max - shift;
		shift = -shift_max;
	}
	*render_rb = (unsigned)render;
	*shift_rb = shift;
	return 0;
}

static struct esp_sdr_pucch1a_config pucch_config(unsigned resource, unsigned subframe, bool render)
{
	return (struct esp_sdr_pucch1a_config){
		.pci = (uint16_t)lte20_cell_pci(), .resource = (uint16_t)resource, .subframe = (uint8_t)subframe,
		.delta_shift = LTE20_DELTA_SHIFT, .cyclic_shifts = 0,
		.group_hopping = LTE20_DMRS_GROUP_HOPPING != 0,
		/* Cyclic shift and cover do not depend on the PRB: only m moves to pucch_render_m. */
		.bandwidth_prbs = (uint8_t)(render ? lte20_render_prbs() : lte20_cell_prbs()),
		.cqi_prbs = render ? (uint8_t)(pucch_render_m - resource / pucch_per_prb) : LTE20_NRB_CQI,
	};
}

int lte20_pucch_prb(unsigned resource, unsigned prb[2])
{
	const struct esp_sdr_pucch1a_config cell = pucch_config(resource, 0, false);

	return esp_sdr_pucch1a_prb(&cell, prb);
}

int lte20_pucch_stage(const uint16_t *resources, unsigned count, unsigned subframe, bool ack, float cfo_hz,
		      size_t counts[3])
{
	unsigned prb[2], rendered[2];

	if (count == 0U || resources[0] / pucch_per_prb > pucch_render_m) return -EINVAL;
	const struct esp_sdr_pucch1a_config render = pucch_config(resources[0], subframe, true);
	int ret = lte20_pucch_prb(resources[0], prb);

	if (ret == 0) ret = esp_sdr_pucch1a_prb(&render, rendered);
	if (ret == 0) ret = esp_sdr_pucch1a_stage_sum(&render, resources, count, ack, cfo_hz, counts);
	if (ret == 0) {
		ret = msg3_real_bank_shift_slots((int)prb[0] - lte20_cell_offset_prb() - (int)rendered[0],
						 (int)prb[1] - lte20_cell_offset_prb() - (int)rendered[1]);
	}
	return ret;
}

/* ---- The PRACH of the 20 MHz cell (its root and zone, format 0) and the uplink frequency rule.
 * The preamble is made like the 10 MHz ones (scripts/cell_tables.c prach: srsRAN's chain at RB 7 of
 * 50 PRB) and sent the same way (lte_ue_access.c rach_send_preamble): three DAC banks, 14 samples
 * left out at each seam, the LO near the preamble. */

/* The preamble's DAC words (prach20.bin: 17112 words of the cyclic CP tail + 32000 words of the 800 us sequence
 * for format 1). */
extern const uint32_t prach20_words[] asm("_binary_prach20_bin_start");
static const size_t prach20_real_chunk_len[3] = {16380, 16380, 16352};
static const uint32_t *const prach20_real_chunk_w[3] = {prach20_words, prach20_words + 16380, prach20_words + 32760};

/* The one preamble in flash (RAPID 10). */
static const struct lte_prach_fixture preamble = {
	.chunks = prach20_real_chunk_w, .lengths = prach20_real_chunk_len, .rapid = 10,
};

static int tune(uint32_t khz, int32_t *rest)
{
	lte20_set_fofs(khz);
	int ret = esp_sdr_set_freq((khz + 500U) / 1000U);

	*rest = esp_sdr_get_lo_residual_hz();
	return ret == -ERANGE ? 0 : ret;
}

int lte20_tune_all(struct lte20_lo_rest *rest)
{
	int ret = tune(LTE20_PRACH_LO_KHZ, &rest->prach_hz);

	if (ret == 0) ret = tune(LTE20_UL_KHZ, &rest->ul_hz);
	if (ret == 0) ret = tune(LTE20_DL_KHZ, &rest->dl_hz);
	return ret;
}

float lte20_ul_cfo_hz(float dl_cfo_hz, int32_t dl_rest_hz, int32_t tx_rest_hz)
{
	/* dl_cfo = -(crystal error at the downlink) - dl_rest; the uplink needs -(crystal error there) - tx_rest. */
	return (dl_cfo_hz + (float)dl_rest_hz) * ((float)LTE20_UL_KHZ / (float)LTE20_DL_KHZ) - (float)tx_rest_hz;
}

int lte20_prach_send(unsigned rapid, unsigned prach_rb, float cfo_hz, uint32_t target_cycle)
{
	/* The hole the driver's seams leave at each bank seam, in samples: left out of the waveform. */
	static const size_t bank_gap_samples[2] = {14, 14};
	size_t counts[3];

	if (rapid != preamble.rapid) return -ENOENT;
	/* Desired PRACH centre (six RBs from prach_rb) relative to the uplink carrier; the stored sequence has its
	 * centre at -2.7 MHz (RB 7 of the 50 PRB generator grid). */
	const float cell_half = (float)lte20_cell_prbs() / 2.0f;
	const float desired_hz = ((float)prach_rb + 3.0f - cell_half) * (float)lte_rb_hz;
	const float fixture_hz = -2700000.0f;
	const float tx_lo_hz = (float)(LTE20_PRACH_LO_KHZ - LTE20_UL_KHZ) * 1000.0f;
	const float shift_hz = cfo_hz + desired_hz - (tx_lo_hz + fixture_hz);
	/* Format 1: a 684.375 us CP precedes the 800 us sequence. We send the last 427.8 us of CP + the 800 us
	 * sequence (10263 samples before the sequence start; 10263 * 6 = 61578 cycles). */
	if (LTE20_PRACH_FORMAT == 1) target_cycle += 61578U;
	lte20_set_fofs(LTE20_PRACH_LO_KHZ);
	int ret = esp_sdr_tx_loop_begin_on(ESP_SDR_RATE_40MSPS, LTE20_PRACH_LO_MHZ);

	if (ret != 0) return ret;
	ret = lte_stage_waveform(preamble.chunks, preamble.lengths, shift_hz, bank_gap_samples, counts);
	if (ret == 0) ret = esp_sdr_tx_fire_frame(counts, target_cycle);
	/* Back to the downlink with a short settle: the RAR window opens 3 ms after the preamble. */
	uint32_t settle = esp_sdr_retune_settle_us();

	esp_sdr_fastlock_set_settle(MIN(settle, 125U));
	lte20_set_fofs(LTE20_DL_KHZ);
	int switched = esp_sdr_tx_loop_end_on(LTE20_DL_MHZ);

	esp_sdr_fastlock_set_settle(settle);
	return ret != 0 ? ret : switched;
}
