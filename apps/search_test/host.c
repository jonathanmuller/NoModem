/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "main/search.h"

/* One 16 MS/s snapshot, in ESP-SDR's native little-endian CAP format.
 * The upper and lower fields match the S3 dump word used by cs_decimate.
 * Single-threaded: the search uses shared work buffers. */
int search(const unsigned char *data, int count)
{
	static uint32_t words[16380];
	if (count < 5120 || count > 16380) return -2;
	for (int i = 0; i < count; i++, data += 4)
		words[i] = data[0] | (data[1] << 8) | ((data[2] & 15) << 16);
	return search_words(words, count);
}
