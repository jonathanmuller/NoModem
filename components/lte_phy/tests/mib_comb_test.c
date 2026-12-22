/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host test for esp_sdr_mib_comb_* against synthetic OFDM grids (normal CP, 1/2/4 ports). */
#include <assert.h>
#include <complex.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_sdr/dl_decode.h"
#include "lte_phy_internal.h"
#include "srsran/phy/common/sequence.h"

#ifndef CMPLXF
#define CMPLXF(x, y) __builtin_complex((float)(x), (float)(y))
#endif

static _Alignas(16) unsigned char arena[65536];
static size_t arena_used;
void pusch_arena_reset(void) { arena_used = 0; }
void *pusch_arena_alloc(uint32_t bytes)
{
	size_t p = arena_used;
	arena_used += (bytes + 15u) & ~15u;
	assert(arena_used <= sizeof(arena));
	return arena + p;
}

/* Words tag symbol 7..10 starts so fft1024_fwd returns the matching frequency grid. */
enum { START = 0, SYM7 = 7760, STEP = 1096, NWORDS = 16380 };
static uint32_t words[NWORDS];
static cplxf bins[4][1024];

void fft1024_fwd_sc16(int16_t *data) { (void)data; abort(); }
void fft1024_fwd(float *data)
{
	int l = (int)data[0] - 1;
	assert(l >= 0 && l < 4);
	memcpy(data, bins[l], sizeof(bins[l]));
}

static uint64_t rng = 0x9e3779b97f4a7c15ULL;
static float randu(void)
{
	rng ^= rng >> 12;
	rng ^= rng << 25;
	rng ^= rng >> 27;
	return (float)((rng * 0x2545F4914F6CDD1DULL) >> 40) * (1.0f / 16777216.0f);
}
static cplxf cgauss(float sigma)
{
	float u1 = randu();
	if (u1 < 1e-7f) u1 = 1e-7f;
	float r = sigma * sqrtf(-2.0f * logf(u1)), th = 6.2831853f * randu();
	return CMPLXF(r * cosf(th), r * sinf(th));
}

static int bin(int k) { return k < 300 ? 724 + k : k - 299; }

/* TS 36.212 BCH: 24-bit payload + CRC16 XOR port mask, tail-biting conv (133/171/165), sub-block interleave. */
static void encode_mib(int b3, int phich_ext, int phich_res, int sfn_hi8, int ports, uint8_t code[120])
{
	static const uint8_t perm[32] = {1,  17, 9,  25, 5,  21, 13, 29, 3,  19, 11, 27, 7,  23, 15, 31,
					 0,  16, 8,  24, 4,  20, 12, 28, 2,  18, 10, 26, 6,  22, 14, 30};
	uint8_t bits[40] = {0};
	unsigned v = ((unsigned)(b3 & 7) << 21) | ((unsigned)(phich_ext & 1) << 20) |
		     ((unsigned)(phich_res & 3) << 18) | ((unsigned)(sfn_hi8 & 0xFF) << 10);
	for (int i = 0; i < 24; i++) bits[i] = (uint8_t)((v >> (23 - i)) & 1U);
	unsigned crc = 0;
	for (int i = 0; i < 24; i++) {
		crc ^= (unsigned)bits[i] << 15;
		for (int b = 0; b < 1; b++) crc = (crc & 0x8000U) ? ((crc << 1) ^ 0x1021U) & 0xFFFFU : (crc << 1);
	}
	crc ^= (ports == 1 ? 0x0000U : ports == 2 ? 0xFFFFU : 0x5555U);
	for (int i = 0; i < 16; i++) bits[24 + i] = (uint8_t)((crc >> (15 - i)) & 1U);
	unsigned st = 0;
	for (int i = 34; i < 40; i++) st = (st >> 1) | ((unsigned)bits[i] << 5);
	uint8_t enc[120];
	for (int t = 0; t < 40; t++) {
		unsigned reg = ((unsigned)bits[t] << 6) | st;
		enc[3 * t + 0] = (uint8_t)(__builtin_parity(reg & 0133U));
		enc[3 * t + 1] = (uint8_t)(__builtin_parity(reg & 0171U));
		enc[3 * t + 2] = (uint8_t)(__builtin_parity(reg & 0165U));
		st = (reg >> 1) & 63U;
	}
	int nw = 0;
	for (int j = 0; j < 3; j++)
		for (int col = 0; col < 32; col++)
			for (int row = 0; row < 2; row++) {
				int idx = row * 32 + perm[col] - 24;
				if (idx >= 0) code[nw++] = enc[3 * idx + j];
			}
}

static void synth_frame(int pci, int ports, int seg, const uint8_t code[120], float snr_db, float oob_sigma)
{
	const cplxf h[4] = {CMPLXF(0.8f, 0.4f), CMPLXF(-0.3f, 0.6f), CMPLXF(0.1f, -0.8f), CMPLXF(-0.7f, 0.1f)};
	const float hpow = ports == 1 ? crealf(h[0] * conjf(h[0]))
				      : 0.5f * (crealf(h[0] * conjf(h[0]) + h[1] * conjf(h[1])));
	const float sigma = sqrtf(0.5f * hpow * powf(10.0f, -snr_db / 10.0f));
	memset(bins, 0, sizeof(bins));
	for (int l = 0; l < 4; l++) {
		int first = (SYM7 + l * STEP) * 25 / 24;
		words[first] = words[first + 1] = (uint32_t)(l + 1) << 10;
		for (int k = 0; k < 600; k++) {
			float ns = (oob_sigma > 0.0f && (k < 264 || k >= 336)) ? oob_sigma : sigma;
			bins[l][bin(k)] = cgauss(ns);
		}
		if (l > 1 || (l == 1 && ports < 4)) continue;
		srsran_sequence_state_t seq;
		float s[320];
		srsran_sequence_state_init(&seq, (uint32_t)((1024 * (15 + l) + 1) * (2 * pci + 1)));
		srsran_sequence_state_gen_f(&seq, 0.70710678f, s, 320);
		int np = (l == 0 && ports == 1) ? 1 : 2;
		for (int j = 0; j < np; j++) {
			int port = l == 1 ? 2 + j : j;
			int shift = (pci + 3 * (l ? 1 - j : j)) % 6;
			int i0 = oob_sigma > 0.0f ? 44 : 0, i1 = oob_sigma > 0.0f ? 56 : 100;
			for (int i = i0; i < i1; i++) {
				int m = 2 * (60 + i);
				bins[l][bin(6 * i + shift)] += h[port] * CMPLXF(s[m], s[m + 1]);
			}
		}
	}
	srsran_sequence_state_t seq;
	float s[1920];
	srsran_sequence_state_init(&seq, (uint32_t)pci);
	srsran_sequence_state_gen_f(&seq, 0.70710678f, s, 1920);
	const float *sc = s + seg * 480;
	const float scale = ports == 1 ? 1.0f : 0.70710678f;
	float q[480];
	for (int i = 0; i < 480; i++) q[i] = (code[i % 120] ? -sc[i] : sc[i]) * scale;
	int m = 0;
	for (int l = 0; l < 4; l++) {
		int k0 = -1;
		for (int k = 264; k < 336; k++) {
			if (l < 2 && k % 3 == pci % 3) continue;
			if (ports == 1) {
				bins[l][bin(k)] += h[0] * CMPLXF(q[m], q[m + 1]);
				m += 2;
				continue;
			}
			if (k0 < 0) { k0 = k; continue; }
			int p = (ports == 4) ? ((m / 4) & 1) : 0;
			cplxf h0 = h[p], h1 = h[ports == 4 ? p + 2 : 1];
			cplxf a = CMPLXF(q[m], q[m + 1]), b = CMPLXF(q[m + 2], q[m + 3]);
			bins[l][bin(k0)] += h0 * a - h1 * conjf(b);
			bins[l][bin(k)] += h0 * b + h1 * conjf(a);
			k0 = -1;
			m += 4;
		}
	}
	assert(m == 480);
}

int main(void)
{
	/* Verify encoder against known TS 36.212 golden codeword (50 PRB, ext=1, res=2, SFN 340, 4p). */
	uint8_t code[120];
	encode_mib(3, 1, 2, 340 >> 2, 4, code);
	static const uint8_t golden[15] = {0x64, 0xd8, 0x14, 0x29, 0xeb, 0xae, 0x1a, 0x36,
					   0x0a, 0x60, 0x88, 0x6f, 0xad, 0x44, 0x58};
	for (int i = 0; i < 120; i++) assert(code[i] == ((golden[i / 8] >> (7 - (i % 8))) & 1U));

	/* 1. 6-PRB (1.4 MHz) cell with loud out-of-band noise: clamped CRS interp decodes cleanly. */
	esp_sdr_dl_set_pci(17);
	encode_mib(0, 0, 1, 12, 2, code);
	struct esp_sdr_mib_comb comb;
	struct esp_sdr_mib m;
	assert(esp_sdr_mib_comb_init(&comb, 17) == 0);
	synth_frame(17, 2, 1, code, 10.0f, 8.0f);
	assert(esp_sdr_mib_comb_add(&comb, words, NWORDS, START, 0, &m) == 1);
	assert(m.ok && m.nprb == 6 && m.ports == 2 && m.sfn == (12 << 2) + 1);

	/* 2. Weak AWGN rescue (-5.5 dB) for 1/2/4 ports + unaligned TTI crossing + dropped frame gap:
	 *    single-frame esp_sdr_mib_decode misses while 40 ms combining recovers the exact MIB. */
	const int port_list[3] = {1, 2, 4};
	for (int pi = 0; pi < 3; pi++) {
		int ports = port_list[pi], pci = 42 + pi * 37;
		esp_sdr_dl_set_pci(pci);
		int rescued = 0;
		for (int trial = 0; trial < 20; trial++) {
			assert(esp_sdr_mib_comb_init(&comb, pci) == 0);
			int sfn0 = 342; /* starts mid-TTI (seg 2), crosses into SFN 344..347 */
			bool single_ok = false;
			int comb_ok = 0;
			for (int f = 0; f < 8 && !comb_ok; f++) {
				if (trial == 0 && f == 1) continue; /* exercise capture-drop gap */
				int sfn = (sfn0 + f) & 1023;
				encode_mib(3, 1, 2, sfn >> 2, ports, code);
				synth_frame(pci, ports, sfn & 3, code, -5.5f, 0.0f);
				struct esp_sdr_mib sm;
				if (esp_sdr_mib_decode(words, NWORDS, START, &sm) == 1) single_ok = true;
				comb_ok = esp_sdr_mib_comb_add(&comb, words, NWORDS, START, f, &m);
				if (comb_ok == 1) {
					assert(m.ok && m.nprb == 50 && m.ports == ports && m.sfn == sfn);
					assert(m.phich_ext == 1 && m.phich_res == 2);
				}
			}
			if (comb_ok == 1 && !single_ok) rescued++;
		}
		assert(rescued >= 14);
	}

	/* 3. Guard checks: duplicate/out-of-order frame_idx, PCI mismatch, reserved BW, wrong PCI. */
	esp_sdr_dl_set_pci(42);
	assert(esp_sdr_mib_comb_init(&comb, 42) == 0);
	encode_mib(6, 0, 0, 10, 2, code); /* reserved BW = 6 */
	for (int f = 0; f < 4; f++) {
		synth_frame(42, 2, f, code, 10.0f, 0.0f);
		assert(esp_sdr_mib_comb_add(&comb, words, NWORDS, START, f, &m) == 0);
	}
	assert(esp_sdr_mib_comb_add(&comb, words, NWORDS, START, 3, &m) == 0);
	assert(esp_sdr_mib_comb_add(&comb, words, NWORDS, START, 2, &m) == -EINVAL);
	esp_sdr_dl_set_pci(45);
	assert(esp_sdr_mib_comb_add(&comb, words, NWORDS, START, 4, &m) == -EINVAL);

	/* 4. Pure-noise false-accept gate: 2000 frames (24,000 slot checks) -> 0 accepts. */
	esp_sdr_dl_set_pci(100);
	assert(esp_sdr_mib_comb_init(&comb, 100) == 0);
	for (int f = 0; f < 2000; f++) {
		for (int l = 0; l < 4; l++)
			for (int k = 0; k < 1024; k++) bins[l][k] = cgauss(1.0f);
		assert(esp_sdr_mib_comb_add(&comb, words, NWORDS, START, f, &m) == 0);
	}
	puts("mib_comb_test: all checks passed");
	return 0;
}
