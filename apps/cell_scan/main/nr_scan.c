/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The 5G NR scan: every SSB frequency of a band (38.101-1 table 5.4.3.3-1), 8 raster groups of 1.2 MHz per tuning. 22
 * captures shifted through the SSB's 20 ms look for the PSS; each hit is captured whole and decoded (nr.c). Receive only. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_rx.h>

#include "nr_pdcch_pdsch.h"
#include "scan.h"
#include "sdr_os.h"

#define P sdr_console_printf

enum { bursts = 22, groups = 8, hits_max = 16, block_n = 1024, cyc_per_raw = 15 };
static const uint64_t cyc_ms = 240000U;
static const float pss_min = 0.1f;	/* noise: 0.7 % of the searches over it, none over 0.12 */
static const float sss_only = 0.25f;	/* a cell without MIB; false ones <= 0.1 on the PC */

/* Bands (partly) in reach: SSB subcarriers / 15 kHz, first and last GSCN, step. n1, n65 and n2 lie in n66 and n25. */
static const struct { uint8_t band, u, step; uint16_t first, last; } bands[] = {
	{3, 1, 1, 4600, 4693}, {39, 2, 1, 4712, 4789}, {25, 1, 1, 4829, 4981}, {70, 1, 1, 4993, 5044},
	{34, 2, 1, 5036, 5050}, {1, 1, 1, 5279, 5419}, {66, 1, 1, 5279, 5494}, {40, 2, 1, 5762, 5989},
	{30, 1, 1, 5879, 5893}, {41, 1, 3, 6246, 6717}, {41, 2, 3, 6252, 6714}, {38, 2, 1, 6437, 6538},
	{7, 1, 1, 6554, 6718},
};

struct hit {
	int32_t khz;
	int nid2;
	float metric, hz;
	uint64_t t;	/* the PSS's start (cycles) */
};
static struct nr_found {
	int32_t khz;
	int band, u;
	struct nr_cell c;
	bool sib1;
	bool sib1_no_mem;
	int pdcch_al, sib1_tbs, ldpc_iters;
	nr_sib1_info_t si;
} g_found[SCAN_CELLS_MAX];
static int g_n;

static int32_t gscn_khz(int g)
{
	const int n = (g + 1) / 3;
	return 1200 * n + 50 * (3 + 2 * (g - 3 * n));
}

/* Into the list, best first; one entry per root, raster group and moment of the 20 ms (to 50 us). */
static int add_hit(struct hit *h, int n, struct hit x)
{
	int i = 0;
	while (i < n && !(h[i].nid2 == x.nid2 && labs(h[i].khz - x.khz) <= 300 &&
			  (x.t + 20U * cyc_ms + cyc_ms / 20U - h[i].t) % (20U * cyc_ms) < cyc_ms / 10U)) i++;
	if (i < n && h[i].metric >= x.metric) return n;
	if (i == n && n < hits_max) n++;
	else if (i == n && h[--i].metric >= x.metric) return n;
	for (; i > 0 && h[i - 1].metric < x.metric; i--) h[i] = h[i - 1];
	h[i] = x;
	return n;
}

/* The PSS on the points khz[0..n) (ascending, within +-5 MHz of the LO) in one capture. */
static int search(const struct esp_sdr_rx_burst *b, uint64_t t0, int32_t lo, const int32_t *khz, int n, int u, int shifts,
		  struct hit *hits, int nhits)
{
	float *x = scan_work[1];
	const int d = NR_DEC / u, len = (int)b->count;
	const float bin = NR_FS / block_n * (float)u;
	for (int i = 0, j; i < n; i = j) {
		for (j = i; j < n && khz[j] - khz[i] <= 200;) j++;	/* one group: one mix, up to three centres */
		const int32_t mid = khz[(i + j) / 2];
		for (int from = 0; from + 200 * d < len; from += (block_n - NR_PSS_LEN) * d) {
			const int m = nr_mix(b->words, len, from, d, (float)(mid - lo) * 1000.0f, x, block_n);
			for (int k = i; k < j; k++) {
				struct pss_hit h;
				const int center = (int)lroundf((float)(khz[k] - mid) * 1000.0f / bin);
				pss_search_at(x, m, center, 3, shifts, &h);
				for (int r = 0; r < 3; r++) {
					const struct pss_cand *c = &h.cand[r][0];
					if (c->metric > pss_min)
						nhits = add_hit(hits, nhits, (struct hit){khz[k], r, c->metric,
								c->cfo_hz * (float)u - (float)(khz[k] - mid) * 1000.0f,
								t0 + (uint64_t)(from + c->pos * d + d - 1) * cyc_per_raw});
				}
			}
		}
	}
	return nhits;
}

static int capture_slot_iq(enum esp_sdr_rate rate, uint64_t at_cyc, uint32_t period_ms,
			   int32_t ppb, struct esp_sdr_rx_burst *burst,
			   struct esp_sdr_rx_span *span, nr_iq_view_t *view, uint64_t *t0_out)
{
	if (rate == ESP_SDR_RATE_16MSPS) {
		if (scan_capture(rate, at_cyc, period_ms, ppb, burst, t0_out) != 0) return -1;
		memset(view, 0, sizeof(*view));
		view->words[0] = burst->words;
		view->counts[0] = (uint32_t)burst->count;
		view->n_segs = 1;
		view->total = (uint32_t)burst->count;
		view->fs_hz = 16e6f;
		return 0;
	}
	const uint32_t period = (uint32_t)((int64_t)(period_ms * cyc_ms) * (1000000000 + ppb) / 1000000000);
	while (at_cyc < sdr_cycles64() + 2U * cyc_ms) at_cyc += period;
	const int64_t lead_us = (int64_t)(at_cyc - sdr_cycles64()) / 240 - 1000;
	if (lead_us > 0) sdr_sleep_us((uint32_t)lead_us);
	if (esp_sdr_rx_capture_span_at(rate, ESP_SDR_RX_SPAN_MAX, at_cyc, 3000, NULL, NULL, span) != 0) {
		return -1;
	}
	memset(view, 0, sizeof(*view));
	view->n_segs = span->segs;
	view->total = span->count;
	view->fs_hz = 40e6f;
	for (unsigned s = 0; s < span->segs && s < NR_MAX_SEGMENTS; s++) {
		view->words[s] = span->seg[s].words;
		view->counts[s] = span->seg[s].count;
	}
	*t0_out = span->t0;
	return 0;
}

static void nr_decode_sib1(struct nr_found *f, uint64_t t_pss, int32_t ppb)
{
	nr_coreset0_cfg_t c0;
	nr_ss0_occasion_t occ;
	if (!f->c.mib || f->c.kssb > 23) return;
	if (nr_coreset0_lookup(15 * f->u, f->c.scs, f->c.coreset0, &c0) != 0) return;
	if (nr_ss0_occasion(f->c.ss0, f->c.ssb, f->c.scs, c0.n_sym, &occ) != 0) return;
	const int l_ssb = nr_ssb_start_sym(f->band, f->u, f->c.ssb);
	if (l_ssb < 0 || c0.n_rb > 48) return;

	const int32_t f_c0_khz = nr_coreset0_center_khz(f->khz, 15 * f->u, f->c.scs, f->c.kssb, &c0);
	const int32_t bw_khz = (int32_t)c0.n_rb * 12 * f->c.scs;
	const enum esp_sdr_rate rate = (bw_khz <= 11000) ? ESP_SDR_RATE_16MSPS : ESP_SDR_RATE_40MSPS;
	const float fs_hz = (rate == ESP_SDR_RATE_40MSPS) ? 40e6f : 16e6f;
	const float lead_us = 40.0f;

	size_t arena_bytes = (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0) ? 168000u : NR_SIB1_ARENA_MIN_BYTES;
	void *arena = (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0)
			      ? heap_caps_malloc(arena_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
			      : malloc(arena_bytes);
	if (!arena) {
		f->sib1_no_mem = true;
		return;
	}
	if (rate == ESP_SDR_RATE_40MSPS) (void)esp_sdr_rx_set_lpf(0);
	if (scan_tune(f_c0_khz) == 0) {
		struct esp_sdr_rx_burst burst;
		struct esp_sdr_rx_span span;
		nr_iq_view_t view;
		const int sfn_delta = ((int)occ.sfn_mod2 - (f->c.sfn & 1) + 2) & 1;
		const int slots_per_frame = (f->c.scs == 30) ? 20 : 10;
		for (int attempt = 0; attempt < 4 && !f->sib1; attempt++) {
			const int target_slot = occ.slot_n0 + (attempt & 1);
			if (target_slot >= slots_per_frame) continue;
			const int frame_step = sfn_delta + 2 * (attempt >> 1);
			const double dt_us = nr_slot_delta_us(f->c.half, l_ssb, f->u, frame_step,
							      target_slot, f->c.scs);
			uint64_t target_cyc = 0;
			double slot_start_cyc = 0.0;
			nr_align_slot_cycles(t_pss, dt_us, (double)lead_us, ppb, sdr_cycles64(),
					     &target_cyc, &slot_start_cyc);
			uint64_t t0 = 0;
			if (capture_slot_iq(rate, target_cyc, 20, ppb,
					    &burst, &span, &view, &t0) != 0) {
				continue;
			}
			const double period_cyc = 20.0 * 240000.0 * (1.0 + (double)ppb * 1e-9);
			for (int k = 0; k < 16 && slot_start_cyc < (double)t0; k++) {
				slot_start_cyc += period_cyc;
			}
			const double slot_off_cyc = slot_start_cyc - (double)t0;
			nr_slot_params_t sp = {
				.pci = f->c.pci,
				.scs_common = f->c.scs,
				.slot_idx = target_slot,
				.dmrs_pos = f->c.dmrs_pos,
				.first_sym_c0 = (attempt & 1) ? 0 : occ.first_sym,
				.freq_off_hz = f->c.cfo_hz,
				.slot_start_raw = (float)(slot_off_cyc * ((double)fs_hz / 240e6)),
				.c0 = c0,
			};
			nr_sib1_result_t res;
			if (nr_decode_sib1_slot(&view, &sp, arena, arena_bytes, &res) == 0 && res.ok) {
				f->sib1 = true;
				f->si = res.sib1;
				f->pdcch_al = res.dci.al;
				f->sib1_tbs = res.tbs_bits;
				f->ldpc_iters = res.ldpc_iters;
			}
		}
	}
	if (rate == ESP_SDR_RATE_40MSPS) (void)esp_sdr_rx_set_lpf(ESP_SDR_RX_LPF_AUTO);
	free(arena);
}

/* The whole block of a hit, up to 4 periods: into g_found unless known. */
static void decode(const struct hit *h, int band, int u)
{
	struct nr_found f = {.khz = h->khz, .band = band, .u = u};
	uint64_t t_pss = 0;
	/* The cell's clock against this board's: a search takes seconds, 20 ppm of them are 100 us. */
	const int32_t ppb = esp_sdr_get_freq_corr_ppb() - (int32_t)lroundf(h->hz * 1e6f / (float)h->khz);
	if (scan_tune(h->khz) != 0) return;
	for (int k = 0; k < 4 && !f.c.mib; k++) {
		enum { lead = 5600 };	/* the PSS 350 us into the capture */
		struct esp_sdr_rx_burst b;
		struct nr_cell c;
		uint64_t t0;
		if (scan_capture(ESP_SDR_RATE_16MSPS, h->t - lead * cyc_per_raw, 20, ppb, &b, &t0) != 0) continue;
		if (!nr_ssb(b.words, (int)b.count, lead - NR_DEC / u, h->nid2, h->hz, u, scan_work, &c)) continue;
		if (c.mib || c.sss > f.c.sss) {
			f.c = c;
			t_pss = t0 + (uint64_t)c.pss_raw_pos * cyc_per_raw;
		}
	}
	if (!f.c.mib && f.c.sss < sss_only) return;
	f.c.cfo_hz += h->hz;
	if (f.c.mib && f.c.kssb <= 23 && t_pss != 0) nr_decode_sib1(&f, t_pss, ppb);
	for (int i = 0; i < g_n; i++) {	/* again, or another beam: the strongest stays */
		if (g_found[i].c.pci != f.c.pci || g_found[i].u != u || labs(g_found[i].khz - f.khz) > 300) continue;
		if (g_found[i].c.signal_db < f.c.signal_db) g_found[i] = f;
		return;
	}
	if (g_n == SCAN_CELLS_MAX) return;
	g_found[g_n++] = f;
	P("nr: cell at %ld.%02ld MHz PCI %d%s\n", (long)(f.khz / 1000), (long)(f.khz % 1000 / 10), f.c.pci,
	  f.sib1 ? " (SIB1)" : f.c.mib ? "" : " (no MIB)");
}

static void print(void)
{
	P("\n    SSB MHz  band  PCI  SCS  beam  signal (dB, relative)  SNR (dB)  offset (Hz)  MIB / SIB1\n");
	for (int i = 0; i < g_n; i++) {
		const struct nr_found *f = &g_found[i];
		const struct nr_cell *c = &f->c;
		P("%7ld.%03ld  %4d %4d  %3d  %4d  %21.1f  %8.1f  %11.0f  ", (long)(f->khz / 1000), (long)(f->khz % 1000),
		  f->band, c->pci, 15 * f->u, c->mib ? c->ssb : -1, c->signal_db, c->snr_db, c->cfo_hz);
		if (c->mib) P("SFN %d, SIB1 %s, k_SSB %d, CORESET0 %d, SS0 %d%s", c->sfn, c->kssb > 23 ? "none" :
			      c->scs == 30 ? "30 kHz" : "15 kHz", c->kssb, c->coreset0, c->ss0, c->barred ? ", barred" : "");
		else P("none (weak?)");
		if (f->sib1 && f->si.nplmn > 0) {
			P(" | PLMN ");
			for (int k = 0; k < f->si.nplmn; k++) {
				if (k) P(",");
				P("%03d-%0*d", f->si.plmn[k].mcc, f->si.plmn[k].mnc_digits, f->si.plmn[k].mnc);
			}
			if (f->si.has_tac) P(" TAC 0x%06lx", (unsigned long)f->si.tac);
			P(" CellID 0x%09llx (AL%d TBS %d it %d)", (unsigned long long)f->si.cell_id,
			  f->pdcch_al, f->sib1_tbs, f->ldpc_iters);
		} else if (f->sib1_no_mem) {
			P(" | SIB1: no mem");
		}
		for (int j = 0; j < g_n; j++)	/* the capture at 16 MS/s folds a strong cell 48 MHz away onto a raster point */
			if (labs(g_found[j].khz - f->khz) == 48000 && g_found[j].c.pci == c->pci && g_found[j].c.signal_db > c->signal_db)
				P("; a copy of %ld MHz?", (long)(g_found[j].khz / 1000));
		P("\n");
	}
}

void nr_scan(int band, int32_t khz, bool xtal_known)
{
	const int64_t start = esp_timer_get_time();
	const int shifts = xtal_known ? 0 : 6;	/* +-3.9 or +-51 kHz (30 kHz subcarriers: x 2) */
	int points = 0, done = 0;
	g_n = 0;
	if (!xtal_known) P("nr: the crystal is not measured yet: 10 x slower than after a `scan` that finds an LTE cell\n");
	pss_refs(true);
	for (size_t i = 0; i < sizeof(bands) / sizeof(bands[0]); i++) {
		const int u = bands[i].u;
		int g = bands[i].first;
		if (band ? bands[i].band != band : khz ? labs(gscn_khz(g) - khz) > 200000 : bands[i].band == 1) continue;
		if (khz && (done & u)) continue;	/* in a band above already */
		while (g <= bands[i].last) {
			int32_t p[3 * groups];
			int n = 0;
			for (; g <= bands[i].last && n < 3 * groups; g += bands[i].step) {
				const int32_t f = gscn_khz(g);
				if (khz && labs(f - khz) > 50) continue;
				if (n && f - p[0] >= 1200 * groups - 100) break;
				p[n++] = f;
			}
			if (!n) break;
			done |= u;
			const int32_t lo = (p[0] + p[n - 1]) / 2;
			if (scan_tune(lo) != 0) continue;
			points += n;
			struct hit hits[hits_max];
			int nhits = 0;
			const uint64_t t = sdr_cycles64();
			for (int k = 0; k < bursts; k++) {
				struct esp_sdr_rx_burst b;
				uint64_t t0;
				if (scan_capture(ESP_SDR_RATE_16MSPS, t + (uint64_t)k * (cyc_ms * 94U / 100U), 20, 0, &b, &t0) != 0)
					continue;
				nhits = search(&b, t0, lo, p, n, u, shifts, hits, nhits);
			}
			for (int k = 0; k < nhits; k++) decode(&hits[k], bands[i].band, u);
		}
	}
	print();
	P("nr: %d points, %d cells, %.0f s\n", points, g_n, (double)(esp_timer_get_time() - start) / 1e6);
	pss_refs(false);
}
