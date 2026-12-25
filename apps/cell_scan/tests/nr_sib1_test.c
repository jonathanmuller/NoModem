/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Comprehensive host verification suite for NoModem-5G-SIB1:
 *  1. Independent CRC golden vectors (CRC24C, CRC16, CRC24A)
 *  2. 3GPP TS 38.211/213/214 tables & timing calculations
 *  3. Iterative Polar SCL-8 codec (repetition, puncturing, shortening, AWGN)
 *  4. 5G NR LDPC BG2 encoder (all 8 lifting sets parity check) + layered NMS decoder (RV0/RV2)
 *  5. ASN.1 UPER SIB1 parser (independent Python-generated bitstreams)
 *  6. Full RF-to-SIB1 end-to-end: 16 MS/s (15 kHz, 24 PRB) & 40 MS/s (30 kHz, 48 PRB, multi-seg)
 *  7. Delta #27 fault-injection proofs (wrong RNTI, corrupted DCI/TB, wrong PCI, truncated UPER) */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nr_ldpc.h"
#include "nr_pdcch_pdsch.h"
#include "nr_polar.h"
#include "nr_sib1.h"
#include "nr_tables.h"

static const float T_PI = 3.14159265358979323846f;
static const float INV_SQRT2 = 0.70710678118654752440f;

static uint32_t g_rng = 0xC0DEC0DEu;

static uint32_t rng_u32(void)
{
	uint32_t x = g_rng;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	g_rng = x;
	return x;
}

static float rng_uniform(void)
{
	return (float)(rng_u32() >> 8) / (float)(1u << 24);
}

static float rng_gauss(void)
{
	float u1 = rng_uniform();
	float u2 = rng_uniform();
	if (u1 < 1e-7f) u1 = 1e-7f;
	return sqrtf(-2.0f * logf(u1)) * cosf(2.0f * T_PI * u2);
}

static uint32_t pack_rx_word(int i_val, int q_val)
{
	if (i_val > 511) i_val = 511;
	if (i_val < -512) i_val = -512;
	if (q_val > 511) q_val = 511;
	if (q_val < -512) q_val = -512;
	return (((uint32_t)i_val & 0x3FFu) << 10) | ((uint32_t)q_val & 0x3FFu);
}

static uint32_t dmrs_c_init_ref(int slot_idx, int sym, int pci)
{
	const uint64_t t = (uint64_t)(14 * slot_idx + sym + 1) * (uint64_t)(2 * pci + 1);
	return (uint32_t)(((t << 17) + (uint64_t)(2 * pci)) & 0x7FFFFFFFu);
}

static void test_crc_golden(void)
{
	static const uint8_t msg[37] = {
		1,0,1,1,0,0,1,0,1,1,1,0,0,0,1,0,1,0,1,1,0,1,0,0,1,1,0,1,0,1,1,0,0,1,0,1,1
	};
	const uint32_t c24c = nr_polar_crc24c_pdcch(msg, 37);
	const uint16_t c16 = nr_crc16(msg, 37);
	const uint32_t c24a = nr_crc24a(msg, 37);
	assert(c24c == 0x4a0befu);
	assert(c16 == 0x80bfu);
	assert(c24a == 0x193091u);
	printf("[PASS] Test 1: Independent CRC golden vectors (24C=0x%06x, 16=0x%04x, 24A=0x%06x)\n",
	       c24c, c16, c24a);
}

static void test_tables_and_timing(void)
{
	nr_coreset0_cfg_t c0;
	nr_ss0_occasion_t occ;
	assert(nr_coreset0_lookup(15, 15, 0, &c0) == 0 && c0.n_rb == 24 && c0.n_sym == 2 && c0.offset_rb == 0);
	assert(nr_coreset0_lookup(15, 30, 8, &c0) == 0 && c0.n_rb == 48 && c0.n_sym == 1 && c0.offset_rb == 18);
	assert(nr_coreset0_lookup(30, 30, 10, &c0) == 0 && c0.n_rb == 48 && c0.n_sym == 1 && c0.offset_rb == 12);

	/* k_SSB is ALWAYS 15 kHz in FR1! */
	assert(nr_coreset0_lookup(30, 30, 10, &c0) == 0);
	/* f_ssb_rb0 = 2500000 - 3600 = 2496400; f_crb = 2496400 - 15*4 = 2496340;
	 * f_c0_rb0 = 2496340 - 12*12*30 = 2492020; center = 2492020 + (48*12*30)/2 = 2500660 */
	assert(nr_coreset0_center_khz(2500000, 30, 30, 4, &c0) == 2500660);

	assert(nr_ss0_occasion(0, 0, 15, 2, &occ) == 0 && occ.sfn_mod2 == 0 && occ.slot_n0 == 0 && occ.first_sym == 0);
	assert(nr_ss0_occasion(4, 2, 30, 2, &occ) == 0 && occ.sfn_mod2 == 0 && occ.slot_n0 == 12);
	assert(nr_ss0_occasion(1, 3, 15, 2, &occ) == 0 && occ.slot_n0 == 1 && occ.first_sym == 2);

	nr_tdra_t tdra;
	assert(nr_tdra_lookup(0, 2, &tdra) == 0 && tdra.start_sym == 2 && tdra.len_sym == 12);
	assert(nr_tdra_lookup(0, 3, &tdra) == 0 && tdra.start_sym == 3 && tdra.len_sym == 11);

	uint8_t dsyms[4];
	int n_d = 0;
	assert(nr_pdsch_dmrs_syms(2, 12, 2, dsyms, &n_d) == 0 && n_d == 3 &&
	       dsyms[0] == 2 && dsyms[1] == 7 && dsyms[2] == 11);
	assert(nr_pdsch_dmrs_syms(2, 10, 2, dsyms, &n_d) == 0 && n_d == 3 &&
	       dsyms[0] == 2 && dsyms[1] == 6 && dsyms[2] == 9);

	int qm = 0, r1024 = 0;
	assert(nr_mcs_qpsk_lookup(0, &qm, &r1024) == 0 && qm == 2 && r1024 == 120);
	const int tbs = nr_calc_tbs(24, 12, 3 * 2 * 6, 2, 120);
	assert(tbs > 200 && tbs < 800);

	const double dt = nr_slot_delta_us(0, 2, 1, 0, 1, 15);
	assert(dt > 840.0 && dt < 860.0);
	printf("[PASS] Test 2: Tables & timing (c0_center=2500660 kHz, tbs=%d, dt=%.2f us)\n", tbs, dt);
}

static void test_polar_scl8(void)
{
	static nr_polar_work_t pw;
	const int a_cases[] = {37, 39, 41};
	const int e_cases[] = {432, 864, 1728, 216, 324};
	uint8_t tx[NR_POLAR_A_MAX], rx[NR_POLAR_A_MAX], enc[1728];
	float llr[1728];

	int tested = 0;
	for (size_t ai = 0; ai < 3; ai++) {
		for (size_t ei = 0; ei < 5; ei++) {
			const int a = a_cases[ai];
			const int e = e_cases[ei];
			const float snr_db = (e >= 432) ? 3.0f : 6.0f;
			const float sigma = powf(10.0f, -snr_db / 20.0f);
			for (int i = 0; i < a; i++) tx[i] = (uint8_t)(rng_u32() & 1u);
			assert(nr_polar_pdcch_encode(tx, a, e, NR_SI_RNTI, enc) == 0);
			for (int i = 0; i < e; i++) {
				const float x = enc[i] ? -1.0f : 1.0f;
				llr[i] = x + sigma * rng_gauss();
			}
			assert(nr_polar_pdcch_decode(llr, e, a, NR_SI_RNTI, &pw, rx) == 0);
			assert(memcmp(tx, rx, (size_t)a) == 0);
			tested++;
		}
	}
	printf("[PASS] Test 3: Polar SCL-8 codec (%d/%d cases passed across rep/punc/short + AWGN)\n",
	       tested, tested);
}

static void verify_bg2_cw_parity(const nr_ldpc_cfg_t *cfg, const uint8_t *in_u, const uint8_t *cb)
{
	uint8_t cw[NR_LDPC_BG2_N * NR_LDPC_MAX_ZC];
	const int z_c = cfg->z_c;
	memcpy(cw, in_u, (size_t)(2 * z_c));
	memcpy(cw + 2 * z_c, cb, (size_t)(NR_LDPC_BG2_N_SHORT * z_c));
	for (int r = 0; r < NR_LDPC_BG2_M; r++) {
		for (int z = 0; z < z_c; z++) {
			uint8_t syn = 0;
			for (int e = nr_ldpc_bg2_row_start[r]; e < nr_ldpc_bg2_row_start[r + 1]; e++) {
				const int col = nr_ldpc_bg2_edge_col[e];
				const int idx = (z + (nr_ldpc_bg2_shift[cfg->i_ls][e] % z_c)) % z_c;
				syn ^= cw[col * z_c + idx];
			}
			assert(syn == 0);
		}
	}
}

static void test_ldpc_bg2(void)
{
	static uint8_t arena[NR_LDPC_WORK_BYTES(NR_LDPC_MAX_ZC)];
	nr_ldpc_work_t lw;
	assert(nr_ldpc_work_init(&lw, arena, sizeof(arena)) == NR_LDPC_MAX_ZC);

	/* 1. Verify encoder satisfies ALL 42*Z_c parity equations across all 8 lifting sets (i_LS 0..7). */
	const int ls_reps[8] = {16, 12, 20, 14, 18, 22, 26, 30};
	uint8_t u[NR_LDPC_BG2_K * NR_LDPC_MAX_ZC];
	uint8_t cb[NR_LDPC_BG2_N_SHORT * NR_LDPC_MAX_ZC];
	for (int ils = 0; ils < 8; ils++) {
		nr_ldpc_cfg_t cfg = {.z_c = ls_reps[ils], .i_ls = ils, .k_full = 10 * ls_reps[ils]};
		for (int i = 0; i < cfg.k_full; i++) u[i] = (uint8_t)(rng_u32() & 1u);
		assert(nr_ldpc_bg2_encode(u, &cfg, cb) == 0);
		verify_bg2_cw_parity(&cfg, u, cb);
	}

	/* 2. Round-trip TB encode -> rate-match (RV 0 & RV 2) -> AWGN -> NMS decode. */
	const int tbs_list[4] = {256, 520, 1032, 2088};
	const int rvs[2] = {0, 2};
	uint8_t tb_bits[2088], out_bytes[300];
	static uint8_t enc_bits[16000];
	static int8_t g_llr[16000];
	printf("[INFO] Test 4 LDPC BG2 iterations:");
	for (int ti = 0; ti < 4; ti++) {
		const int tbs = tbs_list[ti];
		const int g_len = ((tbs * 5) + 1) & ~1; /* rate ~1/5, even for QPSK */
		for (int i = 0; i < tbs; i++) tb_bits[i] = (uint8_t)(rng_u32() & 1u);
		for (int ri = 0; ri < 2; ri++) {
			const int rv = rvs[ri];
			assert(nr_pdsch_tb_encode(tb_bits, tbs, rv, 2, g_len, enc_bits) == 0);
			const float sigma = powf(10.0f, -4.0f / 20.0f);
			for (int i = 0; i < g_len; i++) {
				const float x = (enc_bits[i] ? -1.0f : 1.0f) + sigma * rng_gauss();
				int32_t q = (int32_t)lroundf(x * 20.0f);
				if (q > 127) q = 127;
				if (q < -127) q = -127;
				g_llr[i] = (int8_t)q;
			}
			const int it = nr_pdsch_tb_decode(g_llr, g_len, tbs, rv, 2,
							  NR_LDPC_MAX_ITERS, &lw, out_bytes);
			assert(it >= 1);
			for (int i = 0; i < tbs; i++) {
				const uint8_t got = (uint8_t)((out_bytes[i >> 3] >> (7 - (i & 7))) & 1u);
				assert(got == tb_bits[i]);
			}
			printf(" TBS%d/RV%d=%d", tbs, rv, it);
		}
	}
	printf("\n[PASS] Test 4: LDPC BG2 (8/8 i_LS parity checks + 8/8 TBS/RV AWGN decodes)\n");
}

static void test_uper_sib1(void)
{
	static const uint8_t FIX1_3DIG_TAC[] = {0x60, 0x01, 0x0d, 0x70, 0x18, 0x4c, 0x42, 0x82, 0x02, 0x46, 0x8a, 0xc0, 0xe3, 0x45, 0x67, 0x89, 0xab, 0x00, 0x00};
	static const uint8_t FIX2_2DIG_MULTI[] = {0x40, 0x00, 0x08, 0x64, 0xc4, 0x01, 0x93, 0x10, 0x08, 0x00, 0x01, 0x08, 0x00, 0x48, 0xd1, 0x59, 0xc0, 0x00, 0x00};
	static const uint8_t FIX3_EXT_NOTAC[] = {0x60, 0x06, 0x14, 0x8a, 0x06, 0x04, 0xc0, 0xae, 0x41, 0xfd, 0xb9, 0x75, 0x30, 0xf0, 0x10, 0x1a, 0xb4, 0x13, 0x02, 0xb0, 0x85, 0x5e, 0x6f, 0x78, 0x88, 0x88, 0x88, 0x88, 0xc0, 0x00, 0x00};

	nr_sib1_info_t s1, s2, s3;
	assert(nr_sib1_parse(FIX1_3DIG_TAC, (int)sizeof(FIX1_3DIG_TAC), &s1) == 0);
	assert(s1.has_qrxlevmin && s1.q_rx_lev_min == -64);
	assert(s1.nplmn == 1 && s1.plmn[0].mcc == 310 && s1.plmn[0].mnc == 410 && s1.plmn[0].mnc_digits == 3);
	assert(s1.has_tac && s1.tac == 0x123456u && s1.cell_id == 0x1A2B3C4D5ULL && !s1.reserved);

	assert(nr_sib1_parse(FIX2_2DIG_MULTI, (int)sizeof(FIX2_2DIG_MULTI), &s2) == 0);
	assert(!s2.has_qrxlevmin && s2.nplmn == 2);
	assert(s2.plmn[0].mcc == 262 && s2.plmn[0].mnc == 1 && s2.plmn[0].mnc_digits == 2);
	assert(s2.plmn[1].mcc == 262 && s2.plmn[1].mnc == 2 && s2.plmn[1].mnc_digits == 2);
	assert(s2.has_tac && s2.tac == 0x000042u && s2.cell_id == 0x001234567ULL && s2.reserved);

	assert(nr_sib1_parse(FIX3_EXT_NOTAC, (int)sizeof(FIX3_EXT_NOTAC), &s3) == 0);
	assert(s3.has_qrxlevmin && s3.q_rx_lev_min == -60);
	assert(s3.nplmn == 2 && s3.plmn[0].mcc == 302 && s3.plmn[0].mnc == 720);
	assert(s3.plmn[1].mcc == 302 && s3.plmn[1].mnc == 610);
	assert(!s3.has_tac && s3.cell_id == 0xFEDCBA987ULL && !s3.reserved);

	printf("[PASS] Test 5: ASN.1 UPER SIB1 parser (3/3 Python-generated fixtures)\n");
}

static void synth_qpsk_grid_and_iq(const nr_slot_params_t *sp, const nr_dci_1_0_si_t *dci,
				   const uint8_t *sib1_bytes, int sib1_len,
				   float fs_hz, float snr_db, float lead_raw,
				   uint32_t *out_words, int total_words)
{
	const int mu = (sp->scs_common == 30) ? 1 : 0;
	const int n_fft = (sp->scs_common == 15) ? ((fs_hz > 25e6f) ? 2048 : 1024)
						 : ((fs_hz > 25e6f) ? 1024 : 512);
	const float fs_ofdm = (float)(n_fft * sp->scs_common) * 1000.0f;
	const int n_rb = (int)sp->c0.n_rb;
	const int n_sc = n_rb * 12;
	const int half = n_sc / 2;

	static float grid[14][48 * 12 * 2];
	memset(grid, 0, sizeof(grid));

	/* 1. Pack & Polar-encode DCI Format 1_0 (SI-RNTI) + map PDCCH + DMRS. */
	uint8_t dci_bits[NR_POLAR_A_MAX];
	uint8_t p_enc[16 * 108];
	uint16_t regs[96];
	const int a_len = nr_dci_1_0_si_pack(dci, n_rb, dci_bits);
	const int e_len = (int)dci->al * 108;
	assert(a_len > 0);
	assert(nr_polar_pdcch_encode(dci_bits, a_len, e_len, NR_SI_RNTI, p_enc) == 0);
	const int n_regs = nr_pdcch_cce_regs(n_rb, sp->c0.n_sym, sp->pci, dci->al, dci->cce_idx, regs);
	assert(n_regs == (int)dci->al * 6);

	for (int s = 0; s < (int)sp->c0.n_sym; s++) {
		nr_gold_t dg;
		nr_gold_init(&dg, dmrs_c_init_ref(sp->slot_idx, sp->first_sym_c0 + s, sp->pci));
		for (int rb = 0; rb < n_rb; rb++) {
			for (int m = 0; m < 3; m++) {
				const int sc = rb * 12 + 1 + 4 * m;
				grid[sp->first_sym_c0 + s][2 * sc] = (1.0f - 2.0f * nr_gold_bit(&dg)) * INV_SQRT2;
				grid[sp->first_sym_c0 + s][2 * sc + 1] = (1.0f - 2.0f * nr_gold_bit(&dg)) * INV_SQRT2;
			}
		}
	}
	nr_gold_t pscr;
	nr_gold_init(&pscr, (uint32_t)sp->pci);
	int bi = 0;
	for (int r = 0; r < n_regs; r++) {
		const int prb = regs[r] / sp->c0.n_sym;
		const int sym = sp->first_sym_c0 + (regs[r] % sp->c0.n_sym);
		for (int k = 0; k < 12; k++) {
			if (k == 1 || k == 5 || k == 9) continue;
			const int sc = prb * 12 + k;
			const uint8_t b0 = (uint8_t)(p_enc[bi++] ^ nr_gold_bit(&pscr));
			const uint8_t b1 = (uint8_t)(p_enc[bi++] ^ nr_gold_bit(&pscr));
			grid[sym][2 * sc] = (1.0f - 2.0f * b0) * INV_SQRT2;
			grid[sym][2 * sc + 1] = (1.0f - 2.0f * b1) * INV_SQRT2;
		}
	}

	/* 2. LDPC-encode SIB1 TB + map PDSCH + DMRS. */
	nr_tdra_t tdra;
	uint8_t dsyms[4];
	int n_dmrs = 0, qm = 0, r1024 = 0;
	assert(nr_tdra_lookup(dci->tdra, sp->dmrs_pos, &tdra) == 0);
	assert(nr_mcs_qpsk_lookup(dci->mcs, &qm, &r1024) == 0);
	assert(nr_pdsch_dmrs_syms(tdra.start_sym, tdra.len_sym, sp->dmrs_pos, dsyms, &n_dmrs) == 0);
	const int cdm_g = (tdra.len_sym > 2) ? 2 : 1;
	const int tbs = nr_calc_tbs(dci->l_rbs, tdra.len_sym, n_dmrs * cdm_g * 6, qm, r1024);
	assert(tbs >= sib1_len * 8);

	uint8_t tb_bits[3824];
	memset(tb_bits, 0, sizeof(tb_bits));
	for (int i = 0; i < sib1_len * 8 && i < tbs; i++) {
		tb_bits[i] = (uint8_t)((sib1_bytes[i >> 3] >> (7 - (i & 7))) & 1u);
	}
	int g_len = 0;
	for (int s = tdra.start_sym; s < tdra.start_sym + tdra.len_sym; s++) {
		int is_d = 0;
		for (int i = 0; i < n_dmrs; i++) if (dsyms[i] == s) is_d = 1;
		if (is_d && cdm_g == 2) continue;
		g_len += (int)dci->l_rbs * (is_d ? 6 : 12) * 2;
	}
	static uint8_t s_enc[16000];
	assert(nr_pdsch_tb_encode(tb_bits, tbs, dci->rv, qm, g_len, s_enc) == 0);

	for (int di = 0; di < n_dmrs; di++) {
		const int s = dsyms[di];
		nr_gold_t dg;
		nr_gold_init(&dg, dmrs_c_init_ref(sp->slot_idx, s, sp->pci));
		for (int v = 0; v < dci->l_rbs; v++) {
			const int prb = nr_vrb_to_prb((int)dci->rb_start + v, n_rb, dci->vrb_interleaved);
			nr_gold_t lg = dg;
			nr_gold_advance(&lg, prb * 12);
			for (int m = 0; m < 6; m++) {
				const int sc = prb * 12 + 2 * m;
				grid[s][2 * sc] = (1.0f - 2.0f * nr_gold_bit(&lg)) * INV_SQRT2;
				grid[s][2 * sc + 1] = (1.0f - 2.0f * nr_gold_bit(&lg)) * INV_SQRT2;
			}
		}
	}
	nr_gold_t sscr;
	nr_gold_init(&sscr, (NR_SI_RNTI << 15) + (uint32_t)sp->pci);
	int gi = 0;
	for (int s = tdra.start_sym; s < tdra.start_sym + tdra.len_sym; s++) {
		int is_d = 0;
		for (int i = 0; i < n_dmrs; i++) if (dsyms[i] == s) is_d = 1;
		if (is_d && cdm_g == 2) continue;
		for (int v = 0; v < dci->l_rbs; v++) {
			const int prb = nr_vrb_to_prb((int)dci->rb_start + v, n_rb, dci->vrb_interleaved);
			for (int k = 0; k < 12; k++) {
				if (is_d && (k % 2) == 0) continue;
				const int sc = prb * 12 + k;
				const uint8_t b0 = (uint8_t)(s_enc[gi++] ^ nr_gold_bit(&sscr));
				const uint8_t b1 = (uint8_t)(s_enc[gi++] ^ nr_gold_bit(&sscr));
				grid[s][2 * sc] = (1.0f - 2.0f * b0) * INV_SQRT2;
				grid[s][2 * sc + 1] = (1.0f - 2.0f * b1) * INV_SQRT2;
			}
		}
	}
	assert(gi == g_len);

	/* 3. IFFT each symbol -> time-domain signal at fs_ofdm. */
	static float td_re[40000], td_im[40000];
	static float fft_buf[2048 * 2];
	memset(td_re, 0, sizeof(td_re));
	memset(td_im, 0, sizeof(td_im));
	int td_pos = 0;
	for (int s = 0; s < 14; s++) {
		const int abs_sym = sp->slot_idx * 14 + s;
		const int cp = ((abs_sym % (7 << mu)) == 0) ? (160 * n_fft / 2048) : (144 * n_fft / 2048);
		memset(fft_buf, 0, (size_t)n_fft * 2u * sizeof(float));
		for (int k = 0; k < n_sc; k++) {
			const int rel = k - half;
			const int bin = (rel >= 0) ? rel : (n_fft + rel);
			fft_buf[2 * bin] = grid[s][2 * k];
			fft_buf[2 * bin + 1] = grid[s][2 * k + 1];
		}
		nr_fft_radix2(fft_buf, n_fft, +1);
		const float norm = 1.0f / sqrtf((float)n_fft);
		for (int k = 0; k < cp; k++) {
			const int src = n_fft - cp + k;
			td_re[td_pos + k] = fft_buf[2 * src] * norm;
			td_im[td_pos + k] = fft_buf[2 * src + 1] * norm;
		}
		for (int k = 0; k < n_fft; k++) {
			td_re[td_pos + cp + k] = fft_buf[2 * k] * norm;
			td_im[td_pos + cp + k] = fft_buf[2 * k + 1] * norm;
		}
		td_pos += cp + n_fft;
	}

	/* 4. Resample to fs_hz, apply CFO + AWGN + fixed channel phase, quantize to 10-bit words. */
	const float amp = 220.0f / sqrtf((float)n_sc / (float)n_fft);
	const float noise_std = (220.0f * powf(10.0f, -snr_db / 20.0f)) * INV_SQRT2;
	const float ch_r = cosf(0.73f), ch_i = sinf(0.73f);
	for (int n = 0; n < total_words; n++) {
		const float t_ofdm = ((float)n - lead_raw) * (fs_ofdm / fs_hz);
		float sr = 0.0f, si = 0.0f;
		if (t_ofdm >= 0.0f && t_ofdm < (float)(td_pos - 1)) {
			const int i0 = (int)t_ofdm;
			const float f = t_ofdm - (float)i0;
			sr = td_re[i0] + (td_re[i0 + 1] - td_re[i0]) * f;
			si = td_im[i0] + (td_im[i0 + 1] - td_im[i0]) * f;
		}
		const float ph = 2.0f * T_PI * sp->freq_off_hz * ((float)n / fs_hz);
		const float pr = cosf(ph), pi = sinf(ph);
		float xr = sr * pr - si * pi;
		float xi = sr * pi + si * pr;
		float yr = (xr * ch_r - xi * ch_i) * amp + noise_std * rng_gauss();
		float yi = (xr * ch_i + xi * ch_r) * amp + noise_std * rng_gauss();
		out_words[n] = pack_rx_word((int)lroundf(yr), (int)lroundf(yi));
	}
}

static void test_rf_end_to_end(void)
{
	static uint8_t arena[168000];
	static const uint8_t FIX1[] = {0x60, 0x01, 0x0d, 0x70, 0x18, 0x4c, 0x42, 0x82, 0x02, 0x46, 0x8a, 0xc0, 0xe3, 0x45, 0x67, 0x89, 0xab, 0x00, 0x00};
	static const uint8_t FIX2[] = {0x40, 0x00, 0x08, 0x64, 0xc4, 0x01, 0x93, 0x10, 0x08, 0x00, 0x01, 0x08, 0x00, 0x48, 0xd1, 0x59, 0xc0, 0x00, 0x00};

	/* Case 1: 15 kHz SCS, 24 PRB CORESET#0 at 16 MS/s (+12 kHz CFO, +2-sample offset, 8 dB SNR). */
	static uint32_t iq16[16380];
	nr_slot_params_t sp1 = {
		.pci = 123, .scs_common = 15, .slot_idx = 0, .dmrs_pos = 2,
		.first_sym_c0 = 0, .freq_off_hz = 12000.0f, .slot_start_raw = 300.0f,
		.c0 = {1, 24, 2, 0},
	};
	nr_dci_1_0_si_t dci1 = {
		.rb_start = 0, .l_rbs = 24, .tdra = 0, .vrb_interleaved = 1,
		.mcs = 2, .rv = 0, .si_ind = 0, .al = 4, .cce_idx = 0,
	};
	synth_qpsk_grid_and_iq(&sp1, &dci1, FIX1, (int)sizeof(FIX1), 16e6f, 8.0f, 302.0f, iq16, 16380);
	nr_iq_view_t v1 = {.words = {iq16}, .counts = {16380}, .n_segs = 1, .total = 16380, .fs_hz = 16e6f};
	nr_sib1_result_t r1;
	assert(nr_decode_sib1_slot(&v1, &sp1, arena, sizeof(arena), &r1) == 0 && r1.ok);
	assert(r1.sib1.plmn[0].mcc == 310 && r1.sib1.plmn[0].mnc == 410);
	assert(r1.sib1.has_tac && r1.sib1.tac == 0x123456u && r1.sib1.cell_id == 0x1A2B3C4D5ULL);

	/* Case 2: 30 kHz SCS, 48 PRB CORESET#0 at 40 MS/s (-18 kHz CFO, +3-sample offset, 8 dB SNR, multi-seg). */
	static uint32_t iq40[30000];
	nr_slot_params_t sp2 = {
		.pci = 456, .scs_common = 30, .slot_idx = 1, .dmrs_pos = 3,
		.first_sym_c0 = 0, .freq_off_hz = -18000.0f, .slot_start_raw = 500.0f,
		.c0 = {1, 48, 1, 12},
	};
	nr_dci_1_0_si_t dci2 = {
		.rb_start = 4, .l_rbs = 24, .tdra = 0, .vrb_interleaved = 0,
		.mcs = 1, .rv = 2, .si_ind = 0, .al = 8, .cce_idx = 0,
	};
	synth_qpsk_grid_and_iq(&sp2, &dci2, FIX2, (int)sizeof(FIX2), 40e6f, 8.0f, 503.0f, iq40, 30000);
	nr_iq_view_t v2 = {
		.words = {iq40, iq40 + 15360},
		.counts = {15360, 30000 - 15360},
		.n_segs = 2, .total = 30000, .fs_hz = 40e6f,
	};
	nr_sib1_result_t r2;
	assert(nr_decode_sib1_slot(&v2, &sp2, arena, sizeof(arena), &r2) == 0 && r2.ok);
	assert(r2.sib1.plmn[0].mcc == 262 && r2.sib1.plmn[0].mnc == 1 && r2.sib1.plmn[1].mnc == 2);
	assert(r2.sib1.has_tac && r2.sib1.tac == 0x000042u && r2.sib1.cell_id == 0x001234567ULL);

	printf("[PASS] Test 6: Full RF-to-SIB1 end-to-end\n");
	printf("       Case 1 (16 MS/s, 15 kHz, 24 PRB, +12 kHz, +2 smp): %03d-%03d TAC=0x%06x CID=0x%09llx AL%d TBS=%d it=%d\n",
	       r1.sib1.plmn[0].mcc, r1.sib1.plmn[0].mnc, r1.sib1.tac,
	       (unsigned long long)r1.sib1.cell_id, r1.dci.al, r1.tbs_bits, r1.ldpc_iters);
	printf("       Case 2 (40 MS/s, 30 kHz, 48 PRB, -18 kHz, +3 smp): %03d-%02d  TAC=0x%06x CID=0x%09llx AL%d TBS=%d it=%d\n",
	       r2.sib1.plmn[0].mcc, r2.sib1.plmn[0].mnc, r2.sib1.tac,
	       (unsigned long long)r2.sib1.cell_id, r2.dci.al, r2.tbs_bits, r2.ldpc_iters);
}

static void test_fault_injection(void)
{
	static nr_polar_work_t pw;
	static uint8_t ldpc_arena[NR_LDPC_WORK_BYTES(NR_LDPC_MAX_ZC)];
	static uint8_t full_arena[168000];
	nr_ldpc_work_t lw;
	assert(nr_ldpc_work_init(&lw, ldpc_arena, sizeof(ldpc_arena)) == NR_LDPC_MAX_ZC);

	/* (a) Wrong SI-RNTI must fail Polar decode. */
	uint8_t dci[37] = {0}, rx[37], enc[432];
	float llr[432];
	dci[0] = 1; dci[5] = 1; dci[12] = 1;
	assert(nr_polar_pdcch_encode(dci, 37, 432, NR_SI_RNTI, enc) == 0);
	for (int i = 0; i < 432; i++) llr[i] = enc[i] ? -5.0f : 5.0f;
	assert(nr_polar_pdcch_decode(llr, 432, 37, 0xFFFEu, &pw, rx) != 0);

	/* (b) Unrecoverably corrupted DCI (180/432 LLRs inverted) must fail Polar CRC check. */
	for (int i = 0; i < 180; i++) llr[i] = -llr[i];
	assert(nr_polar_pdcch_decode(llr, 432, 37, NR_SI_RNTI, &pw, rx) != 0);

	/* (c) Corrupted SIB1 TB (many flipped hard LLRs) must fail LDPC/CRC check. */
	uint8_t tb[256] = {1, 0, 1, 1, 0, 1}, tb_out[32];
	uint8_t s_enc[1280];
	int8_t g_llr[1280];
	assert(nr_pdsch_tb_encode(tb, 256, 0, 2, 1280, s_enc) == 0);
	for (int i = 0; i < 1280; i++) g_llr[i] = s_enc[i] ? -120 : 120;
	for (int i = 0; i < 400; i++) g_llr[i] = (int8_t)(-g_llr[i]);
	assert(nr_pdsch_tb_decode(g_llr, 1280, 256, 0, 2, NR_LDPC_MAX_ITERS, &lw, tb_out) != 0);

	/* (d) Wrong PCI scrambling in full RF pipeline must fail. */
	static const uint8_t FIX1[] = {0x60, 0x01, 0x0d, 0x70, 0x18, 0x4c, 0x42, 0x82, 0x02, 0x46, 0x8a, 0xc0, 0xe3, 0x45, 0x67, 0x89, 0xab, 0x00, 0x00};
	static uint32_t iq16[16380];
	nr_slot_params_t sp = {
		.pci = 123, .scs_common = 15, .slot_idx = 0, .dmrs_pos = 2,
		.first_sym_c0 = 0, .freq_off_hz = 0.0f, .slot_start_raw = 300.0f,
		.c0 = {1, 24, 2, 0},
	};
	nr_dci_1_0_si_t dci1 = {.rb_start = 0, .l_rbs = 24, .tdra = 0, .vrb_interleaved = 0, .mcs = 2, .rv = 0, .al = 4};
	synth_qpsk_grid_and_iq(&sp, &dci1, FIX1, (int)sizeof(FIX1), 16e6f, 15.0f, 300.0f, iq16, 16380);
	nr_iq_view_t v = {.words = {iq16}, .counts = {16380}, .n_segs = 1, .total = 16380, .fs_hz = 16e6f};
	sp.pci = 124; /* wrong PCI */
	nr_sib1_result_t res;
	assert(nr_decode_sib1_slot(&v, &sp, full_arena, sizeof(full_arena), &res) != 0);

	/* (e) Truncated UPER payload must fail. */
	nr_sib1_info_t si;
	assert(nr_sib1_parse(FIX1, 6, &si) != 0);
	assert(nr_sib1_parse(FIX1, 10, &si) != 0);

	printf("[PASS] Test 7: Delta #27 fault-injection proofs (5/5 rejected cleanly)\n");
}

static void test_slot_cycle_alignment(void)
{
	static const int32_t ppbs[3] = {0, 20000, -20000};
	static const uint64_t wraps[3] = {0ULL, 1ULL, 5ULL};
	const uint64_t t_pss = 10000000ULL;
	const double dt_us = 2500.0;
	const double lead_us = 40.0;
	for (int p = 0; p < 3; p++) {
		const int32_t ppb = ppbs[p];
		const double scale = 1.0 + (double)ppb * 1e-9;
		const double period_cyc = 20.0 * 240000.0 * scale;
		for (int w = 0; w < 3; w++) {
			const uint64_t now_cyc = (uint64_t)((double)t_pss + (double)wraps[w] * period_cyc);
			uint64_t target = 0;
			double slot_start = 0.0;
			nr_align_slot_cycles(t_pss, dt_us, lead_us, ppb, now_cyc, &target, &slot_start);
			assert(target >= now_cyc + 480000ULL);
			assert(fabs((slot_start - (double)target) - lead_us * 240.0 * scale) < 1.0);
		}
	}
	printf("[PASS] Test 8: Slot cycle wrap-around alignment (9 cases)\n");
}

int main(void)
{
	test_crc_golden();
	test_tables_and_timing();
	test_polar_scl8();
	test_ldpc_bg2();
	test_uper_sib1();
	test_rf_end_to_end();
	test_fault_injection();
	test_slot_cycle_alignment();
	printf("ALL 8 NR SIB1 TESTS PASSED\n");
	return 0;
}
