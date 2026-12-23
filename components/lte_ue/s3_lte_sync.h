/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef S3_LTE_SYNC_H_
#define S3_LTE_SYNC_H_

/* Crystal-correction retry policy for access20(): a failed sync must not leave a swept or accumulated
 * correction behind; a successful sync keeps its measured correction for the next attempt. */
#include <math.h>
#include <stdint.h>

static inline int32_t s3_lte_sync_steer_ppb(int32_t current, float cfo_hz, int32_t dl_khz)
{
	return current - (int32_t)lroundf(cfo_hz * 1.0e6f / (float)dl_khz);
}

static inline int32_t s3_lte_sync_retry_ppb(int32_t base, int tries, float cfo_hz, int32_t current,
					    int32_t dl_khz)
{
	if (fabsf(cfo_hz) > 30.0f && fabsf(cfo_hz) <= 2500.0f) {
		return s3_lte_sync_steer_ppb(current, cfo_hz, dl_khz);
	}
	const int step = 800 * (tries / 2 + 1);

	return base + ((tries & 1) ? step : -step);
}

static inline int32_t s3_lte_sync_finish_ppb(int32_t base, int32_t current, int ret)
{
	return ret == 0 ? current : base;
}

#endif
