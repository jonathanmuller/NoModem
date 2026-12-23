/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Downlink control formats for the 20 MHz cell: DCI 2 (TM4) and DCI 2A (TM3), 36.212 5.3.3.1.5/5.3.3.1.5A.
 * The field sizes depend on the cell's width and antenna ports: a 4-port DCI 2 carries 6 precoding bits and a
 * 4-port DCI 2A carries 2 (Table 5.3.3.1.5-3 / 5.3.3.1.5A-1), and payload sizes in Table 5.3.3.1.2-1 get zero
 * padding. Kept here so the host test compiles the same parsers. */
#ifndef LTE20_DCI_H_
#define LTE20_DCI_H_

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "lte20.h"

extern int srsran_ra_tbs_from_idx(uint32_t tbs_idx, uint32_t n_prb);
extern int srsran_ra_tbs_idx_from_mcs(uint32_t mcs, bool use_tbs_index_alt, bool is_ul);

static inline unsigned lte20_dci_field(const uint8_t *bits, int n)
{
	unsigned v = 0;
	for (int i = 0; i < n; i++) v = (v << 1) | bits[i];
	return v;
}

static inline bool lte20_dci_ambiguous(int n)
{
	static const uint8_t sizes[] = {12, 14, 16, 20, 24, 26, 32, 40, 44, 56};

	for (unsigned i = 0; i < sizeof(sizes); i++)
		if (n == sizes[i]) return true;
	return false;
}

static inline int lte20_dci_pad_ambiguous(int n)
{
	while (lte20_dci_ambiguous(n)) n++;
	return n;
}

/* 36.212 5.3.3.1.5-3 and 5.3.3.1.5A-1 (FDD, P = 4 at 75/100 PRB). */
static inline int lte20_dci2_bits(int nprb, int ports)
{
	const int groups = (nprb + 3) / 4;
	const int precoding = ports == 4 ? 6 : 3;

	return lte20_dci_pad_ambiguous(groups + 2 + 3 + 1 + 2 * (5 + 1 + 2) + precoding + (nprb > 10 ? 1 : 0));
}

static inline int lte20_dci2a_bits(int nprb, int ports)
{
	const int groups = (nprb + 3) / 4;
	const int precoding = ports == 4 ? 2 : 0;

	return lte20_dci_pad_ambiguous(groups + 2 + 3 + 1 + 2 * (5 + 1 + 2) + precoding + (nprb > 10 ? 1 : 0));
}

static inline void lte20_dci_prb_set(struct lte20_dl_grant *g, int nprb, unsigned prb)
{
	if (prb < (unsigned)nprb && prb < 100U) g->prb[prb / 32U] |= 1U << (prb % 32U);
}

static inline bool lte20_dci_prb_done(struct lte20_dl_grant *g, int nprb)
{
	unsigned n = 0;

	for (unsigned p = (unsigned)nprb; p-- > 0;) {
		if (p < 128U && g->prb[p / 32U] & (1U << (p % 32U))) {
			g->rb_start = (uint8_t)p;
			n++;
		}
	}
	g->nprb = (uint8_t)n;
	return n > 0;
}

static inline bool lte20_dci_mcs_tbs(struct lte20_dl_grant *g)
{
	g->modulation = g->mcs <= 9U || g->mcs == 29U ? 2 : (g->mcs <= 16U || g->mcs == 30U ? 4 : 6);
	g->tbs = 0;
	if (g->mcs <= 28U) {
		const int idx = srsran_ra_tbs_idx_from_mcs(g->mcs, false, false);
		const int tbs = idx >= 0 ? srsran_ra_tbs_from_idx((uint32_t)idx, g->nprb) : -1;

		if (tbs <= 0 || tbs > 0xffff) return false;
		g->tbs = (uint16_t)tbs;
	}
	return true;
}

static inline bool lte20_dci_parse_2(const uint8_t *b, int nprb, int ports, uint16_t rnti, int cce, int level,
				    struct lte20_dl_grant *g)
{
	enum { P = 4 };
	const int groups = (nprb + P - 1) / P;
	const int type1_bits = groups - 3;
	const int pos = 1 + groups;
	const int pbits = ports == 4 ? 6 : 3;
	const bool on[2] = {!(lte20_dci_field(b + pos + 6, 5) == 0U && lte20_dci_field(b + pos + 12, 2) == 1U),
			    !(lte20_dci_field(b + pos + 14, 5) == 0U && lte20_dci_field(b + pos + 20, 2) == 1U)};
	const int tb = on[0] ? 0 : 1;

	memset(g, 0, sizeof(*g));
	if (b[0] == 0U) {
		for (int i = 0; i < groups; i++) {
			for (int j = 0; b[1 + i] && j < P && i * P + j < nprb; j++)
				lte20_dci_prb_set(g, nprb, (unsigned)(i * P + j));
		}
	} else {
		const unsigned p = lte20_dci_field(b + 1, 2);
		unsigned subset = 0;

		for (int gg = (int)p; gg < groups; gg += P) {
			const int start = gg * P;

			subset += (unsigned)(nprb - start < P ? nprb - start : P);
		}
		const unsigned shift = b[3] ? subset - (unsigned)type1_bits : 0U;

		for (int i = 0; i < type1_bits; i++) {
			if (!b[4 + i]) continue;
			const unsigned j = (unsigned)i + shift;
			const unsigned gg = p + (unsigned)P * (j / P);
			const unsigned vrb = gg * P + j % P;

			if (vrb < (unsigned)nprb) lte20_dci_prb_set(g, nprb, vrb);
		}
	}
	if (!lte20_dci_prb_done(g, nprb) || (!on[0] && !on[1])) return false;
	g->format = 2;
	g->rnti = rnti;
	g->cce = (uint8_t)cce;
	g->aggregation = (uint8_t)level;
	g->tpc = (uint8_t)lte20_dci_field(b + pos, 2);
	g->harq = (uint8_t)lte20_dci_field(b + pos + 2, 3);
	g->mcs = (uint8_t)lte20_dci_field(b + pos + 6 + 8 * tb, 5);
	g->ndi = b[pos + 11 + 8 * tb];
	g->rv = (uint8_t)lte20_dci_field(b + pos + 12 + 8 * tb, 2);
	g->precoding = (uint8_t)lte20_dci_field(b + pos + 22, pbits);
	if (ports == 4) {
		/* One codeword (Table 5.3.3.1.5-5): 0 is transmit diversity, 1..16 are 1-layer TPMI 0..15. */
		g->unsupported = (on[0] && on[1]) || g->precoding > 16U;
	} else {
		/* One codeword (Table 5.3.3.1.5-4): 0 diversity, 1..4 precoded, 5/6 PMI from PUSCH, 7 reserved. */
		g->unsupported = (on[0] && on[1]) || g->precoding > 4U;
	}
	return lte20_dci_mcs_tbs(g);
}

static inline bool lte20_dci_parse_2a(const uint8_t *b, int nprb, int ports, uint16_t rnti, int cce, int level,
				     struct lte20_dl_grant *g)
{
	enum { P = 4 };
	const int groups = (nprb + P - 1) / P;
	const int type1_bits = groups - 3;
	const int pos = 1 + groups;
	const int pbits = ports == 4 ? 2 : 0;
	const int nbits = lte20_dci2a_bits(nprb, ports);
	const bool on[2] = {!(lte20_dci_field(b + pos + 6, 5) == 0U && lte20_dci_field(b + pos + 12, 2) == 1U),
			    !(lte20_dci_field(b + pos + 14, 5) == 0U && lte20_dci_field(b + pos + 20, 2) == 1U)};
	const int tb = on[0] ? 0 : 1;

	if (pos + 22 + pbits > nbits) return false;
	for (int i = pos + 22 + pbits; i < nbits; i++)
		if (b[i]) return false; /* the Table 5.3.3.1.2-1 zero padding */
	memset(g, 0, sizeof(*g));
	if (b[0] == 0U) {
		for (int i = 0; i < groups; i++) {
			for (int j = 0; b[1 + i] && j < P && i * P + j < nprb; j++)
				lte20_dci_prb_set(g, nprb, (unsigned)(i * P + j));
		}
	} else {
		const unsigned p = lte20_dci_field(b + 1, 2);
		unsigned subset = 0;

		for (int gg = (int)p; gg < groups; gg += P) {
			const int start = gg * P;

			subset += (unsigned)(nprb - start < P ? nprb - start : P);
		}
		const unsigned shift = b[3] ? subset - (unsigned)type1_bits : 0U;

		for (int i = 0; i < type1_bits; i++) {
			if (!b[4 + i]) continue;
			const unsigned j = (unsigned)i + shift;
			const unsigned gg = p + (unsigned)P * (j / P);
			const unsigned vrb = gg * P + j % P;

			if (vrb < (unsigned)nprb) lte20_dci_prb_set(g, nprb, vrb);
		}
	}
	if (!lte20_dci_prb_done(g, nprb) || (!on[0] && !on[1])) return false;
	g->format = 3;
	g->rnti = rnti;
	g->cce = (uint8_t)cce;
	g->aggregation = (uint8_t)level;
	g->tpc = (uint8_t)lte20_dci_field(b + pos, 2);
	g->harq = (uint8_t)lte20_dci_field(b + pos + 2, 3);
	g->mcs = (uint8_t)lte20_dci_field(b + pos + 6 + 8 * tb, 5);
	g->ndi = b[pos + 11 + 8 * tb];
	g->rv = (uint8_t)lte20_dci_field(b + pos + 12 + 8 * tb, 2);
	g->precoding = pbits ? (uint8_t)lte20_dci_field(b + pos + 22, pbits) : 0;
	/* Table 5.3.3.1.5A-2: one codeword 0 is 4-layer transmit diversity; 1 is 2-layer CDD (retransmission only);
	 * 2/3 are reserved. Two codewords are spatial multiplexing, which this receiver does not decode. */
	g->unsupported = (on[0] && on[1]) || (ports == 4 && g->precoding != 0U);
	return lte20_dci_mcs_tbs(g);
}

/* 4-port rank-1 codebook Table 6.3.4.2.3-2: W_n^{1} has first column [0.5, -0.5 u1, -0.5 u2, -0.5 u3], scaled
 * by 2 here ([1, -u1, -u2, -u3], like the 2-port weights below) to match the unnormalised 2-port weights. */
static inline void lte20_dci_rank1_w4(unsigned index, float re[4], float im[4])
{
	static const float s = 0.70710678118654752440f;
	/* u_n[1..3] for n = 0..15 (TS 36.211 Table 6.3.4.2.3-2). */
	static const float u[16][3][2] = {
		{{-1, 0}, {-1, 0}, {-1, 0}},       {{0, -1}, {1, 0}, {0, 1}},
		{{1, 0}, {-1, 0}, {1, 0}},         {{0, 1}, {1, 0}, {0, -1}},
		{{-s, -s}, {0, -1}, {s, -s}},      {{s, -s}, {0, 1}, {-s, -s}},
		{{s, s}, {0, -1}, {-s, s}},        {{-s, s}, {0, 1}, {s, s}},
		{{-1, 0}, {1, 0}, {1, 0}},         {{0, -1}, {-1, 0}, {0, -1}},
		{{1, 0}, {1, 0}, {-1, 0}},         {{0, 1}, {-1, 0}, {0, 1}},
		{{-1, 0}, {-1, 0}, {1, 0}},        {{-1, 0}, {1, 0}, {-1, 0}},
		{{1, 0}, {-1, 0}, {-1, 0}},        {{1, 0}, {1, 0}, {1, 0}},
	};
	unsigned n = index & 15U;

	re[0] = 1.0f;
	im[0] = 0.0f;
	for (unsigned i = 0; i < 3; i++) {
		re[i + 1] = -u[n][i][0];
		im[i + 1] = -u[n][i][1];
	}
}

#endif
