/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SCAN_TIMING_H_
#define SCAN_TIMING_H_

#include "cell_search.h"
#include <esp_sdr/dl_decode.h>

/* PBCH captures need not be consecutive. Compare the full SFN, including its two low bits. */
static inline bool scan_mib_pair(const struct esp_sdr_mib *a, const struct esp_sdr_mib *b, unsigned frames)
{
	return frames && a->ok && b->ok && a->nprb > 0 && a->nprb == b->nprb && a->ports == b->ports &&
	       a->phich_ext == b->phich_ext && a->phich_res == b->phich_res &&
	       ((a->sfn + frames) & 1023U) == (unsigned)b->sfn;
}

/* 36.211 6.11.1.2, 240 MHz CPU. sf names the SSS subframe (0 or 5).
 * Normal CP: FDD PSS useful start at 13312 Ts in sf; TDD at 4544 Ts
 * in sf+1 (2 symbols and the third CP). One subframe is 30720 Ts. */
static inline uint32_t scan_pss_cycles(enum cs_layout layout, int sf)
{
	const uint32_t ts = layout == CS_TDD_NORMAL ? 30720 + 4544 : 13312;
	return (sf * 30720U + ts) * 125U / 16U;
}
#endif
