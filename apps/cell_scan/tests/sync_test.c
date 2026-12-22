/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* From apps/cell_scan:
 * cc -std=gnu11 -O2 -Imain tests/sync_test.c main/{pss,sss,synth}.c ../../scripts/fft1024_host.c -lm -o sync_test
 * ./sync_test */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "cell_search.h"

enum { N = 16380, AT = 8256 };
static uint32_t words[N];
static float x0[2048], x1[2048];

/* TS 36.211, 6.11: spacing in 30.72 MHz samples. TDD crosses a slot
 * boundary and includes the first symbol's longer normal prefix. Move
 * the whole synthetic SSS (including its guard) at 16 MS/s.
 * Its constant phase change with CFO cancels in the SSS metric. */
static void burst(int pci, int sf, enum cs_layout layout, float cfo, uint32_t *seed)
{
	const int ext = layout == CS_FDD_EXT || layout == CS_TDD_EXT;
	int lead = 2048 + (ext ? 512 : 144);
	if (layout >= CS_TDD_NORMAL) lead += 2 * 2048 + (ext ? 2 * 512 : 160 + 144);
	const int offset = (lead * 25 + 24) / 48 - 1142;
	cs_synth_words(words, N, AT, pci, sf, cfo, 100, 0, seed);
	const int sss = AT - 1142 - 75;
	memmove(words + sss - offset, words + sss, 1142 * sizeof(*words));
	memset(words + sss - offset + 1142, 0, offset * sizeof(*words));
}

static int search(struct cs_ident *id)
{
	struct pss_hit h;
	int n0 = cs_decimate(words, N, 0, x0), n1 = cs_decimate(words, N, CS_DEC / 2, x1);
	pss_search(x0, n0, CS_SHIFTS_WIDE, &h);
	return h.cand[h.best][0].metric >= CS_PSS_MIN && cs_identify(x0, n0, x1, n1, h.cand[h.best], id);
}

int main(void)
{
	if (pss_init()) return 1;
	uint32_t seed = 7;
	int bad = 0, cases = 0;
	struct cs_ident id;
	for (int layout = 0; layout < 4; layout++)
		for (int sf = 0; sf <= 5; sf += 5)
			for (int root = 0; root < 3; root++) {
				const int pci = 3 * (layout * 27 + sf) + root;
				const float cfo = (root - 1) * 17400.0f;
				burst(pci, sf, layout, cfo, &seed);
				if (!search(&id) || id.pci != pci || id.sss.sf != sf || (int)id.sss.layout != layout ||
				    fabsf(id.pss.cfo_hz - cfo) >= 1500) {
					fprintf(stderr, "miss: layout %d sf %d PCI %d\n", layout, sf, pci);
					bad++;
				}
				cases++;
			}
	for (int i = 0; i < 10; i++) {
		cs_synth_words(words, N, 0, 0, 0, 0, 0, 80, &seed);
		bad += search(&id);
	}
	pss_free();
	printf("%d sync pairs, 10 noise bursts, %d errors\n", cases, bad);
	return bad != 0;
}
