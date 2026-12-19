/* SPDX-License-Identifier: AGPL-3.0-or-later */
#pragma once
#include <stdint.h>

/* Single-threaded 16 MS/s search. Returns first strong PCI, -1 for no
 * candidate, -2 for invalid length or insufficient workspace. */
#ifdef LTE_REUSE_CAPTURE
/* Consumes the aligned snapshot. The caller supplies separate phase buffers. */
int search_snapshot(uint32_t *words, int count, float x[2][2048]);
#else
int search_words(const uint32_t *words, int count);
#endif
