/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host decode test calling the real lte20_pdsch() on turbo-encoded, rate-matched,
 * scrambled, SFBC-mapped subframes:
 *   1. 144-bit RAR on 3 PRB falls back cleanly to the full subframe (sym 13).
 *   2. >= 296-bit RAR (296, 328, 392 bits) decodes with exact-size cap (no overflow).
 *   3. Wide RAR exits early on slot 0 (never reading sym 8..13) on full capture,
 *      and also decodes on LTE20_RAR_CAPTURE.
 *   4. Corrupted early symbols fall back to full subframe when early CRC fails.
 *   5. Early try uses DAC bank 0 (64 KB) and leaves DAC bank 2 (symbols 11-13)
 *      completely untouched until the full-subframe decode on banks 2+1 (128 KB).
 *   6. LTE20_WANT_CSS does not collide with LTE20_WANT_SIB1_1C. */
#include <assert.h>
#include <complex.h>
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdr_os.h"
#include "srsran.h"
#include "turbo.h"
#include "lte20_grid.h"
#include "lte_phy_internal.h"
#include "lte20_priv.h"

/* Minimal l20 globals and host stand-ins for FFT/resampler stream. */
struct l20_mem l20;
#if CONFIG_LTE_PHY_ANY_CELL
static struct l20_control_state l20_cs_storage;
struct l20_control_state *l20_cs_mem = &l20_cs_storage;
int l20_nprb = LTE20_NPRB;
#else
struct l20_control_state l20_cs;
#endif
struct lte_regs l20_regs = {.ports = 2};
struct lte20_carrier lte20_carrier = {.dl_mhz = 2680, .ul_mhz = 2560, .pci = 1};

void *l20_alloc(size_t n)
{
	void *p = NULL;
	if (posix_memalign(&p, 16, n) != 0) return NULL;
	return p;
}
float l20_cfo_hz = 0.0f;
bool l20_tdd = false;

static int16_t sym_grid[14][2 * L20_NFFT];
static uint8_t sym_seen[14];
static int max_data_sym = -1;
static int stream_calls = 0;

#define DAC_BANK_WORDS 16384U /* 64 KB per DAC bank */
#define BANK0_SENTINEL 0x3CU
#define BANK2_SENTINEL 0x5AU

/* Separate arrays so ASan catches any early-try spill past 64 KB bank 0,
 * while banks 2 and 1 remain contiguous (128 KB) as on hardware. */
static uint32_t dac_bank0[DAC_BANK_WORDS];
static uint32_t dac_bank21[2U * DAC_BANK_WORDS];
static int bank0_calls = 0;
static int bank2_calls = 0;
static bool bank2_untouched_before_full = false;

static bool buf_all_byte(const void *p, size_t n, uint8_t val)
{
	const uint8_t *b = (const uint8_t *)p;

	for (size_t i = 0U; i < n; i++) {
		if (b[i] != val) return false;
	}
	return true;
}

static void reset_dac_banks(void)
{
	memset(dac_bank0, BANK0_SENTINEL, sizeof(dac_bank0));
	memset(dac_bank21, BANK2_SENTINEL, sizeof(dac_bank21));
	bank0_calls = 0;
	bank2_calls = 0;
	bank2_untouched_before_full = false;
}

uint32_t *esp_sdr_tx_loop_buf(int bank, size_t *words)
{
	if (bank == 0) {
		bank0_calls++;
		if (words != NULL) *words = DAC_BANK_WORDS;
		return dac_bank0;
	}
	if (bank == 2) {
		if (bank2_calls == 0) {
			bank2_untouched_before_full =
				buf_all_byte(dac_bank21, sizeof(dac_bank21), BANK2_SENTINEL);
			assert(bank2_untouched_before_full);
		}
		bank2_calls++;
		if (words != NULL) *words = DAC_BANK_WORDS;
		return dac_bank21;
	}
	if (bank == 1) {
		if (words != NULL) *words = DAC_BANK_WORDS;
		return dac_bank21 + DAC_BANK_WORDS;
	}
	if (words != NULL) *words = 0U;
	return NULL;
}

static void init_l20_host(void)
{
	if (l20.bin != NULL) return;
	l20.fft[0] = calloc(2U * L20_NFFT, sizeof(int16_t));
	l20.soft = calloc(L20_PDCCH_BITS, sizeof(int8_t));
	l20.bin = calloc(L20_NSC_MAX, sizeof(uint16_t));
	assert(l20.fft[0] && l20.soft && l20.bin);
	for (int k = 0; k < L20_NSC_MAX; k++) l20.bin[k] = (uint16_t)k;
}

static bool test_has_crs(int l)
{
	return l == 0 || l == 4 || l == 7 || l == 11;
}

static bool test_reserved(unsigned sf, int l)
{
	return (sf == 0U || sf == 5U) && ((l >= 5 && l <= 6) || (sf == 0U && l >= 7 && l <= 10));
}

void l20_stream_open(struct l20_stream *s, const struct esp_sdr_rx_span *span, int start, int shift,
		     const uint8_t *list, int count)
{
	*s = (struct l20_stream){.span = span, .start = start, .shift = shift, .list = list, .count = count};
	memset(sym_seen, 0, sizeof(sym_seen));
	max_data_sym = -1;
	stream_calls = 0;
}

const int16_t *l20_stream_next(struct l20_stream *s)
{
	if (s->next >= s->count) return NULL;
	const uint8_t l = s->list[s->next];
	if ((uint32_t)(s->start + l20_symbol_end((int)l)) > s->span->count) return NULL;
	s->next++;
	stream_calls++;
	if (stream_calls > (s->span->count < LTE20_SF_CAPTURE ? 2 : 3)) {
		if ((int)l > max_data_sym) max_data_sym = (int)l;
	}
	if (l >= 8U) {
		/* Symbols 11-13 sit in DAC bank 2 on the chip; early tries must not touch bank 2. */
		assert(bank2_calls == 0);
		assert(buf_all_byte(dac_bank21, sizeof(dac_bank21), BANK2_SENTINEL));
	}
	sym_seen[l] = 1U;
	return sym_grid[l];
}

void l20_stream_close(struct l20_stream *s)
{
	(void)s;
}

void l20_crs(const int16_t *buf, unsigned ns, unsigned l, unsigned port, cf *h, int *first)
{
	const int skip = 2 * (110 - L20_NPRB);
	const unsigned v = (port == 0U) == (l == 0U) ? 0U : 3U;
	const int k0 = (int)((v + L20_VSHIFT) % 6U);
	float seq[2 * 110 + 2 * LTE20_NPRB];
	srsran_sequence_state_t state;

	srsran_sequence_state_init(&state, 1024U * (7U * (ns + 1U) + l + 1U) * (2U * LTE20_PCI + 1U) +
						   2U * LTE20_PCI + 1U);
	srsran_sequence_state_gen_f(&state, 1.0f, seq, skip + 2 * L20_NCRS);
	for (int m = 0; m < L20_NCRS; m++) {
		const int16_t *p = buf + 2 * l20.bin[6 * m + k0];
		const cf y = (float)p[0] + (float)p[1] * I;
		const float a = seq[skip + 2 * m], b = seq[skip + 2 * m + 1];

		h[m] = (crealf(y) * a + cimagf(y) * b) + (cimagf(y) * a - crealf(y) * b) * I;
	}
	*first = k0;
}

static void put_crs(int l, unsigned ns, unsigned port, cf h)
{
	const int skip = 2 * (110 - L20_NPRB);
	const unsigned v = (port == 0U) == (l == 0U) ? 0U : 3U;
	const int k0 = (int)((v + L20_VSHIFT) % 6U);
	float seq[2 * 110 + 2 * LTE20_NPRB];
	srsran_sequence_state_t state;

	srsran_sequence_state_init(&state, 1024U * (7U * (ns + 1U) + (unsigned)(l % 7) + 1U) *
						   (2U * LTE20_PCI + 1U) + 2U * LTE20_PCI + 1U);
	srsran_sequence_state_gen_f(&state, 1.0f, seq, skip + 2 * L20_NCRS);
	for (int m = 0; m < L20_NCRS; m++) {
		const cf r = seq[skip + 2 * m] + seq[skip + 2 * m + 1] * I;
		const cf y = h * r;
		int16_t *p = sym_grid[l] + 2 * (6 * m + k0);

		p[0] = (int16_t)lrintf(crealf(y));
		p[1] = (int16_t)lrintf(cimagf(y));
	}
}

static void build_subframe(unsigned sf, int cfi, uint16_t rnti, int rb_start, int nprb,
			   const uint8_t *payload, uint16_t tbs, int corrupt_hi_sym)
{
	const int K = (int)tbs + 24;
	const int tb_bytes = (int)tbs / 8;
	const cf h0 = 1000.0f + 0.0f * I;
	const cf h1 = 800.0f + 200.0f * I;

	memset(sym_grid, 0, sizeof(sym_grid));
	for (int c = 0; c < 4; c++) {
		static const int crs_l[4] = {0, 4, 7, 11};
		const int l = crs_l[c];

		put_crs(l, 2U * sf + (unsigned)(l / 7), 0U, h0);
		put_crs(l, 2U * sf + (unsigned)(l / 7), 1U, h1);
	}
	l20_crs(sym_grid[0], 2U * sf, 0U, 0U, l20_cs.h0, &l20_cs.first0);
	l20_crs(sym_grid[0], 2U * sf, 0U, 1U, l20_cs.h1, &l20_cs.first1);
	l20_cs.valid = true;
	l20_cs.start = 0;
	l20_cs.sf = sf;
	l20_cs.shift = 0;

	/* Count coded bits E over the full subframe (matches lte20_pdsch). */
	int e_bits = 0;
	const int vs3 = L20_VSHIFT % 3;

	for (int l = cfi; l < 14; l++) {
		const bool crs = test_has_crs(l), res = test_reserved(sf, l);

		for (int p = rb_start; p < rb_start + nprb; p++) {
			e_bits += 2 * __builtin_popcount(lte20_pdsch_re_mask(L20_NSC, p, res, crs, vs3));
		}
	}

	uint8_t *tb_bits = calloc((size_t)K, 1U);
	uint8_t *tb_bytes_crc = calloc((size_t)(K / 8), 1U);
	uint8_t *cw = calloc((size_t)(3 * K + 12), 1U);
	uint8_t *rm = calloc((size_t)e_bits, 1U);
	uint8_t *wbuf = calloc((size_t)(3 * (K + 64)), 1U);
	srsran_crc_t crc24a;

	assert(tb_bits && tb_bytes_crc && cw && rm && wbuf);
	for (int i = 0; i < tb_bytes; i++) {
		for (int b = 0; b < 8; b++) tb_bits[8 * i + b] = (uint8_t)((payload[i] >> (7 - b)) & 1U);
	}
	assert(srsran_crc_init(&crc24a, 0x1864CFB, 24) == 0);
	(void)srsran_crc_attach(&crc24a, tb_bits, (int)tbs);
	for (int i = 0; i < K; i++) tb_bytes_crc[i / 8] |= (uint8_t)((tb_bits[i] & 1U) << (7 - (i % 8)));
	lte_turbo_encode(tb_bytes_crc, K, cw);
	free(tb_bytes_crc);
	assert(srsran_rm_turbo_tx(wbuf, (uint32_t)(3 * (K + 64)), cw, (uint32_t)(3 * K + 12),
				  rm, (uint32_t)e_bits, 0U) >= 0);

	/* Scramble with LTE PDSCH sequence. */
	srsran_sequence_state_t seq;
	srsran_sequence_state_init(&seq, ((uint32_t)rnti << 14) + (sf << 9) + LTE20_PCI);
	float *scr = calloc((size_t)e_bits, sizeof(float));
	assert(scr);
	srsran_sequence_state_gen_f(&seq, 1.0f, scr, (uint32_t)e_bits);
	for (int i = 0; i < e_bits; i++) rm[i] ^= (scr[i] < 0.0f ? 1U : 0U);

	/* QPSK + 2-port SFBC encode (inverse of l20_sfbc:
	 * ra = h0*s0 - h1*conj(s1), rb = h0*s1 + h1*conj(s0)). */
	int bi = 0;
	for (int l = cfi; l < 14; l++) {
		const bool crs = test_has_crs(l), res = test_reserved(sf, l);

		for (int p = rb_start; p < rb_start + nprb; p++) {
			const unsigned mask = lte20_pdsch_re_mask(L20_NSC, p, res, crs, vs3);
			int a = -1;

			for (int k = 0; k < 12; k++) {
				if (!(mask & (1U << k))) continue;
				if (a < 0) {
					a = p * 12 + k;
					continue;
				}
				const int b = p * 12 + k;
				const float q0 = rm[bi] ? -1.0f : 1.0f;
				const float q1 = rm[bi + 1] ? -1.0f : 1.0f;
				const float q2 = rm[bi + 2] ? -1.0f : 1.0f;
				const float q3 = rm[bi + 3] ? -1.0f : 1.0f;
				bi += 4;
				if (l <= corrupt_hi_sym) {
					a = -1;
					continue;
				}
				const cf s0 = q0 + q1 * I, s1 = q2 + q3 * I;
				const cf ra = h0 * s0 - h1 * conjf(s1);
				const cf rb = h0 * s1 + h1 * conjf(s0);
				int16_t *pa = sym_grid[l] + 2 * a;
				int16_t *pb = sym_grid[l] + 2 * b;

				pa[0] = (int16_t)lrintf(crealf(ra));
				pa[1] = (int16_t)lrintf(cimagf(ra));
				pb[0] = (int16_t)lrintf(crealf(rb));
				pb[1] = (int16_t)lrintf(cimagf(rb));
				a = -1;
			}
		}
	}
	assert(bi == e_bits);
	free(tb_bits);
	free(cw);
	free(rm);
	free(wbuf);
	free(scr);
}

static void fill_payload(uint8_t *buf, size_t n, uint32_t seed)
{
	uint32_t x = seed;

	for (size_t i = 0U; i < n; i++) {
		x = x * 1664525U + 1013904223U;
		buf[i] = (uint8_t)(x >> 24U);
	}
}

static struct lte20_dl_grant make_grant(uint16_t rnti, int rb_start, int nprb, uint16_t tbs)
{
	struct lte20_dl_grant g = {0};

	g.rnti = rnti;
	g.rb_start = (uint8_t)rb_start;
	g.nprb = (uint8_t)nprb;
	g.modulation = 2U;
	g.tbs = tbs;
	g.rv = 0U;
	for (int p = rb_start; p < rb_start + nprb; p++) g.prb[p / 32] |= 1U << (p % 32);
	return g;
}

static void verify_dac_banks(const char *name, bool expect_early_try, bool expect_full)
{
#if !CONFIG_LTE_PHY_ANY_CELL
	if (expect_early_try) {
		if (bank0_calls <= 0 || buf_all_byte(dac_bank0, sizeof(dac_bank0), BANK0_SENTINEL)) {
			fprintf(stderr, "FAIL %s: expected early try on DAC bank 0 (calls=%d)\n",
				name, bank0_calls);
			abort();
		}
	} else {
		assert(bank0_calls == 0);
		assert(buf_all_byte(dac_bank0, sizeof(dac_bank0), BANK0_SENTINEL));
	}
	if (expect_full) {
		assert(bank2_calls == 1);
		assert(bank2_untouched_before_full);
		assert(!buf_all_byte(dac_bank21, sizeof(dac_bank21), BANK2_SENTINEL));
	} else {
		assert(bank2_calls == 0);
		assert(buf_all_byte(dac_bank21, sizeof(dac_bank21), BANK2_SENTINEL));
	}
#else
	(void)name;
	(void)expect_early_try;
	(void)expect_full;
#endif
}

static void run_case(const char *name, uint16_t rnti, int rb_start, int nprb, uint16_t tbs,
		     uint32_t cap_samples, int corrupt_hi_sym, int exp_ret, bool expect_early_try,
		     bool expect_early, bool expect_full)
{
	const unsigned sf = 1U;
	const int cfi = 2;
	const size_t nbytes = (size_t)tbs / 8U;
	uint8_t *payload = malloc(nbytes);
	uint8_t *out = malloc(nbytes); /* exact size: ASan catches 1-byte overflow */
	struct esp_sdr_rx_span span = {.count = cap_samples};
	struct lte20_control ctl = {.cfi = (uint8_t)cfi, .snr_db = 20.0f};
	struct lte20_dl_grant g = make_grant(rnti, rb_start, nprb, tbs);

	assert(payload && out);
	fill_payload(payload, nbytes, (uint32_t)(tbs * 31U + (uint16_t)nprb + (uint16_t)corrupt_hi_sym));
	memset(out, 0xA5, nbytes);
	build_subframe(sf, cfi, rnti, rb_start, nprb, payload, tbs, corrupt_hi_sym);
	reset_dac_banks();

	const int ret = lte20_pdsch(&span, 0, sf, &ctl, &g, out, nbytes);
	if (ret != exp_ret) {
		fprintf(stderr, "FAIL %s: got %d expected %d (max_sym=%d)\n", name, ret, exp_ret, max_data_sym);
		abort();
	}
	if (exp_ret > 0) assert(memcmp(out, payload, nbytes) == 0);
	if (expect_early && max_data_sym > 7) {
		fprintf(stderr, "FAIL %s: expected early exit <= 7, read sym %d\n", name, max_data_sym);
		abort();
	}
	if (expect_full && max_data_sym < 13) {
		fprintf(stderr, "FAIL %s: expected full subframe fallback (13), stopped at %d\n", name, max_data_sym);
		abort();
	}
	verify_dac_banks(name, expect_early_try, expect_full);
	/* Undersized output buffer must return -ENOSPC without overflowing. */
	if (nbytes > 1U) {
		uint8_t *small = malloc(nbytes - 1U);
		assert(small);
		assert(lte20_pdsch(&span, 0, sf, &ctl, &g, small, nbytes - 1U) == -ENOSPC);
		free(small);
	}
	printf("PASS %s (tbs=%u nprb=%d ret=%d max_sym=%d bank0=%d bank2=%d)\n",
	       name, tbs, nprb, ret, max_data_sym, bank0_calls, bank2_calls);
	free(payload);
	free(out);
}

int main(void)
{
	/* Verify flag separation against upstream LTE20_WANT_SIB1_1C. */
	assert((LTE20_WANT_CSS & LTE20_WANT_SIB1_1C) == 0U);
	assert((LTE20_WANT_CSS & (LTE20_WANT_DL | LTE20_WANT_UL | LTE20_WANT_PHICH | LTE20_WANT_FAST)) == 0U);

	init_l20_host();
	/* 1. 144-bit RAR on 3 PRB: slot 0 lacks enough coded bits (360 < 516).
	 *    Full capture MUST fall back to symbol 13 on banks 2+1 (with bank 2 untouched until then);
	 *    truncated capture returns -EBADMSG. */
	run_case("rar_144b_3prb_full_fallback", 2U, 10, 3, 144U, LTE20_SF_CAPTURE, -1, 18, false, false, true);
	run_case("rar_144b_3prb_half_ebadmsg", 2U, 10, 3, 144U, LTE20_RAR_CAPTURE, -1, -EBADMSG, false, false, false);

	/* 2. >= 296-bit RARs (old early[36]/early5[36] overflowed at K/8 = 40 > 36), early try on DAC bank 0. */
	run_case("rar_296b_12prb_full_early", 2U, 4, 12, 296U, LTE20_SF_CAPTURE, -1, 37, true, true, false);
	run_case("rar_296b_12prb_half_early", 2U, 4, 12, 296U, LTE20_RAR_CAPTURE, -1, 37, true, true, false);
	run_case("rar_328b_20prb_full_early", 2U, 4, 20, 328U, LTE20_SF_CAPTURE, -1, 41, true, true, false);
	run_case("rar_328b_20prb_half_early", 2U, 4, 20, 328U, LTE20_RAR_CAPTURE, -1, 41, true, true, false);
	run_case("rar_392b_20prb_full_early", 2U, 4, 20, 392U, LTE20_SF_CAPTURE, -1, 49, true, true, false);

	/* 3. Early CRC fails when symbols 2..7 are erased -> early try uses bank 0, leaves bank 2
	 *    untouched while symbols 8..13 are read, then falls back to full subframe on banks 2+1. */
	run_case("rar_296b_12prb_slot0_miss_fallback", 2U, 4, 12, 296U, LTE20_SF_CAPTURE, 7, 37, true, false, true);

	puts("ALL rar_early_test CASES PASS");
	return 0;
}
