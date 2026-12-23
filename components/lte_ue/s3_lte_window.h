/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef S3_LTE_WINDOW_H_
#define S3_LTE_WINDOW_H_

/* Bounded post-auth window after Msg4: a post-auth reply extends to at least slack after it, never past the
 * hard cap after Msg4, and never shrinks the current window. */
#include <stdint.h>

static inline uint32_t s3_lte_window_extend(uint32_t msg4_sf, uint32_t current, uint32_t sf,
					    uint32_t window_ms, uint32_t slack_ms, uint32_t cap_ms)
{
	uint32_t end = msg4_sf + window_ms;

	if (sf + slack_ms > end) end = sf + slack_ms;
	if (end > msg4_sf + cap_ms) end = msg4_sf + cap_ms;
	return end > current ? end : current;
}

#endif
