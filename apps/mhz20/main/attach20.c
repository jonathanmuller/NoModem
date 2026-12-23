/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The attach on the 20 MHz cell, random access to DNS reply (a20_attach). A DCI 0 is known too late to encode
 * for n+4, so the PUSCH is staged first and shifted to the granted PRBs. Never prints NAS bytes, keys or IMSI. */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "lte_ue_priv.h"
#include "s3_lte_evring.h"
#include "s3_lte_harq_ack.h"
#include "s3_lte_sync.h"
#include "s3_lte_aim.h"
#include "s3_lte_window.h"

#include "lte20.h"

#include "console.h"

enum {
	save_words = LTE20_CTRL2_SAMPLES + 64U, /* the staged look's two-symbol capture and a margin */
	stage_lead_us = 7200,                  /* encode + render of a PUSCH frame (~6.2 ms) and timing slack */
	save_rx_us = 50,
	fire_min_us = 460,
	shift_min_us = 1000, /* CPU0 symbol 0 (~320 us) + shift lead needed (~680 us) */
	dmrs_us = 640,       /* cached-base DMRS render on both cores (~610 us) */
	ctrl3_samples = LTE20_CTRL_SAMPLES - 32U, /* 3 symbols, kind 2: no refine before the look */
	sr_lead_us = 10000, /* an SR target at least 10 ms ahead (>= 9 subframes) */
	grant_quiet_sf = 8,                    /* no DCI 0 for this long: ask with an SR */
	sr_gap_sf = 6,
	sr_answer_sf = 20, /* an SR with no DCI 0 for us this long after it: not answered */
	live_sf = 60,      /* before a knock: control looks this long for any DCI for us */
	ta_period_sf = 928,                    /* between the eNB's timing advance commands */
	ta_tbs = 88,                           /* a block with only the command */
	ta_span_sf = 34,                       /* a command's five copies, 8 ms apart (9 at times) */
	ta_early_sf = 24,                      /* listen this long before the predicted copy */
	ta_wait_sf = 20,                       /* the longest step that may still run before a PUSCH on a copy */
	cfo_steer_hz = 800,
	burst_sf = 45,
	reuse_looks = 3,                       /* more looks with one staged frame, 10 ms apart */
	open_wait_sf = 40,
	knock_max = 4, /* knocks per attempt; never a knock storm (post-auth handshake has none) */
	knock_gap_sf = 300, /* minimum spacing between non-order knocks (ms) */
	harq_ack_sf = 1500, /* an NDI toggle this soon after a real block may acknowledge it */
	post_auth_window_ms = 9000, /* window after Msg4 once a genuine Auth Request is in progress */
	post_auth_slack_ms = 5000, /* extra time after a late post-auth reply, within the cap */
	post_auth_cap_ms = 20000, /* hard bound after Msg4 for the post-SMC multi-round handshake */
	post_dns_slack_ms = 5000, /* extra time after the DNS query is fully submitted */
	post_dns_cap_ms = 30000, /* hard bound after Msg4 for the DNS reply */
	mac_max = 256,
	rapid = 10, /* our preamble: the one PRACH waveform in flash */
	/* While the DNS reply is due, captures walk our last PUSCH + 4, 5, 6 (mod 8), where the eNB mostly puts its
	 * first copy; after a DCI seen or a failed decode: that block's next copy, 8 ms on. */
	watch_phase = 4,
	watch_phases = 3,
	copy_sf = 8,
	dl_turns_status = 6, /* captures before any other uplink after our DRB STATUS (its resend follows it) */
	dl_turns_query = 16, /* and from the query fully sent (the reply comes 34-150 ms after it) */
};

enum stage { st_none, st_prach, st_rar, st_msg3, st_msg4, st_complete, st_auth, st_security, st_bearer, st_dns,
	     st_reply, st_count };
static const char *const stage_names[st_count] = {"none", "prach", "rar", "msg3", "msg4", "setup_complete", "auth",
						   "security", "bearer", "dns_sent", "dns_reply"};

static struct {
	struct lte20_lo_rest rest;
	float ul_cfo;
	uint32_t msg4_sf, last_grant, last_fire, last_sr, open_until, last_dl, burst_until, heard; /* heard: our last DCI */
	uint16_t rnti;
	int ta;
	struct esp_sdr_rrc_setup_sr sr;
	struct s3_lte_srb1_tx tx, *cur;
	uint8_t pdcp[40];
	/* Per-process UL grants (usable ones only) and the seed grid (DCI subframes seed + 8k). */
	struct lte20_ul_grant grants[S3_LTE_FDD_UL_HARQ_PROCESSES];
	struct lte20_ul_grant prior;
	uint8_t known_grants;
	uint8_t dmrs_map[100]; /* DCI 0 cyclic shift field seen per RB start (0xff unknown) */
	bool have_prior, seeded;
	uint8_t grid_residue, misses;
	uint8_t sr_delay_votes[51]; /* DCI 0 seen this many subframes after the last SR */
	uint8_t sr_try, sr_explore;
	uint32_t next_row, window_end;
	uint8_t turn, track_tick;
	uint8_t again; /* bit p: the last grant of process p asked for its block again (same NDI) */
	uint16_t dl_tbs[8];
	uint32_t dl_tbs_sf[8]; /* when dl_tbs[] was seen: a retransmission DCI (MCS 29-31) takes it within 40 ms only */
	uint8_t dl_ndi[8];
	uint16_t dl_ndi_sf[8]; /* ms of the last stored NDI, to bound the copy-skip */
	bool follow, released, rejected;
	uint8_t last_reply; /* enum s3_lte_srb_reply of the last queued reply */
	bool reply_window; /* extend the post-auth wait once the queued reply has fully gone out */
	bool setup_real; /* genuine SetupComplete confirmation or SRB1 DL seen */
	uint32_t block_tx_sf[8]; /* PUSCH subframe of each process's last transmitted block */
	uint32_t phich_sf; /* PHICH subframe of our last data PUSCH, 0 none */
	struct s3_lte_srb1_tx *phich_tx; /* transmitter that owns the PHICH block */
	uint8_t stage;
	/* Timing advance commands (ta_aim): a copy of one, the last copy seen, the last PUSCH on a copy. */
	uint32_t ta_ref, ta_seen_at, ta_fired_at, ta_row_at, last_knock_sf;
	uint8_t home;     /* the subframe (mod 8) of the eNB's grants outside a burst; + 8 once seen */
	uint8_t votes[8]; /* usable grants seen outside a burst per subframe mod 8 since the Msg4 or the last knock */
	uint16_t knocks, revived; /* knocks sent, and those the eNB answered */
	uint8_t noseed;  /* SRs in a row without a DCI 0 for us after them (the 10 MHz noseed_run) */
	/* SRB2: the eNB repeats a NAS message after the Attach Complete with a poll every 8 ms until an RLC STATUS ACKs
	 * it; only that STATUS goes back. srb2_next: the SN after the highest heard. */
	struct s3_lte_srb1_tx srb2;
	uint16_t srb2_next, srb2_pdus;
	bool srb2_poll;
	uint32_t dl_aim;   /* a subframe to capture: a copy of a block whose DCI a control look saw */
	uint32_t order_at; /* a PDCCH order for us seen (the eNB lost our timing) */
	uint8_t dl_turns, w_phase;
	uint16_t q_end;    /* the DNS query fully sent, ms after the Msg4: the reply watch runs from here */
	bool dns_active;   /* the DRB query is queued/submitting before full submission */
	int8_t dns_build, dns_queue; /* last DNS query build/queue rc for the report */
	uint8_t exit_reason; /* 1 window, 2 released, 3 rejected, 4 reply */
	/* Diagnostics, printed once at the attempt report (never on the timing-critical path). */
	uint16_t n_ul_fire, n_ul_skip, n_stage_err, n_fire_err, n_seed, n_sr, n_sr_ok, n_ack_try, n_ack_ok;
	uint16_t n_dl_cap, n_dl_ok, n_dl_found, n_dl_pdsch, n_dl_err, n_dl_crc;
	uint16_t n_phich_ack, n_phich_nack, n_phich_unread;
	uint16_t last_fire_sf, last_fire_size;
	uint8_t last_fire_mcs, last_fire_nprb;
} a;

/* Event ring for the post-attempt report (never printed on the timing path). It wraps at 1024 entries so a
 * long auth/SMC attempt keeps its late events instead of filling up and dropping them. */
static struct s3_lte_evring evs;
static void ev_add(unsigned kind, unsigned a, unsigned b, unsigned c)
{
	s3_lte_evring_add(&evs, kind, a, b, c);
}

/* The cell clock (lte20_rx_sync fills it). */
static struct lte20_cell cell;
static unsigned rar_try;
/* Crystal correction (ppb) at 50 C (menuconfig "mhz20"); the sync steers it for this attempt and the next. */
static int32_t xtal_ppb = CONFIG_MHZ20_XTAL_PPB;

/* The crystal correction, the receive gain and the fast lock; tunes all three LOs. */
static int radio_prepare(struct lte20_lo_rest *rest)
{
#if CONFIG_MHZ20_XTAL_PPB == 0 /* auto: the first attempt starts from the scanner's value, when the board has one */
	static bool stored;
	if (!stored) stored = true, xtal_ppb = lte_ue_board_xtal_ppb(xtal_ppb);
#endif
	/* Fast-lock PLL words are relearned after a new crystal correction. */
	if (esp_sdr_get_freq_corr_ppb() != xtal_ppb) esp_sdr_fastlock_reset();
	int ret = esp_sdr_set_freq_corr_ppb(xtal_ppb);

	if (ret != 0 && ret != -ERANGE) return ret;
	(void)esp_sdr_rx_set_gain(40);
	esp_sdr_fastlock_enable(1);
	return lte20_tune_all(rest);
}

/* The staged PUSCH frame. */
static struct {
	bool on;
	uint8_t sf, nprb, mcs, dmrs, ndi, rb_start;
	uint8_t had_prev, prev_ndi, prev_stale;
	uint16_t size;
	unsigned render;
	struct s3_lte_srb1_tb block;
	uint8_t mac[mac_max];
} st;

/* The first subframe that starts at least lead_us from now. */
static uint32_t sf_after(uint32_t lead_us)
{
	const uint64_t t = sdr_cycles64() + (uint64_t)lead_us * cycles_per_us;
	uint32_t n = lte20_rx_next(&cell, 1, 0, lead_us);

	while (n > 0U && lte20_rx_cycle(&cell, n - 1U) >= t) n--;
	return n;
}

/* TA commands every 928 ms: 88 bits, five copies 8 ms apart until acknowledged; the first 3-4 ms after the
 * SetupComplete's last PUSCH (or after a knock's Msg3); the eNB stops serving us 1920 ms after the last one
 * acknowledged. The ACK that counts is on a PUSCH granted on a copy, so a PUSCH is tried on copies 0, 2, 4.
 * ta_ref: copy 0 of a command. */

/* Copy 0 of the command nearest subframe sf, 0 none. */
static uint32_t ta_near(uint32_t sf)
{
	if (a.ta_ref == 0U || sf + ta_period_sf / 2U < a.ta_ref) return a.ta_ref;
	return a.ta_ref + (sf + ta_period_sf / 2U - a.ta_ref) / ta_period_sf * ta_period_sf;
}

/* The next subframe >= `from` for a PUSCH on copy 0, 2 or 4 of the nearest unanswered command (0 none). */
static uint32_t ta_aim(uint32_t from)
{
	if (a.ta_ref == 0U) return 0;
	from = MAX(from, a.ta_row_at + 1U);
	for (uint32_t c = ta_near(from);; c += ta_period_sf) {
		if (a.ta_fired_at >= c && a.ta_fired_at <= c + ta_span_sf) continue;
		for (uint32_t k = 0; k <= 4U * copy_sf; k += 2U * copy_sf) {
			if (c + k >= from) return c + k;
		}
	}
}

/* Listen from shortly before the predicted copy until a copy is seen. */
static bool ta_listen(uint32_t now)
{
	const uint32_t c = ta_near(now);

	return c != 0U && now + ta_early_sf >= c && now <= c + ta_span_sf && a.ta_seen_at + ta_span_sf < c;
}

/* A copy seen in subframe sf: an 88-bit DCI within 1 ms of a predicted copy, or `sure` (decoded command). The
 * grid moves to it: copy 0 kept when near a predicted one, else it becomes copy 0. */
static void ta_sighted(uint32_t sf, bool sure)
{
	const uint32_t c = ta_near(sf);
	const bool near = c != 0U && sf + 1U >= c && sf <= c + ta_span_sf && (sf + 1U - c) % copy_sf <= 2U;

	if (!sure && c != 0U && !near) return;
	a.ta_seen_at = sf;
	a.ta_ref = near ? sf - (sf + 1U - c) / copy_sf * copy_sf : sf;
}

static void reach(enum stage s)
{
	if (a.stage < s) a.stage = (uint8_t)s;
}

static unsigned pending(const struct s3_lte_srb1_tx *tx)
{
	uint8_t bsr;

	return s3_lte_srb1_pending(tx, &bsr);
}

static bool open_blocks(const struct s3_lte_srb1_tx *tx)
{
	for (unsigned i = 0; i < S3_LTE_FDD_UL_HARQ_PROCESSES; i++) {
		const struct s3_lte_srb1_tb *b = &tx->harq[i];

		if (b->transmissions && !b->acknowledged && !b->pad && b->transmissions < S3_LTE_SRB1_MAX_HARQ_TX &&
		    !(tx == &a.tx && a.stage >= st_auth && b->control && !b->phr)) {
			return true;
		}
	}
	return false;
}

/* Bytes to send on tx: pending ones, and the RLC resends while armed. */
static unsigned owed(const struct s3_lte_srb1_tx *tx)
{
	return pending(tx) + (tx->retx != NULL && tx->retx->armed ? tx->retx->queued : 0U);
}

/* UL work left on tx: unsent bytes, RLC resends, or blocks not yet acknowledged. */
static bool ul_owed(const struct s3_lte_srb1_tx *tx)
{
	if (owed(tx) > 0U) return true;
	for (unsigned i = 0; i < S3_LTE_FDD_UL_HARQ_PROCESSES; i++) {
		const struct s3_lte_srb1_tb *b = &tx->harq[i];

		/* A sent RLC STATUS (not PHR) is regenerated on the next poll; counting its unacknowledged HARQ
		 * block as UL work kept the post-auth session in UL scans and starved the DL reply capture. */
		if (b->transmissions && !b->acknowledged && !b->pad &&
		    !(tx == &a.tx && a.stage >= st_auth && b->control && !b->phr) &&
		    b->transmissions < S3_LTE_SRB1_MAX_HARQ_TX) {
			return true;
		}
	}
	return false;
}

/* New MAC data, a control PDU, a PHR or an RLC resend to put on a grant (unacknowledged HARQ alone needs no SR). */
static bool ul_send_pending(const struct s3_lte_srb1_tx *tx)
{
	return tx->submitted < tx->length || tx->control_pending || tx->phr != 0U ||
	       (tx->retx != NULL && tx->retx->armed && tx->retx->queued > 0U);
}

/* A PUSCH on a periodic CQI occasion would have to carry the report: not sent there. */
static bool cqi_occasion(uint32_t sf)
{
	const unsigned i = a.sr.cqi_pmi_index, tti = 10U * cell.sfn0 + sf;

	if (!a.sr.cqi_present) return false;
	if (i < 2U) return true; /* every 2 ms: no room */
	if (i <= 6U) return (tti + 5U - (i - 2U)) % 5U == 0U;
	if (i <= 16U) return (tti + 10U - (i - 7U)) % 10U == 0U;
	if (i <= 36U) return (tti + 20U - (i - 17U)) % 20U == 0U;
	if (i <= 76U) return (tti + 40U - (i - 37U)) % 40U == 0U;
	return false;
}

/* What would go out in subframe tx_sf on a grant of the predicted size: MAC PDU and HARQ entry. */
#define CELL_PRB lte20_cell_prbs()

/* A grant the encoder can stage and send: localized, no CQI, 1..8 PRB, MCS <= 28, a valid block size. */
static bool grant_usable(const struct lte20_ul_grant *g)
{
	if (g->hopping || g->cqi || g->mcs > 28U || g->nprb < 1U || g->nprb > 8U || g->dmrs >= 8U) return false;
	if ((unsigned)g->rb_start + g->nprb > (unsigned)CELL_PRB) return false;
	if (!s3_lte_srb1_grant_has_tb(g->mcs, g->cqi != 0U, g->nprb)) return false;
	const struct esp_sdr_pusch_allocation probe = {
		.rnti = a.rnti, .rb_start = (uint8_t)lte20_cell_offset_prb(), .rb_count = g->nprb,
		.mcs = g->mcs, .slot = 0, .pci = LTE20_PCI, .bandwidth_prbs = LTE20_RENDER_PRB, .n_dmrs = g->dmrs,
	};
	const int sz = esp_sdr_pusch_block_size(&probe);

	return sz > 0 && sz <= mac_max;
}

/* The grant shape the eNB repeats: the last usable grant seen (its MCS, PRB count, RB, DMRS), with the NDI
 * predicted from this process's block state. */
static struct lte20_ul_grant ul_predict(unsigned process)
{
	const uint8_t bit = (uint8_t)(1U << process);
	/* After auth/security a process that has been seen uses its own grant shape; before that keep the round-5
	 * global prior so the SetupComplete path is unchanged. */
	struct lte20_ul_grant g = (a.stage >= st_auth && (a.known_grants & bit)) ? a.grants[process] :
		a.have_prior ? a.prior :
		((a.known_grants & bit) ? a.grants[process] : (struct lte20_ul_grant){0});

	if (a.known_grants & bit) g.ndi = a.grants[process].ndi;
	const struct s3_lte_srb1_tb *prev = &a.cur->harq[process];
	if (prev->transmissions && (!(a.known_grants & bit) || prev->acknowledged)) {
		g.ndi = (uint8_t)((prev->ndi ^ prev->acknowledged) & 1U);
	}
	if (prev->stale) g.ndi = (uint8_t)!prev->ndi;
	if (a.stage >= st_auth) {
		/* Follow the latest usable grant's RB region. A long-lived historical vote can stick to the
		 * pre-auth low RBs after the cell moves grants (rs70/71 in verify50), making every shift > 49
		 * PRB and skipping all matching grants until the old count is overtaken (or never). */
		const unsigned rb = a.have_prior && (unsigned)a.prior.rb_start + g.nprb <= (unsigned)CELL_PRB ?
				    a.prior.rb_start : g.rb_start;
		g.rb_start = (uint8_t)rb;
		if (rb < ARRAY_SIZE(a.dmrs_map) && a.dmrs_map[rb] != 0xffU) g.dmrs = a.dmrs_map[rb];
	}
	g.hopping = 0;
	g.cqi = 0;
	return g;
}

static int ul_plan_grant(uint32_t tx_sf, struct lte20_ul_grant *pred, unsigned *render, int *place_shift,
			 uint8_t *mac, struct s3_lte_srb1_tb *block)
{
	const unsigned process = tx_sf % 8U;
	int shift;

	if (!grant_usable(pred)) return -EINVAL;
	if (lte20_pusch_map(pred->rb_start, pred->nprb, render, &shift) != 0) return -EINVAL;
	*place_shift = shift;
	const struct esp_sdr_pusch_allocation alloc = {
		.rnti = a.rnti, .rb_start = *render, .rb_count = pred->nprb, .mcs = pred->mcs,
		.slot = 2U * (tx_sf % 10U), .pci = LTE20_PCI, .bandwidth_prbs = LTE20_RENDER_PRB, .n_dmrs = pred->dmrs,
	};
	const int size = esp_sdr_pusch_block_size(&alloc);

	if (size <= 0 || size > mac_max) return -EMSGSIZE;
	/* Prefer one transport block for the whole PDU; lower-MCS medium grants may finish in a second robust block. */
	const struct s3_lte_srb1_tb *prev = &a.cur->harq[process];
	const bool retx = prev->transmissions && pred->ndi == prev->ndi;

	const int remaining = (int)a.cur->length - (int)a.cur->submitted;
	const bool setup_rest = a.stage <= st_complete && !retx && !a.cur->pad && a.cur->length >= 20U &&
			       a.cur->submitted > 0U;

	if (setup_rest && (pred->mcs > 16U ||
			   (size < remaining + 3 && !(pred->mcs <= 16U && size >= 8U)))) {
		return -ENOSPC;
	}
	struct s3_lte_srb1_tx scratch = *a.cur;
	const int dci_rv = s3_lte_srb1_dci_rv(pred->mcs);
	int n = s3_lte_srb1_prepare(&scratch, process, pred->ndi, dci_rv, mac, (size_t)size, block);

	if (n == -EMSGSIZE && retx) {
		/* The eNB changed the grant shape: carry the owed RLC PDU as a new TB under its SN. */
		pred->ndi ^= 1U;
		scratch = *a.cur;
		n = s3_lte_srb1_prepare(&scratch, process, pred->ndi, dci_rv, mac, (size_t)size, block);
		if (n >= 0 && s3_lte_srb1_replacement_blocked(a.cur, process, block)) {
			pred->ndi ^= 1U;
			return -EMSGSIZE;
		}
	}
	return n < 0 ? n : size;
}

static int ul_plan(uint32_t tx_sf, struct lte20_ul_grant *pred, unsigned *render, int *place_shift,
		   uint8_t *mac, struct s3_lte_srb1_tb *block)
{
	*pred = ul_predict(tx_sf % 8U);
	return ul_plan_grant(tx_sf, pred, render, place_shift, mac, block);
}

/* Encode and stage one PUSCH frame. */
static int ul_encode_stage(uint32_t tx_sf, struct lte20_ul_grant *pred)
{
	struct s3_lte_srb1_tb block;
	uint8_t mac[mac_max];
	unsigned render;
	int place_shift = 0;

	if (st.on) {
		msg3_real_stage_cancel();
		st.on = false;
	}
	const int size = ul_plan_grant(tx_sf, pred, &render, &place_shift, mac, &block);

	if (size < 0) return size;
	const struct esp_sdr_pusch_allocation alloc = {
		.rnti = a.rnti, .rb_start = render, .rb_count = pred->nprb, .mcs = pred->mcs,
		.slot = 2U * (tx_sf % 10U), .pci = LTE20_PCI, .bandwidth_prbs = LTE20_RENDER_PRB,
		.rv = block.rv, .ack_len = 0, .n_dmrs = pred->dmrs,
	};
	msg3_real_stage_cancel();
	/* Place the allocation directly at its cell subcarriers: no RB rotation when the grant's RB start matches. */
	const int base = (((int)CELL_PRB - 50) & 1) ? 6 : 0;

	msg3_real_set_ul_subcarrier_shift(base + place_shift * 12);
	int ret = esp_sdr_pusch_encode_staged(&alloc, mac, (size_t)size);

	msg3_real_set_ul_subcarrier_shift(base);
	if (ret == 0) ret = msg3_real_stage_begin(a.ul_cfo);
	if (ret == 0) ret = msg3_real_stage_finish();
	if (ret != 0) {
		msg3_real_stage_cancel();
		return ret;
	}
	const struct s3_lte_srb1_tb *prev = &a.cur->harq[tx_sf % 8U];

	st.on = true;
	st.sf = (uint8_t)(tx_sf % 10U);
	st.nprb = pred->nprb;
	st.mcs = pred->mcs;
	st.dmrs = pred->dmrs;
	st.ndi = pred->ndi;
	st.had_prev = prev->transmissions;
	st.prev_ndi = prev->ndi;
	st.prev_stale = prev->stale;
	st.size = (uint16_t)size;
	st.render = render;
	st.rb_start = pred->rb_start;
	st.block = block;
	memcpy(st.mac, mac, (size_t)size);
	return 0;
}

static int ul_stage(uint32_t tx_sf, struct lte20_ul_grant *pred)
{
	*pred = ul_predict(tx_sf % 8U);
	return ul_encode_stage(tx_sf, pred);
}

/* Observe a DCI 0 for us: log it and refresh liveness; no prediction state changes here. */
static void ul_observe(uint32_t sf, const struct lte20_ul_grant *g)
{
	a.heard = sf;
	a.noseed = 0;
	if (a.last_sr != 0U && sf > a.last_sr && sf - a.last_sr >= 9U && sf - a.last_sr <= 50U &&
	    grant_usable(g)) {
		uint8_t d = (uint8_t)(sf - a.last_sr);
		if (a.sr_delay_votes[d] < UINT8_MAX) a.sr_delay_votes[d]++;
	}
	ev_add(1, sf, (unsigned)g->mcs | (unsigned)g->nprb << 5 | (unsigned)g->rb_start << 9,
	       (unsigned)g->ndi | (unsigned)g->cqi << 1 | (unsigned)g->dmrs << 2 | (unsigned)g->cce << 5 |
	       (unsigned)g->aggregation << 12);
}

/* Commit a usable DCI 0: votes, home, last_grant, HARQ bookkeeping, per-process grant and seed grid. */
static void ul_commit_grant(uint32_t sf, const struct lte20_ul_grant *g)
{
	const unsigned process = (sf + 4U) % 8U;
	struct s3_lte_srb1_tb *b = &a.cur->harq[process];

	if (sf >= a.burst_until && sf >= a.open_until && a.votes[sf % 8U] < UINT8_MAX) {
		a.votes[sf % 8U]++;
		if ((a.home & 8U) == 0U || a.votes[sf % 8U] > a.votes[a.home & 7U]) {
			a.home = (uint8_t)(8U | sf % 8U);
		}
	}
	a.last_grant = sf;
	/* A legitimate unacknowledged block may wait longer than 4 HARQ RTTs on this cell; a later NDI toggle
	 * still means the old HARQ TB is finished. Stale padding and knocked (FLUSHED) blocks never get credit.
	 * A same-NDI retransmission grant that was seen but not answered leaves a.again set; a stale NDI toggle
	 * keeps it set until an actual PUSCH fire, so repeated toggles after skipped retransmissions cannot be
	 * mistaken for a fresh ACK (verify27 attempt25: 5329/5961 skipped, toggles 5977/5993, and 5819 skipped,
	 * toggles 6131/6147, falsely confirmed 27 SMC Complete bytes). */
	const unsigned act = s3_lte_harq_ack_update(&a.again, process, b->transmissions, b->stale,
						    b->phich_nack, b->ndi, a.block_tx_sf[process], sf, g->ndi,
						    harq_ack_sf, b->transmissions && !b->confirmed && !b->acknowledged);
	const bool stale_toggle = act == S3_LTE_HARQ_ACK_STALE_TOGGLE;
	if (act == S3_LTE_HARQ_ACK_FRESH_TOGGLE) s3_lte_srb1_feedback(a.cur, process, 1);
	else if (stale_toggle) ev_add(29, sf, process, (unsigned)MIN(sf - a.block_tx_sf[process], 0xffffU));
	else if (act == S3_LTE_HARQ_ACK_WAIT_RETX) a.open_until = sf + open_wait_sf;
	if (!stale_toggle && s3_lte_srb1_grant(a.cur, process, g->ndi) == 1) {
		a.again |= (uint8_t)(1U << process);
		a.open_until = sf + open_wait_sf;
	}
	if (!stale_toggle && a.cur == &a.tx && a.tx.submitted == a.tx.length &&
	    a.tx.confirmed == a.tx.length) a.setup_real = true;
	a.grants[process] = *g;
	a.known_grants |= (uint8_t)(1U << process);
	a.prior = *g;
	if (g->rb_start < ARRAY_SIZE(a.dmrs_map)) a.dmrs_map[g->rb_start] = g->dmrs;
	a.have_prior = true;
	if (a.stage >= st_auth && ul_owed(a.cur) &&
	    (!a.seeded || a.grid_residue != (uint8_t)(sf % 8U) || a.next_row < sf + 8U)) {
		a.seeded = true;
		a.grid_residue = (uint8_t)(sf % 8U);
		a.next_row = sf + 8U;
		a.misses = 0;
	} else if (!a.seeded) {
		a.seeded = true;
		a.grid_residue = (uint8_t)(sf % 8U);
		a.next_row = sf + 8U;
		a.misses = 0;
	}
}

/* Observe + commit for callers that do not stage on the grant (seed scan, DL/TA looks). */
static bool ul_on_grant(uint32_t sf, const struct lte20_ul_grant *g)
{
	ul_observe(sf, g);
	if (!grant_usable(g)) {
		if (s3_lte_srb1_grant_has_tb(g->mcs, g->cqi != 0U, g->nprb)) {
			const unsigned process = (sf + 4U) % 8U;

			if (s3_lte_srb1_grant(a.cur, process, g->ndi) == 1) {
				a.again |= (uint8_t)(1U << process);
				a.open_until = sf + open_wait_sf;
			}
		}
		return false;
	}
	ul_commit_grant(sf, g);
	return true;
}

/* A control capture with a frame staged: the frame's first words are saved; look_end() puts them back. */
static int control_look(uint32_t sf, unsigned samples, const struct lte20_request *req, struct lte20_control *c,
			struct esp_sdr_rx_span *span, int *start)
{
	int ret = st.on ? msg3_real_stage_save_rx(save_words) : 0;

	if (ret != 0) {
		st.on = false;
		msg3_real_stage_cancel();
	}
	*start = 0;
	ret = lte20_rx_capture_n(&cell, sf, samples, span, start);
	if (ret == 0) ret = lte20_control(span, *start, sf % 10U, req, c);
	return ret;
}

static void look_end(void)
{
	if (st.on) msg3_real_stage_restore_rx(save_words);
}

/* Steer the cell clock only every 8th control look: the refine costs more than a control decode. */
static void look_track(uint32_t sf, const struct esp_sdr_rx_span *span, int start, bool every)
{
	(void)every;
	lte20_rx_track(&cell, sf, span, start);
}

/* Look for the grant in subframe sf and send the staged frame on it. 1 sent, 0 not, or a negative errno. */
static int ul_look(uint32_t sf)
{
	/* A UL-grid look decodes only the UL grant: the extra DL DCI search costs more than the margin before
	 * PUSCH, so post-auth NAS/RRC replies stay with dl_look() and the dl_aim/dl_step priority path. */
	const struct lte20_request req = {.rnti = a.rnti, .want = LTE20_WANT_UL | LTE20_WANT_FAST};
	struct lte20_control c;
	struct s3_lte_srb1_tb block;

	uint8_t mac[mac_max];
	const unsigned process = (sf + 4U) % 8U;
	struct esp_sdr_rx_span span;
	int start;
	int ret = control_look(sf, LTE20_CTRL2_SAMPLES, &req, &c, &span, &start);

	if (ret != 0) {
		if (ret == -ENODATA) look_track(sf, &span, start, false);
		look_end();
		return 0;
	}
	if (!c.ul_found) {
		look_track(sf, &span, start, false);
		look_end();
		return 0;
	}
	const struct lte20_ul_grant *g = &c.ul;
	ul_observe(sf, g);
	const bool usable = grant_usable(g);

	if (!usable) {
		if (s3_lte_srb1_grant_has_tb(g->mcs, g->cqi != 0U, g->nprb)) {
			if (s3_lte_srb1_grant(a.cur, process, g->ndi) == 1) {
				a.again |= (uint8_t)(1U << process);
				a.open_until = sf + open_wait_sf;
			}
		}
		a.n_ul_skip++;
		ev_add(2, sf, (unsigned)g->mcs | (unsigned)g->nprb << 8,
		       (unsigned)st.mcs | (unsigned)st.nprb << 8 | 0x8000U);
		look_track(sf, &span, start, false);
		look_end();
		return 0;
	}
	const bool shape = st.on && st.sf == (sf + 4U) % 10U && g->mcs == st.mcs && g->nprb == st.nprb &&
			   !g->hopping && !g->cqi;
	/* Post-auth adaptive retransmissions may toggle NDI after missed copies; the fresh prepare below uses the
	 * grant's NDI, so identical MAC bytes and RV are enough to send. Setup keeps the stricter NDI check. */
	const bool ndi_ok = a.stage < st_auth ? (!st.had_prev || st.block.ndi == g->ndi) : true;
	const bool stale_ok = !(st.prev_stale && g->ndi == st.prev_ndi);
	const int prep = shape ? s3_lte_srb1_prepare_match(a.cur, process, g->ndi, s3_lte_srb1_dci_rv(g->mcs),
							   a.stage >= st_auth, st.block.ndi, mac, st.size, &block) : -EINVAL;
	const bool match = shape && ndi_ok && stale_ok && prep >= 0 &&
			   block.rv == st.block.rv && memcmp(mac, st.mac, st.size) == 0;

	/* A usable grant is remembered even when this staged row does not match: the next row uses it. */
	ul_commit_grant(sf, g);
	if (!match) {
		a.n_ul_skip++;
		ev_add(2, sf, (unsigned)g->mcs | (unsigned)g->nprb << 8,
		       (unsigned)st.mcs | (unsigned)st.nprb << 8 | 0x4000U);
		look_track(sf, &span, start, false);
		look_end();
		return 0;
	}
	const int shift = (int)g->rb_start - (int)st.rb_start;
	const bool repilot = g->dmrs != st.dmrs;
	const uint32_t target = (uint32_t)lte20_rx_cycle(&cell, sf + 4U) - (uint32_t)(a.ta * 125);
	const int32_t margin_us = (int32_t)(target - sdr_cycles32()) / cycles_per_us;
	const int32_t need_us = save_rx_us + (shift != 0 ? shift_min_us : fire_min_us) + (repilot ? dmrs_us : 0);

	ev_add(12, sf, (unsigned)CLAMP(margin_us, 0, 65535), (unsigned)CLAMP(need_us, 0, 65535));
	if (shift < -49 || shift > 49 || margin_us < need_us) {
		a.n_ul_skip++;
		ev_add(2, sf, (unsigned)g->mcs | (unsigned)g->nprb << 8,
		       (unsigned)st.mcs | (unsigned)st.nprb << 8 | (shift < -49 || shift > 49 ? 0x1000U : 0x2000U));
		lte20_rx_track(&cell, sf, &span, start);
		look_end();
		return 0;
	}
	look_end();
	ev_add(16, sf, (unsigned)CLAMP((int32_t)(target - sdr_cycles32()) / cycles_per_us, -32000, 32000) & 0xffffU, shift & 0xffffU);
	if (repilot) {
		ev_add(13, sf, g->dmrs, st.dmrs);
		ret = msg3_real_stage_set_dmrs(g->dmrs);
		if (ret != 0) goto skip;
	}
	ev_add(17, sf, (unsigned)CLAMP((int32_t)(target - sdr_cycles32()) / cycles_per_us, -32000, 32000) & 0xffffU, repilot);
	/* CPU0 rotates symbol 0, CPU1 the rest in DAC play order while the retune runs. */
	if (shift != 0) {
		ret = msg3_real_stage_shift_rb_deadline(shift, target);
		if (ret != 0) goto skip;
	}
	ev_add(18, sf, (unsigned)CLAMP((int32_t)(target - sdr_cycles32()) / cycles_per_us, -32000, 32000) & 0xffffU, shift & 0xffffU);
	if ((int32_t)(target - sdr_cycles32()) / cycles_per_us < fire_min_us) goto skip;
	{
		const uint32_t settle = esp_sdr_retune_settle_us();

		st.on = false;
		esp_sdr_fastlock_set_settle(MIN(settle, 125U));
		lte20_set_fofs(LTE20_UL_KHZ);
		ret = msg3_real_fire_staged_at(target, LTE20_UL_MHZ);
		esp_sdr_fastlock_set_settle(settle);
		lte20_set_fofs(LTE20_DL_KHZ);
		(void)esp_sdr_set_freq(LTE20_DL_MHZ);
	}
	if (ret != 0) {
		a.n_fire_err++;
		ev_add(4, sf + 4U, (unsigned)ret & 0xffU, st.size);
		msg3_real_stage_cancel();
		return ret;
	}
	a.n_ul_fire++;
	ev_add(3, sf + 4U, st.size, (unsigned)g->mcs | (unsigned)g->nprb << 8);
	if (a.cur == &a.tx && block.control && !block.pad) {
		s3_lte_diag_ul_control(&evs, sf + 4U, a.tx.control_size, block.phr != 0U, block.pad,
					block.buffer_status != 0U, a.tx.control[0],
					a.tx.control_size > 1U ? a.tx.control[1] : 0U);
	} else if (a.cur != &a.tx && block.control && !block.pad) {
		/* DRB control PDU diagnostics (ACK_SN/NACK etc. via its own event kind). */
		ev_add(47, sf + 4U, (unsigned)a.cur->control_size | (block.phr ? 0x100U : 0U) |
				      (block.pad ? 0x200U : 0U) | (block.buffer_status ? 0x400U : 0U),
		       (unsigned)a.cur->control[0] | ((unsigned)(a.cur->control_size > 1U ? a.cur->control[1] : 0U) << 8) |
			       ((unsigned)a.cur->lcid << 16));
	}
	if (!block.control && !block.pad && a.stage >= st_auth) {
		const bool poll = (block.resend & S3_LTE_RLC_RESEND_POLL) ||
				  (!(block.resend & S3_LTE_RLC_RESEND_SEGMENT) &&
				   (size_t)block.offset + block.bytes >= a.cur->length);

		if (a.cur == &a.tx) {
			s3_lte_diag_ul_data(&evs, sf + 4U, block.sequence, block.new_rlc_pdu,
					    block.buffer_status != 0U, poll, block.resend != 0U, block.offset,
					    block.bytes);
		} else {
			/* DRB UL data PDU diagnostics (DNS query segments): same flags plus LCID. */
			ev_add(46, sf + 4U, (unsigned)(block.sequence & 0x3ffU) | (block.new_rlc_pdu ? 0x400U : 0U) |
					      (block.buffer_status ? 0x800U : 0U) | (poll ? 0x1000U : 0U) |
					      (block.resend ? 0x2000U : 0U),
			       ((unsigned)block.offset & 0x7fU) | (((unsigned)block.bytes & 0x7fU) << 7) |
				       ((unsigned)a.cur->lcid << 14));
		}
	}
	a.last_fire_sf = (uint16_t)(sf + 4U);
	a.last_fire_size = st.size;
	a.last_fire_mcs = g->mcs;
	a.last_fire_nprb = g->nprb;
	a.last_fire = sf + 4U;
	a.last_grant = sf + 4U;
	if (block.control && a.cur == &s3_softsim_udp()->tx && a.q_end != 0U) {
		a.dl_turns = dl_turns_status; /* our DRB STATUS: the eNB's resend follows it (on the watch's phases) */
	}
	s3_lte_harq_fired(&a.again, process);
	block.ndi = g->ndi;
	s3_lte_srb1_transmitted(a.cur, process, &block);
	a.block_tx_sf[process] = sf + 4U;
	/* Read PHICH for every SRB1 data block, not only SetupComplete: after auth/security an ACK must clear
	 * the unacknowledged HARQ block, or ul_owed() stays true forever, 3/4 turns stay in UL scans and the DL
	 * reply capture starves (a full 27B SMC Complete otherwise blocked the DL reply watch). */
	if (!block.pad && !block.control) {
		a.phich_sf = sf + 8U; /* PHICH subframe = PUSCH tx_sf + 4 */
		a.phich_tx = a.cur;
	}
	if (a.cur == &a.tx && a.tx.pdcp == a.pdcp && a.tx.submitted == a.tx.length && !block.control &&
	    a.ta_ref == 0U) {
		/* The first TA command comes 3-4 ms after the SetupComplete's last PUSCH. */
		a.ta_ref = sf + 4U + 3U;
	}
	a.open_until = sf + 8U + open_wait_sf;
	if (pending(a.cur) > 0U) a.burst_until = sf + 4U + burst_sf;
	return 1;

skip:
	msg3_real_stage_cancel();
	st.on = false;
	a.n_ul_skip++;
	ev_add(2, sf, (unsigned)g->mcs | (unsigned)g->nprb << 8,
	       (unsigned)st.mcs | (unsigned)st.nprb << 8 | 0x0040U);
	look_track(sf, &span, start, false);
	return 0;
}

/* Read the PHICH of our last SetupComplete PUSCH at tx_sf+4 (no staged frame, 2-symbol capture): an ACK
 * marks the block acknowledged so the next grant's NDI prediction is right for new data. */
static void phich_step(uint32_t dci_sf)
{
	const unsigned process = (dci_sf + 4U) % S3_LTE_FDD_UL_HARQ_PROCESSES;
	struct s3_lte_srb1_tx *tx = a.phich_tx ? a.phich_tx : &a.tx;
	struct s3_lte_srb1_tb *b = &tx->harq[process];

	a.phich_tx = NULL;
	if (!(a.known_grants & (uint8_t)(1U << process)) || !b->transmissions || b->acknowledged) return;
	struct lte20_request req = {.rnti = a.rnti, .want = LTE20_WANT_PHICH,
		.phich_prb = a.grants[process].rb_start, .phich_dmrs = a.grants[process].dmrs};
	struct lte20_control c = {0};
	struct esp_sdr_rx_span span;
	int start = 0;

	if (st.on) {
		msg3_real_stage_cancel();
		st.on = false;
	}
	int ret = lte20_rx_capture_n(&cell, dci_sf, LTE20_CTRL2_SAMPLES, &span, &start);
	if (ret == 0) ret = lte20_control(&span, start, dci_sf % 10U, &req, &c);
	if (ret == 0) {
		ev_add(27, dci_sf, (unsigned)(c.phich + 1),
		       (unsigned)((int)(c.phich_corr * 1000.0f) & 0xffff));
		if (c.phich == 1) {
			a.n_phich_ack++;
			b->phich_nack = false;
			s3_lte_srb1_feedback(tx, process, 1);
		} else if (c.phich == 0) {
			a.n_phich_nack++;
			b->phich_nack = true;
		} else {
			a.n_phich_unread++;
		}
	} else {
		a.n_phich_unread++;
		ev_add(31, dci_sf, (unsigned)(-ret) & 0xffU, 3);
	}
}

/* The subframes of our scheduling request resource (36.213 table 10.1.5-1). */
static bool sr_period(unsigned *period, unsigned *phase)
{
	static const struct { uint8_t first, period; } table[] = {{0, 5}, {5, 10}, {15, 20}, {35, 40}, {75, 80},
								 {155, 2}, {157, 1}};
	unsigned i = 0;

	if (!a.sr.sr_present || a.sr.index > 157U || a.sr.index == 156U) return false;
	while (i + 1U < ARRAY_SIZE(table) && a.sr.index >= table[i + 1U].first) i++;
	*period = table[i].period;
	*phase = (a.sr.index - table[i].first + *period - (10U * cell.sfn0) % *period) % *period;
	return true;
}

static int pucch_fire(uint32_t sf, const size_t counts[3])
{
	const uint32_t target = (uint32_t)lte20_rx_cycle(&cell, sf) - (uint32_t)(a.ta * 125);
	const int32_t left_us = (int32_t)(target - sdr_cycles32()) / (int32_t)cycles_per_us;
	const uint32_t settle = esp_sdr_retune_settle_us();

	/* Leave room for tx_loop_begin_on + cpu_own; fire_frame spins to the exact target itself. */
	if (left_us > 4000) sdr_sleep_us((uint32_t)(left_us - 4000));
	esp_sdr_fastlock_set_settle(MIN(settle, 125U));
	lte20_set_fofs(LTE20_UL_KHZ);
	int ret = esp_sdr_tx_loop_begin_on(ESP_SDR_RATE_40MSPS, LTE20_UL_MHZ);

	if (ret == 0) {
		esp_sdr_tx_cpu_own();
		ret = (int32_t)(target - sdr_cycles32()) > 0 ? esp_sdr_tx_fire_frame(counts, target) : -ETIME;
		lte20_set_fofs(LTE20_DL_KHZ);
		(void)esp_sdr_tx_loop_end_on(LTE20_DL_MHZ);
	} else {
		lte20_set_fofs(LTE20_DL_KHZ);
		(void)esp_sdr_set_freq(LTE20_DL_MHZ);
	}
	esp_sdr_fastlock_set_settle(settle);
	return ret;
}

/* A scheduling request (PUCCH format 1) at the next occasion with >= 10 ms lead. Returns its subframe or 0. */
static uint32_t sr_fire(void)
{
	unsigned period, phase;

	if (!sr_period(&period, &phase)) return 0;
	const uint32_t sf = lte20_rx_next(&cell, period, phase, sr_lead_us);
	size_t counts[3];
	const uint16_t n1 = a.sr.resource;

	if (st.on) {
		msg3_real_stage_cancel();
		st.on = false;
	}
	int ret = lte20_pucch_stage(&n1, 1, sf % 10U, false, a.ul_cfo, counts);

	if (ret == 0) ret = pucch_fire(sf, counts);
	a.last_sr = sf;
	a.n_sr++;
	if (ret == 0) a.n_sr_ok++;
	ev_add(6, sf, (unsigned)(ret & 0xff), (unsigned)sf % 10U);
	a.noseed += a.noseed < UINT8_MAX;
	return ret == 0 ? sf : 0;
}

/* Unphased seed scan over subframes first..end with three-symbol control captures, no frame staged: one capture
 * at a time, odd stride (3, 5, ...) rotating all eight residues mod 8. Returns on the first usable grant. */
static bool scan_seed(uint32_t first, uint32_t end, uint32_t *seed)
{
	const struct lte20_request req = {.rnti = a.rnti, .want = LTE20_WANT_UL | LTE20_WANT_DL | LTE20_WANT_FAST};
	struct lte20_control c;
	struct esp_sdr_rx_span span;
	int start;
	uint32_t last = 0;

	if (st.on) {
		msg3_real_stage_cancel();
		st.on = false;
	}
	for (;;) {
		uint32_t sf = sf_after(700);
		if (last == 0U) {
			if (sf < first) sf = first;
		} else {
			uint32_t want = last + 3U;
			if (sf > want) want = sf;
			if (want <= last) want = last + 1U;
			if (((want - last) & 1U) == 0U) want++;
			sf = want;
		}
		if (sf > end) return false;
		c = (struct lte20_control){0};
		start = 0;
		const int ret = control_look(sf, ctrl3_samples, &req, &c, &span, &start);
		a.n_seed++;
		if (ret == 0 || ret == -ENODATA) lte20_rx_track(&cell, sf, &span, start);
		if (ret == 0 && c.dl_found) {
			a.n_dl_found++;
			ev_add(21, sf, (unsigned)c.dl.format | (unsigned)c.dl.cce << 4,
			       (unsigned)c.dl.mcs | (unsigned)c.dl.nprb << 8);
			if (a.dl_aim == 0U) a.dl_aim = sf + copy_sf;
		}
		if (ret == 0 && c.ul_found) {
			const bool usable = ul_on_grant(sf, &c.ul);
			ev_add(9, sf, (unsigned)(ret & 0xff) | (usable ? 0x100U : 0),
			       (unsigned)c.ul.mcs | (unsigned)c.ul.nprb << 8);
			if (usable) {
				*seed = sf;
				return true;
			}
		}
		last = sf;
	}
}

/* The eNB mostly answers an SR after a fixed delay; aim the next staged look there. Until a delay is seen,
 * walk the common ones; once seen, mostly use the strongest one and probe another every fourth SR. */
static void sr_aim(uint32_t sr)
{
	static const uint8_t common[] = {28, 20, 21, 29, 12, 30, 14, 9, 10, 13, 16, 18, 37, 42};
	unsigned best = 0;

	for (unsigned d = 9U; d <= 50U; d++) {
		if (a.sr_delay_votes[d] > (best ? a.sr_delay_votes[best] : 0U)) best = d;
	}
	unsigned delay;
	if (best != 0U && (a.sr_try % 4U) != 3U) {
		delay = best;
	} else {
		delay = common[a.sr_explore++ % ARRAY_SIZE(common)];
	}
	a.sr_try++;
	a.seeded = true;
	a.grid_residue = (uint8_t)(sr % 8U);
	a.next_row = sr + delay;
	a.misses = 0;
}

/* New SRB1 data after a long DL wait (auth/security): forget the old grant grid; reacquire from observed grants,
 * a short scan or an SR before staging again. */
static void ul_reacquire(void)
{
	a.seeded = false;
	a.misses = 0;
	a.again = 0;
}

/* No seed yet: unphased scan msg4+2..min(64, window), then an SR aimed at its usual answer. */
static void ul_seed_step(void)
{
	const uint32_t end64 = MIN(a.msg4_sf + 64U, a.window_end);
	const uint32_t first = MAX(a.msg4_sf + 2U, sf_after(700));
	uint32_t seed;

	if (first <= end64 && scan_seed(first, end64, &seed)) {
		a.seeded = true;
		a.grid_residue = (uint8_t)(seed % 8U);
		a.next_row = seed + 8U;
		a.misses = 0;
		return;
	}
	const uint32_t now = sf_after(0);
	if (now <= a.last_sr + sr_gap_sf) return;
	if (a.stage >= st_auth) {
		/* After auth/security the eNB's grants sit on other residues than the SetupComplete grid: a short look
		 * around now catches one before asking with an SR. */
		const uint32_t scan_first = MAX(sf_after(700), now + 1U);
		const uint32_t scan_end = MIN(scan_first + 16U, a.window_end);

		if (scan_first <= scan_end && scan_seed(scan_first, scan_end, &seed)) {
			a.seeded = true;
			a.grid_residue = (uint8_t)(seed % 8U);
			a.next_row = seed + 8U;
			a.misses = 0;
			return;
		}
	}
	const uint32_t sr = sr_fire();

	if (sr != 0U) {
		if (a.have_prior) {
			sr_aim(sr);
		} else if (scan_seed(sr + 2U, MIN(sr + 42U, a.window_end), &seed)) {
			a.seeded = true;
			a.grid_residue = (uint8_t)(seed % 8U);
			a.next_row = seed + 8U;
			a.misses = 0;
		}
	}
}

/* One row with something to send: an SR when grants stopped, then stage for the next grid subframe and look, by
 * subframe `last` at the latest. Rows follow the seed subframe + 8k (one HARQ process); a row only fires on a
 * matching usable grant, and a failed look reacquires the grid. */
static void ul_step(uint32_t last)
{
	const uint32_t now = sf_after(0);

	if (!ul_send_pending(a.cur) && a.again == 0U && !(a.stage >= st_auth && open_blocks(a.cur))) return;
	if (a.stage >= st_auth && a.misses >= 2U && ul_owed(a.cur)) {
		ul_reacquire();
		return;
	}
	if (ul_send_pending(a.cur) && now > a.last_grant + grant_quiet_sf && now > a.last_sr + sr_gap_sf) {
		const uint32_t sr = sr_fire();

		if (sr != 0U && a.have_prior) sr_aim(sr);
		return;
	}
	const uint32_t from = sf_after(stage_lead_us);
	uint32_t d = a.next_row;

	if (d < from) d += ((from - d + 7U) / 8U) * 8U;
	if (d >= a.window_end || (last != UINT32_MAX && d > last)) return;
	a.next_row = d + 8U;
	if (cqi_occasion(d + 4U)) return;
	struct lte20_ul_grant pred = {0};
	const int stage_ret = ul_stage(d + 4U, &pred);

	if (stage_ret != 0) {
		if (stage_ret == -ENODATA || stage_ret == -ENOSPC || stage_ret == -EMSGSIZE) {
			/* Nothing staged: still look at the grid subframe so a grant here observes/commits it. */
			const int fired = ul_look(d);

			if (a.last_grant >= d || fired == 1) a.misses = 0;
			return;
		}
		a.n_stage_err++;
		ev_add(10, d + 4U, (unsigned)stage_ret & 0xffU,
		       (unsigned)pred.mcs | (unsigned)pred.nprb << 8);
		if (a.misses < UINT8_MAX) a.misses++;
		return;
	}
	const int fired = ul_look(d);

	if (fired == 1 || a.last_grant >= d) {
		a.misses = 0;
	} else if (a.misses < UINT8_MAX) {
		a.misses++;
	}
}

/* The card exchange and the following Security Mode/ESM/bearer round trips need more than the pre-auth window.
 * Extend only once a genuine Auth Request is being answered; a late post-auth reply gets a bounded slack. */
static void extend_window(uint32_t sf)
{
	a.window_end = s3_lte_window_extend(a.msg4_sf, a.window_end, sf, post_auth_window_ms,
					    post_auth_slack_ms, post_auth_cap_ms);
}

/* A reply for the oldest received SRB1 PDU (or the follow-up of the last one), once the transmitter is free. */
static void answer(struct rach_dl_state *dl, uint32_t sf)
{
	struct s3_lte_srb1_event ev = {0};
	struct s3_lte_nas_dl msg = {0};
	uint8_t auth = 0;
	size_t size = 0;
	int n = 0;

	if (a.cur != &a.tx || a.tx.submitted < a.tx.length) return;
	if (a.follow) {
		if (open_blocks(&a.tx) && sf < a.open_until) return;
		n = s3_softsim_srb1_followup(&ev, dl->reply, sizeof(dl->reply));
		a.follow = false;
	} else {
		uint8_t *pdu = s3_lte_srb1_rx_peek(&dl->rx, &size);

		if (pdu == NULL) return;
		n = s3_softsim_answer_srb1(pdu, size, &ev, &msg, &auth, dl->reply, sizeof(dl->reply));
		if (n == -EINPROGRESS) { /* remote SIM exchange: poll again next step */
			extend_window(sf);
			return;
		}
		/* Non-hot-path diagnostic: one event per received SRB1 PDU, including n<=0/parse errors that the
		 * DL ans line (n>0 || ev.nas || reject) would otherwise hide. -EINPROGRESS polls are skipped. */
		s3_lte_diag_answer(&evs, sf, n, ev.rrc, ev.check, ev.nas, ev.reply, msg.type,
				   ev.rrc == S3_LTE_RRC_DL_SECURITY_MODE_COMMAND, ev.eea, ev.eia,
				   ev.transaction);
		s3_lte_diag_protect(&evs, sf, n, msg.type, msg.security, msg.integrity, ev.check,
				    msg.cause);
		if (msg.type == S3_LTE_EMM_SECURITY_MODE_COMMAND && msg.security != 0)
			s3_lte_diag_smc(&evs, sf, msg.eea, msg.eia, msg.imeisv_request, msg.smc_ksi,
					msg.security, msg.replayed_eea, msg.replayed_eia);
		/* Plaintext reject (security 0) or an integrity-verified protected reject only: type 1/3 parse
		 * inner msg.type before MAC verification, and a tampered reject must not be terminal/ev32. */
		const bool reject = s3_lte_nas_reject_verified(&msg);

		if (n > 0 || ev.nas || reject) {
			sdr_console_printf("DL ans n=%d rrc=%d type=%u reply=%u follow=%u cause=%u sf=%u\n", n,
					   ev.rrc, (unsigned)msg.type, (unsigned)ev.reply,
					   (unsigned)ev.followup, (unsigned)msg.cause, (unsigned)sf);
			if (reject) {
				ev_add(32, (unsigned)msg.type, (unsigned)msg.cause, (unsigned)ev.reply);
				a.rejected = true;
			}
		}
		s3_lte_srb1_rx_pop(&dl->rx);
		a.follow = n > 0 && ev.followup != S3_LTE_REPLY_NONE;
		a.released |= ev.rrc == S3_LTE_RRC_DL_CONNECTION_RELEASE;
	}
	if (n <= 0) return;
	/* A repeated ESM Information Request is a T3489 retry, not proof the previous protected response
	 * arrived. Preserve any unacknowledged earlier SDU (and its original RLC SN/bytes) rather than
	 * force-crediting it; genuine replies keep the existing delivery credit. */
	const bool repeated_esm = ev.reply == S3_LTE_REPLY_ESM_INFO_RESPONSE &&
				  a.last_reply == S3_LTE_REPLY_ESM_INFO_RESPONSE;
	if (!repeated_esm || !s3_lte_srb1_ack_pending(&a.tx))
		(void)s3_lte_srb1_delivered(&a.tx);
	const int queued = s3_lte_srb1_queue_copy(&a.tx, dl->sdu, sizeof(dl->sdu), dl->reply, (size_t)n);
	if (queued == 0) a.last_reply = ev.reply;
	if (ev.reply == S3_LTE_REPLY_NAS_SMC_COMPLETE || ev.reply == S3_LTE_REPLY_RRC_SMC_COMPLETE) {
		const bool nas_smc = ev.reply == S3_LTE_REPLY_NAS_SMC_COMPLETE;

		s3_lte_diag_smc_reply(&evs, sf, queued == 0 ? (unsigned)n : 0, a.tx.next_sequence,
				      nas_smc ? msg.eea : ev.eea, nas_smc ? msg.eia : ev.eia,
				      nas_smc ? msg.imeisv_request : 0);
	}
	(void)queued;
	if (queued == 0) a.reply_window = true;
	memset(dl->reply, 0, sizeof(dl->reply));
	if (ev.reply == S3_LTE_REPLY_AUTH_RESPONSE) reach(st_auth);
	if (ev.reply == S3_LTE_REPLY_NAS_SMC_COMPLETE || ev.reply == S3_LTE_REPLY_RRC_SMC_COMPLETE)
		reach(st_security);
	if (ev.reply == S3_LTE_REPLY_RECONFIG_COMPLETE) reach(st_bearer); /* the Attach Accept is in: address known */
	if (a.stage >= st_auth) {
		extend_window(sf);
		ul_reacquire();
	}
}

/* One received transport block. True when it carries a timing advance command. */
static bool dl_mac(struct rach_dl_state *dl, uint32_t sf, int length)
{
	struct s3_lte_srb1_rx_result r = {.sn = -1, .ta = -1};
	const unsigned pdus_before = dl->rx.pdus;
	const int rxrc = s3_lte_srb1_rx_mac(&dl->rx, dl->tb, (size_t)length, &r);
	const int dns = s3_softsim_udp_rx_mac(dl->tb, (size_t)length, sf - a.msg4_sf);

	/* Non-hot-path diagnostic per PDSCH: length, MAC/SRB1 kind, TA, RX result and RLC result, then STATUS detail. */
	ev_add(33, sf, ((unsigned)length & 0xffU) | ((unsigned)(r.kind & 3U) << 8) |
		       (r.ta >= 0 ? 0x400U : 0U),
	       ((unsigned)(uint8_t)rxrc) | ((unsigned)(uint8_t)r.rlc << 8));
	if (r.kind == S3_LTE_SRB1_RX_STATUS)
		ev_add(34, sf, ((unsigned)(r.sn >= 0 ? r.sn & 0x3ff : 0x3ff)) |
			       (((unsigned)r.nacks & 0x3fU) << 10),
		       ((unsigned)(r.nack_sn >= 0 ? r.nack_sn & 0x3ff : 0x3ff)) |
			       (r.ta >= 0 ? 0x400U : 0U));
	if (r.kind == S3_LTE_SRB1_RX_DATA) {
		ev_add(39, sf, ((unsigned)r.rlc_sn & 0x3ffU) | (r.rlc_segment ? 0x400U : 0U) |
			       (r.rlc_lsf ? 0x800U : 0U) | (r.rlc_poll ? 0x1000U : 0U) |
			       (((unsigned)r.rlc_reason & 7U) << 13),
		       ((unsigned)r.rlc_vr & 0x3ffU) | (((unsigned)r.rlc_fi & 3U) << 10) |
			       (r.rlc > 0 ? 0x1000U : 0U) | (r.rlc_held ? 0x2000U : 0U));
		ev_add(40, sf, (unsigned)r.rlc_so & 0x7fffU,
		       r.rlc_held ? (unsigned)r.rlc_held : (unsigned)r.rlc_seg_so);
	}
	if (dl->rx.pdus > pdus_before && (a.cur != &a.tx || a.tx.submitted < a.tx.length))
		ev_add(42, sf, ((unsigned)a.tx.submitted & 0xffU) |
			       (((unsigned)a.tx.length & 0xffU) << 8),
		       (a.cur != &a.tx ? 1U : 0U) | ((a.tx.submitted < a.tx.length ? 1U : 0U) << 1));

	if (r.ta >= 0) a.ta = CLAMP(a.ta + r.ta - 31, 0, 1282);
	if (r.kind != S3_LTE_SRB1_RX_NONE) {
		reach(st_complete); /* SRB1 traffic: the eNB has our SetupComplete */
		a.setup_real = true;
	}
	if (r.kind == S3_LTE_SRB1_RX_STATUS && r.rlc == 0 && r.nacks == 0 && r.sn == (int)a.tx.next_sequence &&
	    a.tx.submitted == a.tx.length) {
		(void)s3_lte_srb1_delivered(&a.tx);
	}
	struct s3_lte_dl_mac mac;
	const int sdus = s3_lte_dl_mac_demux(dl->tb, (size_t)length, &mac);

	for (int i = 0; i < sdus; i++) {
		const struct s3_lte_dl_sdu *sdu = &mac.sdu[i];

		if (sdu->lcid != 2U || sdu->size < 2U || !(sdu->bytes[0] & 0x80U)) continue; /* an AMD PDU on SRB2 */
		const uint16_t sn = (uint16_t)((sdu->bytes[0] & 3U) << 8 | sdu->bytes[1]);

		a.srb2_pdus++;
		if (a.srb2_pdus == 1U || ((sn + 1U - a.srb2_next) & 1023U) < 512U) a.srb2_next = (sn + 1U) & 1023U;
		a.srb2_poll |= (sdu->bytes[0] & 0x20U) != 0U;
	}
	if (dns == 1) reach(st_reply);
	return r.ta >= 0;
}

/* The PUSCH on a TA command copy: pending data or padding, 3 PRB at the last grant's MCS, carrying the
 * HARQ-ACK. */
static void ta_row(uint32_t t)
{
	struct lte20_ul_grant pred;
	int ret;

	a.ta_row_at = t;
	a.cur->pad = true;
	ret = ul_stage(t + 4U, &pred);
	if (ret == 0) ret = ul_look(t);
	a.cur->pad = false;
	s3_lte_srb1_drop_padding(a.cur);
	if (ret == 1) a.ta_fired_at = t;
}

/* In a TA command's window until a copy is seen: control looks back to back (3-4 ms apart; copies 8 ms). */
static void ta_step(void)
{
	const struct lte20_request req = {.rnti = a.rnti, .want = LTE20_WANT_DL | LTE20_WANT_UL | LTE20_WANT_FAST};
	struct lte20_control c;
	struct esp_sdr_rx_span span;
	int start;
	const uint32_t sf = sf_after(600);

	st.on = false;
	msg3_real_stage_cancel();
	/* No frame is staged: three control symbols (a quarter of the subframes have them). */
	const int ret = control_look(sf, LTE20_CTRL_SAMPLES, &req, &c, &span, &start);
	const bool seen = ret == 0 && c.dl_found && c.dl.tbs == ta_tbs;

	if (ret == 0 && c.ul_found) (void)ul_on_grant(sf, &c.ul);
	if (ret == 0 && c.order) a.order_at = sf;
	if (ret == 0 && c.dl_found) a.heard = sf;
	if (ret == 0 && c.dl_found && !seen) a.dl_aim = sf + copy_sf; /* another block: its next copy */
	if (!seen) {
		if (ret == 0 || ret == -ENODATA) lte20_rx_track(&cell, sf, &span, start);
		return;
	}
	ta_sighted(sf, false);
}

/* Cheap DL control look: find a DL DCI for us and arm a full-subframe capture on its next HARQ copy. */
static void dl_look(void)
{
	/* After a genuine SetupComplete the wait is for the DL Auth Request: no UL grant search, faster capture stride. */
	const uint8_t want = LTE20_WANT_DL | LTE20_WANT_FAST |
			     ((a.setup_real && a.stage == st_complete) ? 0U : LTE20_WANT_UL);
	const struct lte20_request req = {.rnti = a.rnti, .want = want};
	struct lte20_control c;
	struct esp_sdr_rx_span span;
	int start = 0;
	uint32_t sf = sf_after(700);

	if (st.on) {
		msg3_real_stage_cancel();
		st.on = false;
	}
	/* Rotate the subframe residue mod 8: an even stride would cover only one parity of the DL HARQ grid.
	 * Post-auth sweep all eight residues so a reply scheduled on one DL HARQ process/residue cannot hide. */
	if (a.setup_real && a.stage >= st_auth) {
		const uint32_t want = (uint32_t)a.n_dl_cap & 7U;

		sf += (want - (sf & 7U)) & 7U;
	} else if (a.last_dl != 0U && sf > a.last_dl && ((sf - a.last_dl) & 1U) == 0U) {
		sf++;
	}
	a.last_dl = sf;
	a.n_dl_cap++;
	const int ret = control_look(sf, ctrl3_samples, &req, &c, &span, &start);

	if (ret == 0 || ret == -ENODATA) look_track(sf, &span, start, false);
	if (ret != 0) {
		a.n_dl_err++;
		return;
	}
	a.n_dl_ok++;
	if (c.dl_crc) {
		a.n_dl_crc++;
		if (c.dl_crc & 6U) ev_add(24, sf, c.dl_crc, (unsigned)c.cfi);
	}
	if (c.ul_found) (void)ul_on_grant(sf, &c.ul);
	if (c.order) a.order_at = sf;
	if (!c.dl_found) return;
	a.n_dl_found++;
	ev_add(21, sf, (unsigned)c.dl.format | (unsigned)c.dl.cce << 4,
	       (unsigned)c.dl.mcs | (unsigned)c.dl.nprb << 8);
	a.heard = sf;
	if (c.dl.mcs < 29U) {
		const unsigned h = c.dl.harq & 7U;

		a.dl_tbs[h] = c.dl.tbs;
		a.dl_tbs_sf[h] = sf;
	}
	if (a.dl_aim == 0U) a.dl_aim = sf + copy_sf;
}

static void dl_step(struct rach_dl_state *dl)
{
	const struct lte20_request req = {.rnti = a.rnti, .want = LTE20_WANT_DL | LTE20_WANT_FAST};
	struct lte20_control c;
	struct esp_sdr_rx_span span;
	int start = 0;
	uint32_t sf = sf_after(1000);
	const bool watch = a.q_end != 0U;

	if (a.dl_aim != 0U && a.dl_aim < sf)
		a.dl_aim = s3_lte_aim_next(a.dl_aim, sf, copy_sf);
	if (a.dl_aim >= sf && a.dl_aim < sf + copy_sf) {
		sf = a.dl_aim; /* a copy of a block a control look saw */
	} else if (watch) {
		const unsigned want = watch_phase + a.w_phase++ % watch_phases;

		sf += (want + 2U * copy_sf - (sf - a.last_fire) % copy_sf) % copy_sf;
		if (a.dl_turns != 0U) a.dl_turns--;
	} else if (((sf - a.last_dl) & 1U) == 0U && sf - a.last_dl < 16U) {
		sf++; /* the eNB repeats a block every 8 ms: an odd step between captures meets one of the copies */
	}
	a.dl_aim = 0;
	a.last_dl = sf;
	if (st.on) {
		msg3_real_stage_cancel();
		st.on = false;
	}
	a.n_dl_cap++;
	int ret = lte20_rx_capture(&cell, sf, true, &span, &start);

	if (ret == 0) ret = lte20_control(&span, start, sf % 10U, &req, &c);
	if (ret != 0) {
		a.n_dl_err++;
		return;
	}
	a.n_dl_ok++;
	if (c.dl_crc) {
		a.n_dl_crc++;
		if (c.dl_crc & 6U) ev_add(24, sf, c.dl_crc, (unsigned)c.cfi);
	}
	if (c.ul_found) (void)ul_on_grant(sf, &c.ul);
	if (c.order) a.order_at = sf;
	if (!c.dl_found) return;
	a.n_dl_found++;
	struct lte20_dl_grant g = c.dl;
	ev_add(15, sf, (unsigned)g.mcs | (unsigned)g.nprb << 8,
	       (unsigned)g.format | (unsigned)g.harq << 4 | (unsigned)g.ndi << 7 |
	       (unsigned)g.rv << 8 | (unsigned)g.unsupported << 10 | (unsigned)g.precoding << 11);
	ev_add(20, sf, g.tbs, (unsigned)g.cce | (unsigned)g.aggregation << 8);
	const unsigned h = g.harq & 7U;

	a.heard = sf;
	if (g.mcs >= 29U) {
		g.tbs = sf < a.dl_tbs_sf[h] + 40U ? a.dl_tbs[h] : 0U; /* an older size would make a decode that can only fail */
		g.modulation = (uint8_t)(2U * (g.mcs - 28U));
	} else {
		a.dl_tbs[h] = g.tbs;
		a.dl_tbs_sf[h] = sf;
	}
	if (a.dl_ndi[h] == g.ndi && (uint16_t)(sf - a.msg4_sf) - a.dl_ndi_sf[h] < 40U) { /* a fresh copy of a block we have */
		return;
	}
	const int length = g.unsupported || g.tbs == 0U ? -ENOTSUP :
			   lte20_pdsch(&span, start, sf % 10U, &c, &g, dl->tb, sizeof(dl->tb));
	if (length > 0) a.n_dl_pdsch++;

	if (length <= 0) {
		const uint32_t soon = sf_after(1000);

		/* The eNB resends the block 8 ms on (5 copies): the next copy that can still be captured. */
		for (uint32_t n = sf + copy_sf; n <= sf + 4U * copy_sf && a.dl_aim == 0U; n += copy_sf) {
			if (n >= soon) a.dl_aim = n;
		}
		if (g.tbs == ta_tbs && sf + ta_span_sf >= ta_near(sf) && sf <= ta_near(sf) + ta_span_sf) ta_sighted(sf, false);
		return;
	}
	a.dl_ndi[h] = g.ndi;
	a.dl_ndi_sf[h] = (uint16_t)(sf - a.msg4_sf);
	/* No HARQ-ACK on the PUCCH: it cost ~30 ms of captures per block and drew 16QAM/64QAM blocks that fail in the
	 * cable's precoder null. */
	if (dl_mac(dl, sf, length)) ta_sighted(sf, true);
}

/* The DNS query on the default bearer, once the Attach Complete has gone. */
static void dns_start(uint32_t sf)
{
	const uint8_t *pdu = NULL;
	const struct s3_lte_bearer *bearer = s3_softsim_bearer();

	if (a.stage >= st_dns || a.dns_active || bearer == NULL || a.follow || a.cur != &a.tx ||
	    a.tx.submitted < a.tx.length || (open_blocks(&a.tx) && sf < a.open_until)) {
		return;
	}
	reach(st_bearer);
	int n = s3_softsim_udp_query(&pdu);

	a.dns_build = (int8_t)MAX(MIN(n, 127), -127);
	a.dns_queue = 0;
	if (n > 0) {
		struct s3_lte_srb1_tx *tx = &s3_softsim_udp()->tx;
		const int queued = s3_lte_srb1_queue(tx, pdu, (size_t)n);

		a.dns_queue = (int8_t)MAX(MIN(queued, 127), -127);
		if (queued == 0) {
			s3_softsim_udp_resend_start();
			a.cur = tx;
			a.dns_active = true;
			if (a.stage >= st_auth) ul_reacquire();
			ev_add(48, sf, (unsigned)n & 0xffffU, 0);
		} else {
			ev_add(48, sf, (unsigned)n & 0xffffU, (unsigned)queued & 0xffU);
		}
	} else {
		ev_add(48, sf, 0, (unsigned)(-n) & 0xffU);
	}
}

/* Our RLC STATUS for the downlink, when the eNB polled. */
static void status(struct rach_dl_state *dl, uint32_t sf)
{
	uint8_t pdu[S3_LTE_SRB1_CONTROL_BYTES];

	if (dl->rx.rlc.status_needed && !a.tx.control_pending) {
		const int n = s3_lte_rlc_am_status(&dl->rx.rlc, pdu, sizeof(pdu));

		if (n > 0 && s3_lte_srb1_control(&a.tx, pdu, (size_t)n) == 0) {
			struct s3_lte_rlc_status queued;

			dl->rx.rlc.status_needed = false;
			if (s3_lte_rlc_status_parse(pdu, (size_t)n, &queued) == 0)
				s3_lte_diag_status_queued(&evs, sf, queued.ack_sn, queued.nacks,
							  (unsigned)n, dl->rx.rlc.vr_h);
		}
	}
	if (a.srb2_poll && !a.srb2.control_pending) {
		const struct s3_lte_rlc_status ack = {.ack_sn = a.srb2_next};
		const int n = s3_lte_rlc_status_encode(&ack, pdu, sizeof(pdu));

		if (n > 0 && s3_lte_srb1_control(&a.srb2, pdu, (size_t)n) == 0) a.srb2_poll = false;
	}
	if (a.cur != &a.tx && a.cur != &a.srb2 && !a.cur->control_pending && s3_softsim_udp_status_due(sf - a.msg4_sf)) {
		const int n = s3_softsim_udp_status(pdu, sizeof(pdu));

		if (n > 0 && s3_lte_srb1_control(a.cur, pdu, (size_t)n) == 0) {
			s3_softsim_udp_status_sent(pdu, (size_t)n, sf - a.msg4_sf);
		}
	}
}

static int rach20(const uint8_t *ccch, uint8_t *block, size_t cap, struct esp_sdr_rar *rar,
		  uint32_t *msg3_sf);

/* The 10 MHz reply watch (s3_lte_up_watch) from the query fully sent: early NACK of the reply's SN, RLC resends
 * and polls; only the glue is here. The downlink goes first for dl_turns_query captures. */
static void extend_dns_window(uint32_t sf)
{
	uint32_t end = sf + post_dns_slack_ms;

	if (end > a.msg4_sf + post_dns_cap_ms) end = a.msg4_sf + post_dns_cap_ms;
	if (end > a.window_end) a.window_end = end;
}

static void reply_watch(uint32_t sf)
{
	struct s3_lte_up *up = s3_softsim_udp();
	struct s3_lte_srb1_tx *drb = &up->tx;
	const unsigned delta = sf - a.msg4_sf;

	if (!a.dns_active && a.stage != st_dns) return;
	if (a.stage < st_dns && drb->length != 0U && drb->submitted >= drb->length) reach(st_dns);
	if (a.q_end == 0U && drb->length != 0U && drb->submitted == drb->length &&
	    !(open_blocks(drb) && sf < a.open_until)) {
		a.q_end = (uint16_t)delta;
		a.dl_turns = dl_turns_query;
		extend_dns_window(sf);
		(void)s3_lte_up_watch(up, delta);
	}
	/* Its poll here, its early NACK in status(), its resends below. */
	if (a.q_end != 0U) (void)s3_lte_up_poll(up, delta);
	if (drb->retx != NULL && (drb->retx->queued != 0U) != drb->retx->armed) {
		s3_lte_srb1_resend_arm(drb, drb->retx->queued != 0U);
	}
}

/* The eNB stopped serving us (TA timer ran out; it sends PDCCH orders): a random access with our C-RNTI MAC CE
 * and a short BSR brings the connection back, as the 10 MHz knock. 0 when a DCI for us followed the Msg3. */
static int knock(struct rach_dl_state *dl)
{
	const struct lte20_request req = {.rnti = a.rnti, .want = LTE20_WANT_DL | LTE20_WANT_UL | LTE20_WANT_FAST};
	struct esp_sdr_rar rar = {0};
	struct lte20_control c;
	struct esp_sdr_rx_span span;
	int start;
	uint32_t msg3 = 0;
	uint8_t bsr;
	bool ta4 = false; /* the eNB's TA command seen at Msg3 + 4 (else it came at + 3) */
	bool ul_seen = false;

	(void)s3_lte_srb1_pending(a.cur, &bsr);
	const uint8_t marker[ESP_SDR_MSG3_CCCH_BYTES] = {S3_LTE_KNOCK_MARKER, (uint8_t)(a.rnti >> 8), (uint8_t)a.rnti, bsr};

	a.knocks++;
	a.last_knock_sf = sf_after(0);
	a.noseed = 0; /* a failed knock must not chain straight into another one */
	st.on = false;
	msg3_real_stage_cancel();
	int ret = rach20(marker, dl->tb, sizeof(dl->tb), &rar, &msg3);

	/* The answer mostly sits at Msg3 + 4: the first look there. */
	for (uint32_t sf = MAX(sf_after(600), msg3 + 4U); ret == 0 && sf < msg3 + 40U; sf = sf_after(600)) {
		ret = control_look(sf, LTE20_CTRL_SAMPLES, &req, &c, &span, &start);
		if (ret == 0 || ret == -ENODATA) lte20_rx_track(&cell, sf, &span, start);
		if (ret == 0 && (c.ul_found || c.dl_found)) {
			if (c.ul_found) ul_seen = ul_on_grant(sf, &c.ul);
			ta4 = c.dl_found && c.dl.tbs == ta_tbs && sf == msg3 + 4U;
			a.heard = sf;
			break;
		}
		ret = 0;
	}
	if (ret == 0 && a.heard < msg3) ret = -ENOMSG;
	if (ret != 0) return ret;
	/* Back: the RAR's timing, both transmitters' HARQ flushed (un-ACKed RLC data offered again). */
	a.revived++;
	a.noseed = 0;
	a.home &= 7U; /* the eNB may serve the new access on another process: learn it again */
	memset(a.votes, 0, sizeof(a.votes));
	a.ta = rar.timing_advance;
	s3_lte_srb1_knocked(&a.tx);
	s3_lte_srb1_knocked(&a.srb2);
	s3_softsim_udp_knocked();
	if (a.stage >= st_auth && ul_seen) {
		/* The access's answer was a grant: aim at the same process phase instead of spending the scan on it. */
		a.seeded = true;
		a.grid_residue = (uint8_t)(a.heard % 8U);
		a.next_row = a.heard + 8U;
		a.misses = 0;
		a.again = 0;
	} else {
		ul_reacquire(); /* the new access may serve us on another grid */
	}
	a.last_grant = a.heard;
	a.ta_ref = msg3 + (ta4 ? 4U : 3U); /* the command that comes with the answer */
	a.ta_seen_at = a.ta_fired_at = 0;
	return 0;
}

/* Before a knock: true when a DCI for us came in the last live_sf, or a listen (control looks) finds one now. */
static bool alive(void)
{
	const uint32_t until = sf_after(0) + live_sf;

	if (a.heard + live_sf > sf_after(0)) return true;
	for (const uint32_t was = a.heard; a.heard == was && sf_after(0) < until;) ta_step();
	return a.heard + live_sf > until;
}

static void session(struct rach_dl_state *dl, unsigned window_ms)
{
	a.window_end = a.msg4_sf + window_ms;
	for (;;) {
		const uint32_t sf = sf_after(0);

		if (a.reply_window && a.tx.length != 0U && a.tx.submitted >= a.tx.length) {
			extend_window(sf);
			a.reply_window = false;
		}
		if (sf >= a.window_end || a.released || a.rejected || a.stage == st_reply) {
			a.exit_reason = a.stage == st_reply ? 4U : a.rejected ? 3U : a.released ? 2U : 1U;
			break;
		}
		if (a.phich_sf != 0U) {
			const uint32_t dci_sf = a.phich_sf;

			a.phich_sf = 0U;
			phich_step(dci_sf);
			continue;
		}
		answer(dl, sf);
		dns_start(sf);
		status(dl, sf);
		reply_watch(sf);
		/* SRB1 first; the bearer's transmitter when SRB1 has nothing. */
		struct s3_lte_srb1_tx *drb = (a.stage >= st_dns || a.dns_active) ? &s3_softsim_udp()->tx : NULL;
		const bool srb = ul_owed(&a.tx);

		a.cur = pending(&a.srb2) > 0U ? &a.srb2 : srb || drb == NULL ? &a.tx : drb;
		const bool ul_work = ul_owed(a.cur);

		if (ul_work && !a.seeded) {
			ul_seed_step();
			if (!a.seeded) {
				dl_step(dl);
				continue;
			}
		}
		/* With uplink waiting, every second step still listens: the eNB drops the connection after ~0.5 s without an
		 * RLC STATUS. TA command first: a PUSCH on its copy, else listen in its window. */
		const uint32_t from = sf_after(stage_lead_us), target = ta_aim(from);
		const bool waiting_dl = a.stage < st_auth && a.tx.submitted >= a.tx.length;

		/* Knock on a PDCCH order, or after two SRs without a DCI 0 and a listen with no DCI for us. */
		const bool order = a.order_at > a.heard;
		/* During the post-auth SRB1 handshake (auth/security/bearer) stay on the scheduled UL/DL path even when
		 * grants are temporarily missing: a knock flushes SRB1 AND deafens the receiver for many subframes.
		 * Outside the handshake allow only a bounded, spaced knock (or a PDCCH order). */
		const bool handshake = a.stage >= st_auth && a.stage < st_dns;
		const bool srb1_busy = a.stage >= st_auth && a.cur == &a.tx && ul_owed(&a.tx);
		const bool knock_ok = order || (!handshake && !srb1_busy && sf >= a.last_knock_sf + knock_gap_sf);
		/* Knocks only after a genuine SetupComplete and once the session has an active UL exchange (Auth Response
		 * queued or the DNS query sent): never during the unconfirmed/long-latency DL Auth wait. */
		const bool due = knock_ok && a.setup_real && a.stage >= st_complete &&
				 (a.stage >= st_auth || a.q_end != 0U) && a.knocks < knock_max &&
				 sf > a.last_sr + sr_answer_sf &&
				 s3_lte_knock_due(a.revived, true, false, order ? 2U : a.noseed, 0, sf - a.msg4_sf,
						  a.window_end - a.msg4_sf);

		if (a.dl_aim != 0U && a.dl_aim < sf)
			a.dl_aim = s3_lte_aim_next(a.dl_aim, sf, copy_sf);
		if (due && !order && alive()) {
			a.noseed = 0; /* alive: two more SRs before the next knock */
		} else if (due) {
			(void)knock(dl);
		} else if (a.dl_aim >= sf && a.dl_aim < sf + copy_sf) {
			dl_step(dl); /* a control look saw this block: never let an UL step starve its capture */
		} else if (target != 0U && target <= from + 2U && !cqi_occasion(target + 4U)) {
			ta_row(target);
		} else if (target != 0U && target < from + 8U) {
			sdr_sleep_us(500); /* a look would pass the time to stage it */
		} else if ((target != 0U && target < from + ta_wait_sf) || ta_listen(sf)) {
			ta_step();
		} else {
			const unsigned turn = a.turn++;
			const bool ul_turn = waiting_dl ? (turn & 3U) == 3U : (turn & 3U) != 3U;

			if (a.dl_turns == 0U && ul_work && ul_turn) {
				ul_step(target != 0U ? target - 19U : UINT32_MAX);
			} else {
				dl_look();
			}
		}
		if (a.stage < st_complete && a.tx.submitted == a.tx.length && a.tx.confirmed == a.tx.length) {
			reach(st_complete);
		}
	}
}

/* PRACH, RAR and the Msg3 (MAC PDU from ccch). 0 with *rar and the Msg3's subframe in *msg3_sf. */
static int rach20(const uint8_t *ccch, uint8_t *block, size_t cap, struct esp_sdr_rar *rar,
		  uint32_t *msg3_sf)
{
	static const uint8_t redundancy[] = {0, 2, 3, 1};
	struct lte20_control control = {0};
	struct esp_sdr_rar rars[4];
	const float prach_cfo = lte20_ul_cfo_hz(cell.cfo_hz, a.rest.dl_hz, a.rest.prach_hz);
	const uint32_t prach_sf = lte20_rx_next(&cell, 10, 1, 70000);
	const uint32_t prach_cycle = (uint32_t)lte20_rx_cycle(&cell, prach_sf);
	int ret = lte20_prach_send(rapid, LTE20_PRACH_RB, prach_cfo, prach_cycle);

	if (ret != 0) return ret;
	const uint32_t rar_sf = prach_sf + 4U;
	const int length = lte20_rx_block(&cell, rar_sf, 2, block, cap, &control);
	const int count = length > 0 ? esp_sdr_rar_parse(block, (size_t)length, rars, 4) : 0;
	int found = -1;
	for (int i = 0; i < count; i++) {
		if (rars[i].rapid == rapid) found = i;
	}
	if (found < 0) return length > 0 ? -EBADMSG : -ENOMSG;
	*rar = rars[found];
	const unsigned riv = (rar->ul_grant >> 9) & 1023U, mcs = (rar->ul_grant >> 5) & 15U, delay = (rar->ul_grant >> 1) & 1U;
	uint32_t rb_start = 0, rb_count = 0;
	unsigned render_rb = 0, k;
	int shift = 0;
	uint32_t tx_sf = 0;

	ret = riv_to_rb(riv, (uint32_t)CELL_PRB, &rb_start, &rb_count) ? -EINVAL : lte20_pusch_map(rb_start, rb_count, &render_rb, &shift);
	for (k = 0; ret == 0 && k < ARRAY_SIZE(redundancy); k++) {
		tx_sf = rar_sf + 6U + delay + 8U * k;
		if ((int64_t)(lte20_rx_cycle(&cell, tx_sf) - sdr_cycles64()) > 8400 * (int64_t)cycles_per_us) break;
	}
	if (ret == 0 && k == ARRAY_SIZE(redundancy)) ret = -ETIME;
	if (ret == 0) {
		const struct esp_sdr_pusch_allocation grant = {
			.rnti = rar->temp_crnti, .rb_start = render_rb, .rb_count = rb_count, .mcs = mcs,
			.slot = 2U * (tx_sf % 10U), .pci = LTE20_PCI, .bandwidth_prbs = LTE20_RENDER_PRB, .rv = redundancy[k],
		};

		ret = msg3_real_encode_request(&grant, ccch);
		if (ret == 0) ret = msg3_real_stage_begin(a.ul_cfo);
		if (ret == 0) ret = msg3_real_stage_finish();
		if (ret == 0 && shift != 0) ret = msg3_real_stage_shift_rb(shift);
	}
	if (ret == 0) {
		const uint32_t target = (uint32_t)lte20_rx_cycle(&cell, tx_sf) -
					(uint32_t)(rar->timing_advance * 125U);
		const uint32_t settle = esp_sdr_retune_settle_us();

		esp_sdr_fastlock_set_settle(MIN(settle, 125U));
		lte20_set_fofs(LTE20_UL_KHZ);
		ret = (int32_t)(target - sdr_cycles32()) > 0 ? msg3_real_fire_staged_at(target, LTE20_UL_MHZ) : -ETIME;
		esp_sdr_fastlock_set_settle(settle);
		lte20_set_fofs(LTE20_DL_KHZ);
		(void)esp_sdr_set_freq(LTE20_DL_MHZ);
	}
	*msg3_sf = tx_sf;
	return ret;
}

/* Random access up to the Msg4. 0 with a.rnti, a.ta, a.msg4_sf and the setup's config. */
static int access20(uint8_t *block, size_t cap)
{
	struct lte20_control control = {0};
	struct esp_sdr_rar rar = {0};
	uint8_t ccch[ESP_SDR_MSG3_CCCH_BYTES], random_id[5];
	uint32_t tx_sf = 0;
	int length, ret = lte20_rx_sync(&cell);
	const int32_t sync_base_ppb = xtal_ppb;

	/* No sync: if PSS/SSS locked with a CFO (MIB failed), steer the crystal by it; else try +-800 ppb. */
	for (int tries = 0; ret != 0 && tries < 12; tries++) {
		xtal_ppb = s3_lte_sync_retry_ppb(sync_base_ppb, tries, cell.cfo_hz, xtal_ppb, LTE20_DL_KHZ);
		ret = radio_prepare(&a.rest);
		if (ret == 0) ret = lte20_rx_tune();
		if (ret == 0) ret = lte20_rx_sync(&cell);
	}
	/* The receiver removes CFO per symbol only (2 kHz costs ~5 dB CRS SNR), so the crystal correction follows the
	 * cell (PLL step 1.4 kHz at 2.6 GHz). */
	if (ret == 0 && fabsf(cell.cfo_hz) > cfo_steer_hz) {
		xtal_ppb = s3_lte_sync_steer_ppb(xtal_ppb, cell.cfo_hz, LTE20_DL_KHZ);
		ret = radio_prepare(&a.rest);
		if (ret == 0) ret = lte20_rx_tune();
		if (ret == 0) ret = lte20_rx_sync(&cell);
	}
	xtal_ppb = s3_lte_sync_finish_ppb(sync_base_ppb, xtal_ppb, ret);
	if (ret != 0) return ret;
	{
		/* Calibrate the control capture timing before random access, so the Msg4 ACK look is not a wide search. */
		struct esp_sdr_rx_span cspan;
		int cstart;

		int cal_ret = -ETIME;

		for (unsigned k = 0; k < 8U && !cell.cal_known[0]; k++) {
			cal_ret = lte20_rx_capture(&cell, sf_after(2000), false, &cspan, &cstart);
		}
		if (!cell.cal_known[0]) {
			sdr_console_printf("CAL err=%d\n", cal_ret);
			return -ENOLCK;
		}
	}
	{
		/* Decode SIB1 once here: validates the 40 MS/s receive/PDSCH chain and calibrates the full-subframe timing. */
		const uint32_t sib_sf = lte20_rx_next(&cell, 20, (cell.sfn0 & 1U) * 10U + 5U, 20000);
		struct lte20_control sc = {0};
		uint8_t sib[320];
		const int sib_len = lte20_rx_block(&cell, sib_sf, 0xffff, sib, sizeof(sib), &sc);
		struct esp_sdr_sib1_cell si = {0};
		const int parse = sib_len > 0 ? esp_sdr_sib1_parse(sib, (size_t)sib_len, &si) : -1;

		(void)parse;
		(void)si;
	}
	uint32_t seed[2];

	a.ul_cfo = lte20_ul_cfo_hz(cell.cfo_hz, a.rest.dl_hz, a.rest.ul_hz);
	sdr_random_fill(seed, sizeof(seed));
	memcpy(random_id, seed, sizeof(random_id));
	esp_sdr_msg3_request(ccch, random_id);
	reach(st_prach);
	ret = rach20(ccch, block, cap, &rar, &tx_sf);
	if (rar.temp_crnti == 0U) return ret != 0 ? ret : -ENOMSG;
	reach(st_rar);
	a.rnti = rar.temp_crnti;
	a.ta = rar.timing_advance;
	if (ret != 0) return ret;
	reach(st_msg3);
	/* Msg4: observed on the fixed subframe phase (tx_sf + 7) mod 8, repeated every 8 ms. Poll that phase; if it
	 * does not show, sweep all eight phases once. */
	int matched = 0, setup = -1;
	const uint32_t m4_phase = (tx_sf + 7U) & 7U;
	for (unsigned pass = 0; pass < 2U && !matched; pass++) {
		const unsigned nph = pass == 0 ? 1U : 8U;
		const unsigned reps = pass == 0 ? 12U : 1U;
		for (unsigned rep = 0; rep < reps && !matched; rep++) {
			for (unsigned j = 0; j < nph && !matched; j++) {
				const unsigned ph = pass == 0 ? m4_phase : j;
				const uint32_t at = lte20_rx_next(&cell, 8U, ph, 1500);

				length = lte20_rx_block(&cell, at, a.rnti, block, cap, &control);
				if (length > 0) {
					const int m = esp_sdr_msg4_matches_request(block, (size_t)length, ccch);
					setup = m == 1 ? esp_sdr_msg4_setup_request(block, (size_t)length, ccch, &a.sr) : -1;
					if (setup == 1) {
						a.msg4_sf = at;
						if (a.sr.ta_present)
							a.ta = CLAMP(a.ta + (int)a.sr.ta_command - 31, 0, 1282);
						matched = 1;
						reach(st_msg4);
						break;
					}
				}
			}
		}
	}
	if (!matched) return -ENOMSG;
	/* Msg4 PUCCH ACK deferred: its 4.3 ms stage missed the retx+4 window (-ETIME); eNB accepts SetupComplete
	 * without it. Kept unverified (ack=0/0). */
	return 0;
}

/* One row per attempt (ret= and stage= for the collect script), and the address when there is one. */
static void report(unsigned attempt, int ret)
{
	const struct s3_lte_bearer *bearer = s3_softsim_bearer();

	con_print("a20: attempt %u ret=%d stage=%s rnti=0x%04x cfo=%d ppb=%d ul=%u skip=%u serr=%u ferr=%u last=%u/%u/%u+%u sr=%u/%u ack=%u/%u seed=%u",
		  attempt, ret, a.rejected ? "rejected" : stage_names[a.stage], a.rnti, (int)cell.cfo_hz, (int)xtal_ppb, a.n_ul_fire,
		  a.n_ul_skip, a.n_stage_err, a.n_fire_err, (unsigned)a.last_fire_sf, (unsigned)a.last_fire_size,
		  (unsigned)a.last_fire_mcs, (unsigned)a.last_fire_nprb, (unsigned)a.n_sr_ok, (unsigned)a.n_sr,
		  (unsigned)a.n_ack_ok, (unsigned)a.n_ack_try, (unsigned)a.n_seed);
	con_print("a20: dl cap=%u ok=%u err=%u crc=%u found=%u pdsch=%u tx len=%u sub=%u ack=%u conf=%u tm_raw=%u real=%u kn=%u", a.n_dl_cap,
		  a.n_dl_ok, a.n_dl_err, a.n_dl_crc, a.n_dl_found, a.n_dl_pdsch, (unsigned)a.tx.length, (unsigned)a.tx.submitted,
		  (unsigned)a.tx.acknowledged, (unsigned)a.tx.confirmed, (unsigned)a.sr.transmission_mode, (unsigned)a.setup_real, (unsigned)a.knocks);
	con_print("a20: phich ack=%u nack=%u unread=%u", a.n_phich_ack, a.n_phich_nack, a.n_phich_unread);
	for (unsigned i = 0; i < evs.count; i++) {
		const struct s3_lte_diag_event *e = s3_lte_evring_at(&evs, i);

		if (e != NULL) con_print("a20: ev %u %u %u %u", e->kind, e->a, e->b, e->c);
	}
	if (a.stage >= st_bearer && bearer != NULL) {
		con_print("a20: bearer ip=%u.%u.%u.%u dns=%u.%u.%u.%u", bearer->ipv4[0], bearer->ipv4[1], bearer->ipv4[2],
			  bearer->ipv4[3], bearer->dns[0], bearer->dns[1], bearer->dns[2], bearer->dns[3]);
	}
	if (a.stage >= st_dns || a.dns_active) {
		const struct s3_lte_up *up = s3_softsim_udp();

		con_print("a20: dns drb=%u lcid=%u state=%u build=%d queue=%d tx=%u/%u ack=%u conf=%u q_end=%u err=%d win=%u rx=%u status=%u retxq=%u exit=%u",
			  (unsigned)up->bearer + 1U, (unsigned)up->lcid, (unsigned)up->state,
			  (int)a.dns_build, (int)a.dns_queue, (unsigned)up->tx.length,
			  (unsigned)up->tx.submitted, (unsigned)up->tx.acknowledged,
			  (unsigned)up->tx.confirmed, (unsigned)a.q_end, (int)up->reply.error,
			  (unsigned)a.window_end, (unsigned)up->rx.pdus, (unsigned)up->status_pdus,
			  (unsigned)up->retx.queued, (unsigned)a.exit_reason);
	}
}

/* n attempts, each: radio set-up, sync, random access, attach, bearer, DNS query, until the reply or window_ms
 * after the Msg4. Then the funnel line. */
void a20_attach(unsigned attempts, int gain, unsigned window_ms)
{
	unsigned reached[st_count] = {0};
	unsigned tried = 0, rejected = 0;
	rar_try = 0;
	struct rach_dl_state *dl = lte_ue_get()->dl_state;

#ifndef CONFIG_MHZ20_ALLOW_TX
	con_print("a20 attach refused: transmit not allowed (menuconfig: mhz20, MHZ20_ALLOW_TX)");
	return;
#endif
	if (!s3_softsim_loaded()) {
		con_print("a20 attach: no SIM profile loaded");
		return;
	}
	for (unsigned i = 0; i < attempts; i++) {
		tried++;
		memset(&a, 0, sizeof(a));
		memset(a.dmrs_map, 0xff, sizeof(a.dmrs_map));
		a.phich_sf = 0U;
		memset(&st, 0, sizeof(st));
		s3_lte_evring_clear(&evs);
		memset(&dl->rx, 0, sizeof(dl->rx));
		memset(a.dl_ndi, 0xff, sizeof(a.dl_ndi));
		a.cur = &a.tx;
		a.srb2.lcid = 2;
		int ret = lte_phy_mem_init();

		if (ret == 0) ret = radio_prepare(&a.rest);
		if (ret == 0) ret = lte20_rx_tune();
		(void)esp_sdr_tx_set_gain(gain);
		if (ret == 0) ret = access20(dl->tb, sizeof(dl->tb));
		if (ret == 0) {
			const int size = s3_softsim_prepare_attach(a.sr.transaction, true, a.pdcp, sizeof(a.pdcp));

			ret = size < 0 ? size : 0;
			a.tx = (struct s3_lte_srb1_tx){.pdcp = a.pdcp, .length = (size_t)MAX(size, 0), .report_buffer = true,
						       .logical_channel_group = a.sr.srb1_lcg};
			a.srb2.logical_channel_group = a.sr.srb1_lcg;
			a.last_grant = a.msg4_sf;
			a.heard = a.msg4_sf;
			a.next_row = a.msg4_sf + 2U;
			a.window_end = a.msg4_sf + window_ms;
			a.grid_residue = 8U;
		}
		if (ret == 0) session(dl, window_ms);
		(void)esp_sdr_tx_set_gain(0);
		msg3_real_stage_cancel();
		reached[a.stage]++;
		report(i, ret);
		if (a.rejected) rejected++;
		sdr_sleep_ms(300);
		if (a.rejected) break; /* terminal NAS reject: do not hammer this cell/TA */
	}
	/* The funnel: attempts that reached each stage or a later one, and terminal rejects. */
	char line[192];
	int used = 0;

	for (unsigned s = st_prach; s < st_count; s++) {
		unsigned n = 0;

		for (unsigned k = s; k < st_count; k++) n += reached[k];
		used += snprintf(&line[used], sizeof(line) - (size_t)used, " %s=%u", stage_names[s], n);
	}
	used += snprintf(&line[used], sizeof(line) - (size_t)used, " rejected=%u", rejected);
	con_print("a20: funnel attempts=%u%s", tried, line);
}
