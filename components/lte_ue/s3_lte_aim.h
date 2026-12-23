/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef S3_LTE_AIM_H_
#define S3_LTE_AIM_H_

/* A control look saw a DL DCI at `aim` subframe; the eNB repeats that HARQ block every 8 ms. When control
 * processing returns after the aimed copy, keep the 8 ms residue and aim at the next future copy instead of
 * discarding the capture. */
#include <stdint.h>

static inline uint32_t s3_lte_aim_next(uint32_t aim, uint32_t now, uint32_t period)
{
	if (aim == 0U || period == 0U || aim >= now) return aim;
	const uint32_t periods = (now - aim + period - 1U) / period;

	return aim + periods * period;
}

#endif
