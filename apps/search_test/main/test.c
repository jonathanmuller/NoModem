/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <math.h>
#include <stdio.h>
#include "cell_search.h"
#include "esp_timer.h"

void fft1024_init(void);
enum { samples = 5120 };
static uint32_t words[samples];
static float x[2][2 * (samples / CS_DEC)];

void app_main(void)
{
	printf("NoModem %s synthetic search only\n", CONFIG_IDF_TARGET);
	fft1024_init();
	if (pss_init()) {
		puts("FAIL: insufficient memory");
		return;
	}
	uint32_t seed = 42;
	int errors = 0;
	for (int i = 0; i < 4; i++) {
		const int pci = 123 + i, sf = i % 2 ? 5 : 0;
		const float offset = (i - 1) * 12000.0f;
		const bool noise = i == 3;
		cs_synth_words(words, samples, 3300, pci, sf, offset, noise ? 0 : 150, 40, &seed);
		int64_t start = esp_timer_get_time();
		int n = cs_decimate(words, samples, 0, x[0]);
		int m = cs_decimate(words, samples, CS_DEC / 2, x[1]);
		struct pss_hit h;
		struct cs_ident id;
		pss_search(x[0], n, CS_SHIFTS_WIDE, &h);
		int found = cs_identify(x[0], n, x[1], m, h.cand[h.best], &id);
		bool ok = noise ? !found : found && id.pci == pci && id.sss.sf == sf &&
			fabsf(id.pss.cfo_hz - offset) < 1500;
		errors += !ok;
		printf("case %d: PCI %d (%ld ms) %s\n", i, found ? id.pci : -1,
		       (long)((esp_timer_get_time() - start) / 1000), ok ? "ok" : "FAIL");
	}
	pss_free();
	printf("search_test: %d errors\n", errors);
}
