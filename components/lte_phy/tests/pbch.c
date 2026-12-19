/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Run with sh components/lte_phy/tests/pbch.sh. Test the public MIB decoder
 * from synthetic FFT bins, not the radio, synchronization or FFT itself. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_sdr/dl_decode.h"
#include "lte_phy_internal.h"
#include "srsran/phy/common/sequence.h"

static _Alignas(16) unsigned char arena[32768];
static size_t used;
void pusch_arena_reset(void) { used = 0; }
void *pusch_arena_alloc(uint32_t bytes)
{
	size_t pos = used;
	used += (bytes + 15u) & ~15u;
	if (used > sizeof arena) abort();
	return arena + pos;
}

/* Words tag the first sample of each symbol. Select bins by symbol, not by
 * call order: the decoder can revisit a symbol on a different attempt. */
enum { PCI = 42, START = -7760, STEP = 1096, N = (4 * STEP + 1023) * 25 / 24 + 2 };
static uint32_t words[N];
static cplxf bins[5][1024];
static int transforms;
void fft1024_fwd_sc16(int16_t *data) { (void)data; abort(); }
void fft1024_fwd(float *data)
{
	int l = (int)data[0] - 1;
	if (l < 0 || l >= 5) abort();
	memcpy(data, bins[l], sizeof bins[l]);
	transforms++;
}

/* TS 36.212 BCH: 24 bits + CRC16 XOR 0x5555, tail-biting convolutional
 * coding (133,171,165 octal), sub-block interleaving, MSB first. The 120
 * bits repeat four times in segment 0. 0x795400: 50 PRB, extended PHICH,
 * resource 2, SFN 340. Also flip the last CRC bit or use reserved BW 6. */
static const uint8_t good[] = {0x64,0xd8,0x14,0x29,0xeb,0xae,0x1a,0x36,0x0a,0x60,0x88,0x6f,0xad,0x44,0x58};
static const uint8_t bad_crc[] = {0x74,0x58,0x04,0x21,0xab,0xbe,0x9a,0x27,0x0a,0x20,0x98,0xeb,0xbc,0x44,0x58};
static const uint8_t reserved[] = {0x6c,0xda,0x39,0x21,0xe0,0xe6,0x8c,0xba,0x22,0x02,0xda,0x6d,0x21,0x40,0x19};

static int bin(int k) { return k < 300 ? 724 + k : k - 299; }

static void fixture(const uint8_t *code, bool weak, int repetitions)
{
	const cplxf h[] = {0.8f + 0.4f*I, -0.3f + 0.6f*I, 0.1f - 0.8f*I, -0.7f + 0.1f*I};
	srsran_sequence_state_t seq;
	float s[480];
	memset(bins, 0, sizeof bins);
	for (int l = 0; l <= 4; l++) {
		int first = l * STEP * 25 / 24;
		words[first] = words[first + 1] = (l + 1) << 10;
		if (l == 2 || l == 3) continue;
		/* Slot 1 CRS: the two combs swap on symbols 1 and 4. */
		srsran_sequence_state_init(&seq, (1024 * (15 + l) + 1) * (2 * PCI + 1));
		srsran_sequence_state_gen_f(&seq, 0.70710678f, s, 320);
		for (int j = 0; j < 2; j++) {
			int port = l == 1 ? 2 + j : j;
			int shift = (PCI + 3 * (l ? 1 - j : j)) % 6;
			for (int i = 0; i < 100; i++) {
				/* Local impairment: invert the central early pilots, with
				 * half amplitude on ports 2/3. Neighbours and late pilots stay intact. */
				float gain = weak && l < 2 && i >= 43 && i <= 56 ? (l ? -0.5f : -1.0f) : 1.0f;
				int m = 2 * (60 + i);
				bins[l][bin(6 * i + shift)] = gain * h[port] * (s[m] + I*s[m + 1]);
			}
		}
	}
	srsran_sequence_state_init(&seq, PCI);
	srsran_sequence_state_gen_f(&seq, 0.5f, s, 480); /* QPSK and diversity scaling */
	for (int i = 0; i < 480; i++)
		if (code[i % 120 / 8] & (128 >> (i % 8))) s[i] = -s[i];
	memset(s + 120 * repetitions, 0, (4 - repetitions) * 120 * sizeof(*s));
	int n = 0;
	for (int l = 0; l < 4; l++) {
		int k0 = -1;
		for (int k = 264; k < 336; k++) {
			if (l < 2 && k % 3 == PCI % 3) continue;
			if (k0 < 0) { k0 = k; continue; }
			int p = (n / 4) % 2; /* SFBC-FSTD pairs: 0/2 then 1/3 */
			cplxf a = s[n] + I*s[n + 1], b = s[n + 2] + I*s[n + 3];
			bins[l][bin(k0)] = h[p]*a - h[p + 2]*conjf(b);
			bins[l][bin(k)] = h[p]*b + h[p + 2]*conjf(a);
			k0 = -1;
			n += 4;
		}
	}
	if (n != 480) abort();
}

static void check(const char *name, int pci, int count, int prb, int cost)
{
	struct esp_sdr_mib m = {0};
	int hit = prb != 0;
	esp_sdr_dl_set_pci(pci);
	transforms = 0;
	int rc = esp_sdr_mib_decode(words, count, START, &m);
	if (rc != hit || m.ok != hit || transforms != cost ||
	    (hit && (m.nprb != prb || m.phich_ext != 1 || m.phich_res != 2 || m.sfn != 340 || m.ports != 4))) {
		fprintf(stderr, "%s: rc=%d ok=%d PRB=%d PHICH=%d/%d SFN=%d ports=%d FFTs=%d\n",
			name, rc, m.ok, m.nprb, m.phich_ext, m.phich_res, m.sfn, m.ports, transforms);
		exit(1);
	}
}

int main(void)
{
	fixture(good, false, 4);
	check("clean", PCI, N, 50, 9);
	fixture(good, true, 4);
	check("one sample short", PCI, N - 1, 0, 9);
	check("weak", PCI, N, 50, 16);
	check("wrong PCI", PCI + 3, N, 0, 16);
	memset(bins[4], 0, sizeof bins[4]);
	check("missing late comb", PCI, N, 0, 16);
	/* With only one copy, the code is intact but lacks coherent gain. */
	fixture(good, true, 1);
	check("no repetition", PCI, N, 0, 16);
	fixture(bad_crc, true, 4);
	check("damaged CRC", PCI, N, 0, 16);
	/* Legacy reports -1 for a reserved width. Only the retry rejects it. */
	fixture(reserved, false, 4);
	check("clean reserved bandwidth", PCI, N, -1, 9);
	fixture(reserved, true, 4);
	check("reserved bandwidth", PCI, N, 0, 16);
	puts("PBCH: nine host checks passed");
}
