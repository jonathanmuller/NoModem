/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host test of 1-port SIB1 decoding across 10 MHz (dl_rar.c) and 15/20 MHz (lte20_pdcch.c + lte20_pdsch.c).
 * Builds 3GPP TS 36.211/36.212 single-antenna-port (port 0) synthetic FFT grids (CRS port 0 only, 1-port PCFICH,
 * 1-port PDCCH DCI 1A for SI-RNTI, and 1-port PDSCH with 10 data REs/PRB on CRS symbols), adds a rotated complex
 * channel and AWGN, and verifies that the real decoders recover the exact SIB1 payload and cell fields. */
#include <complex.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_sdr/dl_decode.h"
#include "esp_sdr/esp_sdr_rx.h"
#include "lte_phy_internal.h"
#include "lte20.h"
#include "lte20_grid.h"
#include "lte20_priv.h"
#include "scan.h"
#include "srsran.h"

#ifndef M_SQRT1_2
#define M_SQRT1_2 0.70710678118654752440
#endif

extern const uint32_t f1_list[], f2_list[];

/* ---- Shared helpers (3GPP coding, matching TS 36.212 independently of decoders) ---- */

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { fprintf(stderr, "FAIL: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); fails++; } } while (0)

static unsigned rng_state = 1234567u;
static float gauss(void)
{
	float u1, u2;
	do {
		rng_state = rng_state * 1664525u + 1013904223u;
		u1 = (float)(rng_state >> 8) * (1.0f / 16777216.0f);
	} while (u1 <= 1e-6f);
	rng_state = rng_state * 1664525u + 1013904223u;
	u2 = (float)(rng_state >> 8) * (1.0f / 16777216.0f);
	return sqrtf(-2.0f * logf(u1)) * cosf(6.283185307f * u2);
}

static unsigned bit_at(const uint8_t *b, int i) { return (b[i >> 3] >> (7 - (i & 7))) & 1U; }

static void put_bits(uint8_t *b, int *pos, unsigned v, int n)
{
	for (int i = n - 1; i >= 0; i--, (*pos)++) {
		if ((v >> i) & 1U) b[*pos / 8] |= (uint8_t)(0x80U >> (*pos % 8));
	}
}

/* Minimal valid SIB1 UPER message (256 bits = 32 bytes, matching apps/cell_scan/main/sib1.c). */
static void make_sib1_msg(uint8_t out[32], int mcc, int mnc, int mnc_digits, unsigned tac, unsigned cell_id,
			  int band, bool tdd, int tdd_cfg, int tdd_ssp)
{
	int pos = 0;
	memset(out, 0, 32);
	put_bits(out, &pos, 0, 1); /* c1 */
	put_bits(out, &pos, 1, 1); /* systemInformationBlockType1 */
	put_bits(out, &pos, tdd ? 6U : 4U, 3); /* p-Max present, tdd-Config optional */
	put_bits(out, &pos, 0, 1); /* csg-Identity absent */
	put_bits(out, &pos, 0, 3); /* 1 PLMN */
	put_bits(out, &pos, 1, 1); /* mcc present */
	put_bits(out, &pos, (unsigned)(mcc / 100 % 10), 4);
	put_bits(out, &pos, (unsigned)(mcc / 10 % 10), 4);
	put_bits(out, &pos, (unsigned)(mcc % 10), 4);
	put_bits(out, &pos, (unsigned)(mnc_digits - 2), 1);
	if (mnc_digits == 3) put_bits(out, &pos, (unsigned)(mnc / 100 % 10), 4);
	put_bits(out, &pos, (unsigned)(mnc / 10 % 10), 4);
	put_bits(out, &pos, (unsigned)(mnc % 10), 4);
	put_bits(out, &pos, 1, 1); /* notReserved */
	put_bits(out, &pos, tac & 0xffffU, 16);
	put_bits(out, &pos, cell_id & 0xfffffffU, 28);
	put_bits(out, &pos, 1, 1); /* notBarred */
	put_bits(out, &pos, 0, 1); /* intraFreqReselection */
	put_bits(out, &pos, 0, 1); /* csg-Indication */
	put_bits(out, &pos, 0, 1); /* q-RxLevMinOffset absent */
	put_bits(out, &pos, 25, 6); /* q-RxLevMin */
	put_bits(out, &pos, 40, 6); /* p-Max */
	put_bits(out, &pos, (unsigned)(band - 1), 6); /* freqBandIndicator */
	put_bits(out, &pos, 0, 5); /* schedulingInfoList: 1 entry */
	put_bits(out, &pos, 1, 3); /* rf16 */
	put_bits(out, &pos, 0, 5); /* empty sib-MappingInfo */
	if (tdd) {
		put_bits(out, &pos, (unsigned)tdd_cfg, 3);
		put_bits(out, &pos, (unsigned)tdd_ssp, 4);
	}
	put_bits(out, &pos, 3, 3); /* si-WindowLength */
	put_bits(out, &pos, 7, 5); /* valueTag */
}

static unsigned crc16(const uint8_t *bits, int n)
{
	unsigned crc = 0;
	for (int i = 0; i < n; i++) {
		unsigned fb = ((crc >> 15) & 1U) ^ bits[i];
		crc = ((crc << 1) & 0xffffU) ^ (fb ? 0x1021U : 0U);
	}
	return crc;
}

static void crc24a_attach(uint8_t *b, int n)
{
	uint32_t crc = 0;
	for (int i = 0; i < n; i++) {
		uint32_t fb = ((crc >> 23) & 1U) ^ bit_at(b, i);
		crc = (crc << 1) & 0xffffffU;
		if (fb) crc ^= 0x864CFBU;
	}
	for (int i = 0; i < 3; i++) b[n / 8 + i] = (uint8_t)(crc >> (16 - 8 * i));
}

static void tbcc_encode_bits(const uint8_t *in, int n, uint8_t *c)
{
	unsigned state = 0;
	for (int i = n - 6; i < n; i++) state = (state >> 1) | ((unsigned)in[i] << 5);
	for (int i = 0; i < n; i++) {
		unsigned reg = ((unsigned)in[i] << 6) | state;
		c[3 * i + 0] = (uint8_t)__builtin_parity(reg & 0133U);
		c[3 * i + 1] = (uint8_t)__builtin_parity(reg & 0171U);
		c[3 * i + 2] = (uint8_t)__builtin_parity(reg & 0165U);
		state = (state >> 1) | ((unsigned)in[i] << 5);
	}
}

static void dci_rate_match(const uint8_t *coded, int d, uint8_t *out, int E)
{
	static const uint8_t perm[32] = {1, 17, 9, 25, 5, 21, 13, 29, 3, 19, 11, 27, 7, 23, 15, 31,
					 0, 16, 8, 24, 4, 20, 12, 28, 2, 18, 10, 26, 6, 22, 14, 30};
	int rows = (d + 31) / 32, dummies = rows * 32 - d, n = 0;
	uint8_t map[3 * 80];
	for (int s = 0; s < 3; s++)
		for (int c = 0; c < 32; c++)
			for (int r = 0; r < rows; r++) {
				int bit = r * 32 + perm[c] - dummies;
				if (bit >= 0) map[n++] = (uint8_t)(3 * bit + s);
			}
	for (int i = 0; i < E; i++) out[i] = coded[map[i % (3 * d)]];
}

static void turbo_encode_tb(const uint8_t *in, int K, uint8_t *out)
{
	int index = srsran_cbsegm_cbindex((uint32_t)K), F1 = (int)f1_list[index], F2 = (int)f2_list[index];
	int pi = 0, step = (F1 + F2) % K, k = 0;
	uint8_t r1_0 = 0, r1_1 = 0, r1_2 = 0, r2_0 = 0, r2_1 = 0, r2_2 = 0;
	for (int i = 0; i < K; i++) {
		uint8_t bit = (uint8_t)bit_at(in, i);
		out[k++] = bit;
		uint8_t fb = bit ^ (r1_2 ^ r1_1);
		out[k++] = r1_2 ^ (r1_0 ^ fb);
		r1_2 = r1_1; r1_1 = r1_0; r1_0 = fb;
		bit = (uint8_t)bit_at(in, pi);
		pi = (pi + step) % K;
		step = (step + 2 * F2) % K;
		fb = bit ^ (r2_2 ^ r2_1);
		out[k++] = r2_2 ^ (r2_0 ^ fb);
		r2_2 = r2_1; r2_1 = r2_0; r2_0 = fb;
	}
	for (int j = 0; j < 3; j++) {
		uint8_t bit = r1_2 ^ r1_1, fb = bit ^ (r1_2 ^ r1_1);
		out[k++] = bit;
		out[k++] = r1_2 ^ (r1_0 ^ fb);
		r1_2 = r1_1; r1_1 = r1_0; r1_0 = fb;
	}
	for (int j = 0; j < 3; j++) {
		uint8_t bit = r2_2 ^ r2_1, fb = bit ^ (r2_2 ^ r2_1);
		out[k++] = bit;
		out[k++] = r2_2 ^ (r2_0 ^ fb);
		r2_2 = r2_1; r2_1 = r2_0; r2_0 = fb;
	}
}

static void scramble_bits(uint8_t *bits, int n, uint32_t c_init, uint32_t skip)
{
	srsran_sequence_state_t st;
	srsran_sequence_state_init(&st, c_init);
	srsran_sequence_state_advance(&st, skip);
	float c[64];
	for (int i = 0; i < n; i += 64) {
		int m = n - i < 64 ? n - i : 64;
		srsran_sequence_state_gen_f(&st, 1.0f, c, (uint32_t)m);
		for (int j = 0; j < m; j++) bits[i + j] ^= (uint8_t)(c[j] < 0.0f);
	}
}

static cplxf qpsk_mod(uint8_t b0, uint8_t b1)
{
	return CMPLXF(b0 ? -(float)M_SQRT1_2 : (float)M_SQRT1_2, b1 ? -(float)M_SQRT1_2 : (float)M_SQRT1_2);
}

static int riv_encode(int n, int rb_start, int len)
{
	return len - 1 <= n / 2 ? n * (len - 1) + rb_start : n * (n - len + 1) + (n - 1 - rb_start);
}

/* ---- Stub hooks for dl_rar.c (1024-pt FFT) and lte20 (2048-pt FFT) ---- */

/* 10 MHz (dl_rar.c) synthetic symbol injection: tag sample 0 of each symbol l = 0..13. */
enum { DL10_N = 16500 };
static uint32_t dl10_words[DL10_N];
static cplxf dl10_grid[14][601]; /* bin index: used_sc + (used_sc >= 300) */

static int dl10_sym_off(int l)
{
	int sl = l / 7, s = l % 7, p = 0;
	for (int i = 0; i <= s; i++) {
		p += (i == 0) ? 80 : 72;
		if (i < s) p += 1024;
	}
	return sl * 7680 + p;
}

static void dl10_tag_words(void)
{
	memset(dl10_words, 0, sizeof(dl10_words));
	for (int l = 0; l < 14; l++) {
		int s0 = dl10_sym_off(l);
		int base = (s0 * 25) / 24;
		uint32_t tag = (uint32_t)((l + 1) << 10);
		dl10_words[base] = tag;
		dl10_words[base + 1] = tag;
	}
}

void fft1024_rev_sc16(int16_t *data) { (void)data; }
void fft1024_tones(const int16_t *x, int16_t *out, int rows, const uint16_t rev5[32])
{
	(void)rev5;
	/* demod_samples scales i by 32 and rotates by exp(j * 2*pi*300*0/1024) = 1 at i=0. */
	int l = (int)lroundf((float)x[0] / 32.0f) - 1;
	if (l < 0 || l >= 14 || rows != 19) abort();
	for (int k = 0; k < 32 * rows; k++) {
		cplxf v = k < 601 ? dl10_grid[l][k] : CMPLXF(0.0f, 0.0f);
		out[2 * k] = (int16_t)lrintf(256.0f * crealf(v));
		out[2 * k + 1] = (int16_t)lrintf(256.0f * cimagf(v));
	}
}

/* 15/20 MHz (lte20) synthetic symbol injection: l20_resample + l20_fft_start directly populate l20.fft. */
static cplxf l20_grid[14][1200]; /* subcarrier 0..L20_NSC-1 */
static int l20_last_sym;

bool l20_resample(const struct esp_sdr_rx_span *span, int start, int l, int shift, int16_t *buf)
{
	(void)span; (void)start; (void)shift;
	if (l < 0 || l >= 14) return false;
	buf[0] = (int16_t)l;
	l20_last_sym = l;
	return true;
}

void l20_fft_start(int16_t *buf)
{
	int l = buf[0];
	memset(buf, 0, 2 * L20_NFFT * sizeof(int16_t));
	for (int sc = 0; sc < L20_NSC; sc++) {
		unsigned b = l20.bin[sc];
		buf[2 * b] = (int16_t)lrintf(4096.0f * crealf(l20_grid[l][sc]));
		buf[2 * b + 1] = (int16_t)lrintf(4096.0f * cimagf(l20_grid[l][sc]));
	}
}

void l20_job_start(void (*fn)(void *), void *arg) { fn(arg); }
void l20_job_wait(void) {}
int l20_shift(const struct esp_sdr_rx_span *span, int start) { (void)span; (void)start; return 0; }

void l20_stream_open(struct l20_stream *s, const struct esp_sdr_rx_span *span, int start, int shift,
		     const uint8_t *list, int count)
{
	*s = (struct l20_stream){.span = span, .start = start, .shift = shift, .list = list, .count = count};
}
const int16_t *l20_stream_next(struct l20_stream *s)
{
	if (s->next >= s->count) return NULL;
	int l = s->list[s->next++];
	l20.fft[1][0] = (int16_t)l;
	l20_fft_start(l20.fft[1]);
	return l20.fft[1];
}
void l20_stream_close(struct l20_stream *s) { (void)s; }
void esp_sdr_rx_span_copy(const struct esp_sdr_rx_span *span, size_t offset, size_t count, uint32_t *out)
{
	(void)span; (void)offset; (void)count; (void)out;
}
void l20_unpack_pie(uint32_t *words, int quads) { (void)words; (void)quads; }
const int16_t *l20_resamp_pie(const int16_t *x, int16_t *out, const int16_t *coef, const int32_t *step,
			      int groups, int down)
{
	(void)out; (void)coef; (void)step; (void)groups; (void)down;
	return x;
}

/* ---- 10 MHz (dl_rar.c) 1-port SIB1 test ---- */

static void test_10mhz_1port(int pci, int cfi, int phich_res, bool phich_ext, int rb_start, int nprb, int cce,
			     int agg, int rv, float noise_sigma)
{
	const int sf = 5, n_rb = 50, nsc = 600;
	const uint16_t rnti = 0xffffu;
	uint8_t sib1[32];
	make_sib1_msg(sib1, 260, 3, 2, 12345, 0x1234567u, 1, false, 0, 0);

	/* 1) Build REG tables (same as cell_scan) */
	esp_sdr_dl_set_pci(pci);
	esp_sdr_dl_set_cfo(0.0f);
	esp_sdr_dl_set_ports(1);
	CHECK(esp_sdr_cell_regs_build(pci, phich_res, phich_ext) == 0, "10MHz regs pci=%d", pci);

	struct lte_regs regs = {.cap = 400, .ports = 1};
	uint16_t phich_r[13][3], pdcch_r[3][400];
	regs.phich = phich_r;
	regs.pdcch[0] = pdcch_r[0]; regs.pdcch[1] = pdcch_r[1]; regs.pdcch[2] = pdcch_r[2];
	CHECK(lte_regs_make(pci, n_rb, phich_res, phich_ext, &regs) == 0, "10MHz lte_regs_make");

	cplxf tx[14][600];
	memset(tx, 0, sizeof(tx));

	/* 2) Port 0 CRS ONLY (symbols 0, 4, 7, 11) */
	static const int crs_l[4] = {0, 4, 7, 11};
	for (int c = 0; c < 4; c++) {
		int l = crs_l[c], ns = 2 * sf + (l >= 7), lp = l % 7;
		int v = (lp == 0) ? 0 : 3;
		int shift = (v + pci % 6) % 6;
		float seq[2 * (110 + 50)];
		srsran_sequence_state_t st;
		srsran_sequence_state_init(&st, 1024u * (7u * (ns + 1u) + lp + 1u) * (2u * pci + 1u) + 2u * pci + 1u);
		srsran_sequence_state_gen_f(&st, (float)M_SQRT1_2, seq, 2 * (110 + 50));
		for (int m = 0; m < 100; m++) {
			int mp = m + 110 - 50;
			tx[l][6 * m + shift] = CMPLXF(seq[2 * mp], seq[2 * mp + 1]);
		}
	}

	/* 3) 1-port PCFICH in symbol 0 (skips BOTH port 0 and port 1 CRS positions per 36.211 6.2.4) */
	{
		static const uint32_t code[3] = {0x6DB6DB6Du, 0xB6DB6DB6u, 0xDB6DB6DBu};
		uint8_t bits[32];
		for (int i = 0; i < 32; i++) bits[i] = (uint8_t)((code[cfi - 1] >> (31 - i)) & 1u);
		scramble_bits(bits, 32, (uint32_t)(sf + 1) * (2u * pci + 1u) * 512u + (uint32_t)pci, 0);
		int bi = 0;
		for (int r = 0; r < 4; r++) {
			int k0 = regs.pcfich[r];
			for (int j = 0; j < 6; j++) {
				int k = k0 + j;
				if (k % 3 == pci % 3) continue;
				tx[0][k] = qpsk_mod(bits[bi], bits[bi + 1]);
				bi += 2;
			}
		}
	}

	/* 4) 1-port PDCCH DCI 1A for SI-RNTI (27 bits + 16 CRC = 43 bits), TBS = 256 (i_tbs = 8, N_PRB_1A = 2) */
	CHECK((cce + agg) * 9 <= regs.nregs[cfi - 1], "10MHz test CCE out of range: cce=%d agg=%d ncce=%d",
	      cce, agg, regs.nregs[cfi - 1] / 9);
	{
		uint8_t dci[43] = {0};
		dci[0] = 1; /* format 1A */
		dci[1] = 0; /* localized */
		int riv = riv_encode(n_rb, rb_start, nprb);
		for (int i = 0; i < 11; i++) dci[2 + i] = (uint8_t)((riv >> (10 - i)) & 1);
		int mcs = 8; /* I_TBS = 8, col 2 => TBS = 256 bits */
		for (int i = 0; i < 5; i++) dci[13 + i] = (uint8_t)((mcs >> (4 - i)) & 1);
		dci[22] = (uint8_t)((rv >> 1) & 1);
		dci[23] = (uint8_t)(rv & 1);
		dci[25] = 0; /* N_PRB_1A = 2 */
		unsigned c = crc16(dci, 27) ^ rnti;
		for (int i = 0; i < 16; i++) dci[27 + i] = (uint8_t)((c >> (15 - i)) & 1u);

		uint8_t coded[3 * 43], rm[8 * 72];
		tbcc_encode_bits(dci, 43, coded);
		int E = agg * 72;
		dci_rate_match(coded, 43, rm, E);
		scramble_bits(rm, E, (uint32_t)sf * 512u + (uint32_t)pci, (uint32_t)(cce * 72));

		int bi = 0;
		for (int r = 0; r < agg * 9; r++) {
			unsigned reg = regs.pdcch[cfi - 1][cce * 9 + r];
			int sym = (int)(reg / (unsigned)nsc), k0 = (int)(reg % (unsigned)nsc);
			if (sym == 0) {
				for (int j = 0; j < 6; j++) {
					if ((k0 + j) % 3 == pci % 3) continue;
					tx[sym][k0 + j] = qpsk_mod(rm[bi], rm[bi + 1]);
					bi += 2;
				}
			} else {
				for (int j = 0; j < 4; j++) {
					tx[sym][k0 + j] = qpsk_mod(rm[bi], rm[bi + 1]);
					bi += 2;
				}
			}
		}
	}

	/* 5) 1-port PDSCH SIB1: 10 data REs/PRB on CRS symbols 4, 7, 11 (ONLY port 0 CRS skipped!) */
	{
		const int tbs = 256, K = tbs + 24;
		uint8_t tb[35];
		memcpy(tb, sib1, 32);
		crc24a_attach(tb, tbs);

		/* Count exact E for 1-port PDSCH */
		int E = 0;
		for (int l = cfi; l < 14; l++) {
			bool has_c = (l == 0 || l == 4 || l == 7 || l == 11);
			int crs_off = (l == 4 || l == 11) ? (pci + 3) % 6 : pci % 6;
			bool central = (l == 5 || l == 6);
			for (int k = rb_start * 12; k < (rb_start + nprb) * 12; k++) {
				if (central && k >= 22 * 12 && k < 28 * 12) continue;
				if (has_c && (k % 6) == crs_off) continue;
				E += 2;
			}
		}

		uint8_t tc[3 * (280 + 4)], rm[20000], wbuf[3 * 320];
		turbo_encode_tb(tb, K, tc);
		CHECK(srsran_rm_turbo_tx(wbuf, (uint32_t)sizeof(wbuf), tc, (uint32_t)(3 * K + 12), rm, (uint32_t)E, 0) == 0 &&
		      (rv == 0 || srsran_rm_turbo_tx(wbuf, (uint32_t)sizeof(wbuf), tc, (uint32_t)(3 * K + 12), rm, (uint32_t)E,
						     (uint32_t)rv) == 0),
		      "10MHz rm_turbo_tx");
		scramble_bits(rm, E, ((uint32_t)rnti << 14) + ((uint32_t)sf << 9) + (uint32_t)pci, 0);

		int bi = 0;
		for (int l = cfi; l < 14; l++) {
			bool has_c = (l == 0 || l == 4 || l == 7 || l == 11);
			int crs_off = (l == 4 || l == 11) ? (pci + 3) % 6 : pci % 6;
			bool central = (l == 5 || l == 6);
			for (int k = rb_start * 12; k < (rb_start + nprb) * 12; k++) {
				if (central && k >= 22 * 12 && k < 28 * 12) continue;
				if (has_c && (k % 6) == crs_off) continue;
				tx[l][k] = qpsk_mod(rm[bi], rm[bi + 1]);
				bi += 2;
			}
		}
		CHECK(bi == E, "10MHz bi == E");
	}

	/* 6) Apply complex fading channel + AWGN and feed into dl10_grid */
	cplxf h0 = CMPLXF(0.72f, -0.51f);
	memset(dl10_grid, 0, sizeof(dl10_grid));
	for (int l = 0; l < 14; l++) {
		for (int k = 0; k < nsc; k++) {
			cplxf phase = cexpf(CMPLXF(0.0f, 0.002f * (float)(k - 300)));
			cplxf n = CMPLXF(noise_sigma * gauss(), noise_sigma * gauss());
			dl10_grid[l][k + (k >= 300)] = h0 * phase * tx[l][k] + n;
		}
	}

	uint8_t out[64] = {0};
	int len = esp_sdr_si_from_capture(dl10_words, DL10_N, 0, sf, out, sizeof(out));
	struct sib1_info si = {0};
	CHECK(len == 32, "10MHz 1-port pci=%d cfi=%d agg=%d rv=%d: len=%d (want 32)", pci, cfi, agg, rv, len);
	CHECK(len == 32 && memcmp(out, sib1, 32) == 0, "10MHz 1-port payload mismatch pci=%d", pci);
	CHECK(len == 32 && sib1_cell(out, len, &si) == 0 && si.plmn[0].mcc == 260 && si.plmn[0].mnc == 3 &&
	      si.tac == 12345 && si.cell_id == 0x1234567u && si.band == 1,
	      "10MHz 1-port sib1_cell parse failed pci=%d", pci);
}

/* ---- 15 / 20 MHz (lte20) 1-port SIB1 test ---- */

static void test_lte20_1port(int n_rb, int pci, int cfi, int phich_res, bool phich_ext, int rb_start, int nprb,
			     int cce, int agg, int rv, bool tdd, int phich_m, float noise_sigma)
{
	const int sf = 5, nsc = 12 * n_rb;
	const uint16_t rnti = 0xffffu;
	uint8_t sib1[32];
	make_sib1_msg(sib1, 260, 2, 2, 58145, 0x0548848u, tdd ? 38 : 7, tdd, 2, 7);

	CHECK(lte20_cell_set(pci, 1, phich_res, phich_ext, n_rb) == 0, "lte20_cell_set n_rb=%d pci=%d", n_rb, pci);
	if (tdd) CHECK(lte20_cell_set_tdd(true, phich_m) == 0, "lte20_cell_set_tdd");
	l20_cfo_hz = 0.0f;

	cplxf tx[14][1200];
	memset(tx, 0, sizeof(tx));

	/* 1) Port 0 CRS ONLY (symbols 0, 4, 7, 11) */
	static const int crs_l[4] = {0, 4, 7, 11};
	for (int c = 0; c < 4; c++) {
		int l = crs_l[c], ns = 2 * sf + (l >= 7), lp = l % 7;
		int v = (lp == 0) ? 0 : 3;
		int shift = (v + pci % 6) % 6;
		int skip = 2 * (110 - n_rb);
		float seq[2 * (110 + 100)];
		srsran_sequence_state_t st;
		srsran_sequence_state_init(&st, 1024u * (7u * (ns + 1u) + lp + 1u) * (2u * pci + 1u) + 2u * pci + 1u);
		srsran_sequence_state_gen_f(&st, (float)M_SQRT1_2, seq, (uint32_t)(skip + 4 * n_rb));
		for (int m = 0; m < 2 * n_rb; m++) {
			tx[l][6 * m + shift] = CMPLXF(seq[skip + 2 * m], seq[skip + 2 * m + 1]);
		}
	}

	/* 2) 1-port PCFICH in symbol 0 */
	{
		static const uint32_t code[3] = {0x6DB6DB6Du, 0xB6DB6DB6u, 0xDB6DB6DBu};
		uint8_t bits[32];
		for (int i = 0; i < 32; i++) bits[i] = (uint8_t)((code[cfi - 1] >> (31 - i)) & 1u);
		scramble_bits(bits, 32, (uint32_t)(sf + 1) * (2u * pci + 1u) * 512u + (uint32_t)pci, 0);
		int bi = 0;
		for (int r = 0; r < 4; r++) {
			int k0 = l20_regs.pcfich[r];
			for (int j = 0; j < 6; j++) {
				int k = k0 + j;
				if (k % 3 == pci % 3) continue;
				tx[0][k] = qpsk_mod(bits[bi], bits[bi + 1]);
				bi += 2;
			}
		}
	}

	/* 3) 1-port PDCCH DCI 1A for SI-RNTI */
	{
		int riv_bits = n_rb > 90 ? 13 : 12;
		int dci_payload = 15 + riv_bits + (tdd ? 3 : 0);
		int d = dci_payload + 16;
		uint8_t dci[64] = {0};
		dci[0] = 1;
		dci[1] = 0;
		int riv = riv_encode(n_rb, rb_start, nprb);
		for (int i = 0; i < riv_bits; i++) dci[2 + i] = (uint8_t)((riv >> (riv_bits - 1 - i)) & 1);
		int mcs = 8; /* col 2 => TBS 256 */
		for (int i = 0; i < 5; i++) dci[2 + riv_bits + i] = (uint8_t)((mcs >> (4 - i)) & 1);
		int r_off = riv_bits + (tdd ? 1 : 0);
		dci[11 + r_off] = (uint8_t)((rv >> 1) & 1);
		dci[12 + r_off] = (uint8_t)(rv & 1);
		dci[14 + r_off] = 0; /* col 2 */
		unsigned c = crc16(dci, dci_payload) ^ rnti;
		for (int i = 0; i < 16; i++) dci[dci_payload + i] = (uint8_t)((c >> (15 - i)) & 1u);

		uint8_t coded[3 * 64], rm[8 * 72];
		tbcc_encode_bits(dci, d, coded);
		int E = agg * 72;
		dci_rate_match(coded, d, rm, E);
		scramble_bits(rm, E, (uint32_t)sf * 512u + (uint32_t)pci, (uint32_t)(cce * 72));

		int bi = 0;
		for (int r = 0; r < agg * 9; r++) {
			unsigned reg = l20_regs.pdcch[cfi - 1][cce * 9 + r];
			int sym = (int)(reg / (unsigned)nsc), k0 = (int)(reg % (unsigned)nsc);
			if (sym == 0) {
				for (int j = 0; j < 6; j++) {
					if ((k0 + j) % 3 == pci % 3) continue;
					tx[sym][k0 + j] = qpsk_mod(rm[bi], rm[bi + 1]);
					bi += 2;
				}
			} else {
				for (int j = 0; j < 4; j++) {
					tx[sym][k0 + j] = qpsk_mod(rm[bi], rm[bi + 1]);
					bi += 2;
				}
			}
		}
	}

	/* 4) 1-port PDSCH SIB1 (including half-PRB center masking on 75 PRB and TDD symbol 13 SSS!) */
	{
		const int tbs = 256, K = tbs + 24;
		uint8_t tb[35];
		memcpy(tb, sib1, 32);
		crc24a_attach(tb, tbs);

		int E = 0;
		for (int l = cfi; l < 14; l++) {
			bool has_c = (l == 0 || l == 4 || l == 7 || l == 11);
			int vshift6 = ((l % 7 == 4 ? 3 : 0) + pci % 6) % 6;
			bool central = tdd ? (l == 13) : (l == 5 || l == 6);
			for (int p = rb_start; p < rb_start + nprb; p++) {
				unsigned mask = lte20_pdsch_re_mask_1p(nsc, p, central, has_c, vshift6);
				E += 2 * __builtin_popcount(mask);
			}
		}

		uint8_t tc[3 * (280 + 4)], rm[24000], wbuf[3 * 320];
		turbo_encode_tb(tb, K, tc);
		CHECK(srsran_rm_turbo_tx(wbuf, (uint32_t)sizeof(wbuf), tc, (uint32_t)(3 * K + 12), rm, (uint32_t)E, 0) == 0 &&
		      (rv == 0 || srsran_rm_turbo_tx(wbuf, (uint32_t)sizeof(wbuf), tc, (uint32_t)(3 * K + 12), rm, (uint32_t)E,
						     (uint32_t)rv) == 0),
		      "lte20 rm_turbo_tx");
		scramble_bits(rm, E, ((uint32_t)rnti << 14) + ((uint32_t)sf << 9) + (uint32_t)pci, 0);

		int bi = 0;
		for (int l = cfi; l < 14; l++) {
			bool has_c = (l == 0 || l == 4 || l == 7 || l == 11);
			int vshift6 = ((l % 7 == 4 ? 3 : 0) + pci % 6) % 6;
			bool central = tdd ? (l == 13) : (l == 5 || l == 6);
			for (int p = rb_start; p < rb_start + nprb; p++) {
				unsigned mask = lte20_pdsch_re_mask_1p(nsc, p, central, has_c, vshift6);
				for (int k = 0; k < 12; k++) {
					if (!(mask & (1u << k))) continue;
					tx[l][p * 12 + k] = qpsk_mod(rm[bi], rm[bi + 1]);
					bi += 2;
				}
			}
		}
		CHECK(bi == E, "lte20 bi == E");
	}

	/* 5) Apply rotated complex fading channel + AWGN */
	cplxf h0 = CMPLXF(-0.61f, 0.68f);
	for (int l = 0; l < 14; l++) {
		for (int k = 0; k < nsc; k++) {
			cplxf phase = cexpf(CMPLXF(0.0f, 0.0015f * (float)(k - nsc / 2)));
			cplxf n = CMPLXF(noise_sigma * gauss(), noise_sigma * gauss());
			l20_grid[l][k] = h0 * phase * tx[l][k] + n;
		}
	}

	struct esp_sdr_rx_span span = {.count = 50000};
	struct lte20_request req = {.rnti = rnti, .want = LTE20_WANT_DL};
	struct lte20_control ctrl = {0};
	int rc = lte20_control(&span, 0, (unsigned)sf, &req, &ctrl);
	CHECK(rc == 0 && ctrl.cfi == (uint8_t)cfi && ctrl.dl_found && ctrl.dl.rb_start == (uint8_t)rb_start &&
	      ctrl.dl.nprb == (uint8_t)nprb && ctrl.dl.tbs == 256,
	      "lte20 %d PRB 1-port control pci=%d cfi=%d tdd=%d: rc=%d cfi=%u dl=%d rb=%u+%u",
	      n_rb, pci, cfi, tdd, rc, ctrl.cfi, ctrl.dl_found, ctrl.dl.rb_start, ctrl.dl.nprb);
	if (rc == 0 && ctrl.dl_found) {
		uint8_t out[64] = {0};
		int len = lte20_pdsch(&span, 0, (unsigned)sf, &ctrl, &ctrl.dl, out, sizeof(out));
		struct sib1_info si = {0};
		CHECK(len == 32 && memcmp(out, sib1, 32) == 0,
		      "lte20 %d PRB 1-port PDSCH pci=%d tdd=%d: len=%d", n_rb, pci, tdd, len);
		CHECK(len == 32 && sib1_cell(out, len, &si) == 0 && si.plmn[0].mcc == 260 && si.plmn[0].mnc == 2 &&
		      si.tac == 58145 && si.cell_id == 0x0548848u && si.band == (tdd ? 38 : 7) &&
		      (!tdd || (si.tdd_config == 2 && si.tdd_ssp == 7)),
		      "lte20 %d PRB 1-port sib1_cell failed pci=%d tdd=%d", n_rb, pci, tdd);
	}
	if (tdd) (void)lte20_cell_set_tdd(false, 1);
}

int main(void)
{
	dl10_tag_words();
	CHECK(pusch_arena_init() == 0, "pusch_arena_init");

	/* 10 MHz 1-port: all 6 PCI mod 6 shifts, CFI 1/2/3, L4/L8, RV 0..3, crossing center 6 PRBs (22..27) */
	for (int p = 0; p < 6; p++) {
		int cfi = 1 + (p % 3);
		int agg = (cfi > 1 && (p % 2)) ? 8 : 4;
		int cce = (cfi > 1 && (p % 2)) ? 0 : (cfi == 1 ? 0 : 4);
		test_10mhz_1port(12 + p, cfi, p % 4, p == 5, 19 + p, 8, cce, agg, p % 4, 0.25f);
	}
	/* Edge allocations: PRB 0..5 and PRB 44..49 */
	test_10mhz_1port(369, 2, 2, false, 0, 6, 0, 4, 0, 0.25f);
	test_10mhz_1port(503, 3, 0, false, 44, 6, 8, 8, 2, 0.25f);
	/* CFI 1 with Ng=1/6 (10 CCEs) and L8 at CCE 0 */
	test_10mhz_1port(15, 1, 0, false, 20, 8, 0, 8, 3, 0.25f);

	/* 15 MHz (75 PRB) 1-port: FDD across center half-PRBs (PRB 34..40), plus TDD */
	test_lte20_1port(75, 17, 2, 1, false, 33, 9, 0, 4, 0, false, 1, 0.22f);
	test_lte20_1port(75, 369, 3, 2, false, 0, 8, 8, 8, 2, false, 1, 0.22f);
	test_lte20_1port(75, 102, 1, 0, false, 67, 8, 4, 4, 1, true, 0, 0.22f);

	/* 20 MHz (100 PRB) 1-port: FDD all PCI shifts + edge + center, plus TDD m_i = 0, 2 */
	for (int p = 0; p < 6; p++) {
		test_lte20_1port(100, 40 + p, 1 + (p % 3), p % 4, false, 45 + p, 10, (p % 2) * 4, (p % 2) ? 8 : 4,
				 p % 4, false, 1, 0.22f);
	}
	test_lte20_1port(100, 250, 2, 2, false, 0, 8, 0, 4, 0, true, 2, 0.22f);
	test_lte20_1port(100, 503, 3, 3, false, 92, 8, 8, 8, 3, false, 1, 0.22f);

	if (fails) {
		fprintf(stderr, "SIB1 1-PORT: FAIL (%d checks failed)\n", fails);
		return 1;
	}
	puts("SIB1 1-PORT: PASS (10/15/20 MHz, FDD & TDD, all PCI shifts)");
	return 0;
}
