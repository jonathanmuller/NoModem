/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include "cell_search.h"

int search(const unsigned char *data, int count);

int main(void)
{
	static uint32_t words[16380];
	static unsigned char raw[4 * 16380];
	uint32_t seed = 42;
	assert(search(raw, 5119) == -2);
	assert(search(raw, 16381) == -2);
	for (int n = 8192; n <= 16380; n += 8188) {
		for (int i = 0; i < 4; i++) {
			int pci = 123 + i;
			cs_synth_words(words, n, 3300, pci, 0, 12000, i == 3 ? 0 : 150, 40, &seed);
			for (int k = 0; k < n; k++)
				for (int j = 0; j < 4; j++)
					raw[4 * k + j] = words[k] >> (8 * j);
			assert(search(raw, n) == (i == 3 ? -1 : pci));
		}
	}
	return 0;
}
