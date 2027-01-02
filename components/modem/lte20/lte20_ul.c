/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The send side of the 20 MHz cell: PUSCH and PUCCH placement on the 100 PRB uplink with the 50 PRB renderer of
 * lte_phy, then the uplink frequency rule. */
#include <errno.h>

#include "lte_ue_priv.h"

#include "lte20.h"

enum {
	shift_max = 49,       /* msg3_real_stage_shift_rb */
	pusch_max_prb = 8,    /* the PUSCH encoder's limit */
};
#define pucch_per_prb (36U / LTE20_DELTA_SHIFT) /* resources per PRB: 12 shifts x 3 covers (nCS-AN 0) */

struct esp_sdr_sib2_rach lte20_sib2; /* read from the cell before any send */

unsigned lte20_ul_mhz(unsigned band, unsigned dl_mhz)
{
	/* Downlink minus uplink (MHz) of the FDD bands with a downlink the S3 tunes (1840-2780 MHz). */
	static const uint16_t gap[][2] = {{1, 190}, {2, 80}, {3, 95}, {4, 400}, {7, 120}, {9, 95}, {10, 400},
					  {23, 180}, {25, 80}, {30, 45}, {65, 190}, {66, 400}};

	for (unsigned i = 0; i < sizeof(gap) / sizeof(gap[0]); i++) {
		/* The PRACH LO is 7 MHz lower, and the PLL reaches down to 1840 MHz. */
		if (gap[i][0] == band) return dl_mhz >= gap[i][1] + 1847U ? dl_mhz - gap[i][1] : 0;
	}
	return 0;
}

int lte20_pusch_map(unsigned rb_start, unsigned rb_count, unsigned *render_rb, int *shift_rb)
{
	const unsigned nprb = lte20_nprb(), rprb = lte20_render_prb();
	const int roff = lte20_render_offset();

	if (rb_count < 1 || rb_count > pusch_max_prb || rb_start + rb_count > nprb) return -EINVAL;
	int render = (int)(rprb / 2U) - (int)rb_count / 2;
	int shift = (int)rb_start - roff - render;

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
	const unsigned rprb = lte20_render_prb();
	const unsigned rm = rprb - 2U;

	return (struct esp_sdr_pucch1a_config){
		.pci = LTE20_PCI, .resource = (uint16_t)resource, .subframe = (uint8_t)subframe,
		.delta_shift = LTE20_DELTA_SHIFT, .cyclic_shifts = 0,
		.group_hopping = lte20_sib2.group_hopping, .cut = lte20_sib2.srs_ack && esp_sdr_srs_subframe(&lte20_sib2, subframe),
		/* Cyclic shift and cover do not depend on the PRB: only m moves to rm. */
		.bandwidth_prbs = (uint8_t)(render ? rprb : lte20_nprb()),
		.cqi_prbs = render ? (uint8_t)(rm - resource / pucch_per_prb) : LTE20_NRB_CQI,
	};
}

int lte20_pucch_stage(uint16_t resource, unsigned subframe, bool ack, float cfo_hz, size_t counts[3])
{
	const unsigned rm = lte20_render_prb() - 2U;
	const int roff = lte20_render_offset();
	unsigned prb[2], rendered[2];

	if (resource / pucch_per_prb > rm) return -EINVAL;
	const struct esp_sdr_pucch1a_config cell = pucch_config(resource, 0, false),
					    render = pucch_config(resource, subframe, true);
	int ret = esp_sdr_pucch1a_prb(&cell, prb);

	if (ret == 0) ret = esp_sdr_pucch1a_prb(&render, rendered);
	if (ret == 0) ret = esp_sdr_pucch1a_stage(&render, ack, cfo_hz, counts);
	if (ret == 0) {
		ret = msg3_real_bank_shift_slots((int)prb[0] - roff - (int)rendered[0],
						 (int)prb[1] - roff - (int)rendered[1]);
	}
	return ret;
}

static int tune(uint32_t mhz, int32_t *rest)
{
	int ret = esp_sdr_set_freq(mhz);

	*rest = esp_sdr_get_lo_residual_hz();
	return ret == -ERANGE ? 0 : ret;
}

int lte20_tune_all(struct lte20_lo_rest *rest)
{
	int ret = tune(LTE20_PRACH_LO_MHZ, &rest->prach_hz);

	if (ret == 0) ret = tune(LTE20_UL_MHZ, &rest->ul_hz);
	if (ret == 0) ret = tune(LTE20_DL_MHZ, &rest->dl_hz);
	return ret;
}

float lte20_ul_cfo_hz(float dl_cfo_hz, int32_t dl_rest_hz, int32_t tx_rest_hz)
{
	/* dl_cfo = -(crystal error at the downlink) - dl_rest; the uplink needs -(crystal error there) - tx_rest. */
	return (dl_cfo_hz + (float)dl_rest_hz) * ((float)LTE20_UL_MHZ / (float)LTE20_DL_MHZ) - (float)tx_rest_hz;
}
