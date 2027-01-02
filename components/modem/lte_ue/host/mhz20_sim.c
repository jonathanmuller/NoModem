/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host simulation of the 20 MHz phone: the real lte_ue_20.c, lte20_rx.c (the cell's clock) and lte20_ul.c
 * against a cell in simulated time (cell_sim.h) with the tower's core behind it. Models: lte20_refine, lte20_control and
 * lte20_pdsch; the search finds a real PSS and SSS (cell_scan's synth.c). The cell does what the lab's 20 MHz cell was seen
 * to do: grants on one subframe of eight, small until a BSR, then nearly every subframe for 40 ms; a missed block asked for
 * again by a DCI with the same NDI after a PHICH ACK; every downlink block five times, 8 ms apart; the bearer's answer first
 * as one byte with a poll; a NAS message on SRB2 until our STATUS; timing advance commands, without their ACK PDCCH orders.
 * Usage: mhz20_sim [-v] [-<case>] [runs]. A run: sign-ins (lte_ue_hold) in a new process until its packets came through, 12 at
 * most. The packets: DNS queries, or with a server behind the core (host_*) UDP and TCP. */
#include "cell_sim.h"

#include "cell_search.h"
#include "lte20_priv.h"
#include "tower_dl.h"

/* mhz20_sim links without lte20_front.c (under --unresolved-symbols=ignore-all). */
int l20_nprb = LTE20_NPRB;
void l20_bins(void) {}


/* ---- the cell ---- */
static struct {
	int home;		/* the grants' subframe mod 8 */
	long burst;		/* grants on every subframe until then */
	struct { uint8_t nprb, mcs, rb; bool again; } g[8];	/* the process's last grant; again: its block is wanted again */
	bool asked, small;	/* no block since the Msg4 or the SR; the first grants (150 ms) then come with 1 PRB */
	long asked_at;
	long srb2_at, srb2_end;	/* the NAS message on SRB2: its first copy, its last chance (0: none, or answered) */
	bool was_read;		/* the block on air */
	int open;		/* the last downlink block asked for a STATUS: repeats left (t-PollRetransmit) */
	bool split_done, gone;	/* the bearer's answer went as one byte; the cell let the phone go */
	long order;
	long cqi_at;		/* the next request for a CQI report */
	long user;		/* the last block with user data, up or down */
	long dead;		/* the bearer is lost from then on, 0: never */
	int sn;			/* cfg.lab: the bearer's packet without an answer (0: none, else its number + 1) */
	bool rep[8];		/* cfg.lab: the block of this process was refused by a PUSCH */
	/* cfg.lab, on HARQ processes of their own (4 and 2): the Reconfiguration after a knock, the polls of the bearer's packet; left: how often still */
	struct extra { uint8_t mac[41], size; int sn, left; long from, next; bool acked; } re, poll;
	bool more;		/* cfg.lab: by the phone's last report it has data: a grant every 50 ms until a report of 0 */
	long again_at;		/* the next of these */
	bool named;		/* cfg.lab: a STATUS asked for the packet */
} w;
static uint32_t grants;
enum { polls_max = 30 };	/* then the bearer is dead, both ways (maxRetxThreshold) */
static struct s3_lte_ded place = {.n = 1};	/* cfg.lab: the requests' place, given anew after every knock: every 5 ms or every 80 */
/* cfg.lab: an empty RRCConnectionReconfiguration on SRB1, beside whatever the core sends. */
static void reconfigure(long n)
{
	uint8_t pdu[9] = {0};
	struct tower_bearer *rb = &link_.rb[0];
	if (link_.state != TOWER_ATTACH_ACTIVE || w.re.left) return;
	w.re.sn = rb->tx_sn;
	pdu[0] = (uint8_t)(0xa0 | rb->tx_sn >> 8);
	pdu[1] = (uint8_t)rb->tx_sn;
	pdu[2] = rb->dl_count & 31;
	pdu[3] = 4 << 3 | (link_.txn & 3) << 1;
	in_cell++;
	(void)s3_lte_eia2(link_.as.k_rrc_int, rb->dl_count, 0, S3_LTE_NAS_DIR_DL, pdu + 2, 24, pdu + 5);
	if (link_.eea == S3_LTE_EEA2) (void)s3_lte_eea2(link_.as.k_rrc_enc, rb->dl_count, 0, S3_LTE_NAS_DIR_DL, pdu + 3, 48, pdu + 3);
	in_cell--;
	rb->tx_sn = (rb->tx_sn + 1U) & 1023U;
	rb->dl_count++;
	(void)tower_mac_dl_srb1(pdu, sizeof(pdu), sizeof(w.re.mac), w.re.mac);
	w.re.size = sizeof(w.re.mac);
	place.n++, place.sr = 1, place.sr_resource = 1, place.sr_index = (uint16_t)(lrand48() % 2 ? lrand48() % 5 : 75 + lrand48() % 80), sr_resource = 1, sr_sf = 99;
	w.re.left = 32;
	w.re.next = n + lrand48() % 100;
}

/* What the phone's rules are there for, counted by the cell: blocks on burst grants, on a DCI for a block again, on the small
 * first grants; preambles while it was being served; downlink blocks read, the ms from their first copy, copies read again. */
enum seen { s_burst, s_again, s_small, s_needless, s_read, s_delay, s_twice, s_repeats };

static unsigned tb_bytes(unsigned nprb, unsigned mcs) { return nprb == 1 ? 2 : nprb == 2 ? 4 : nprb == 3 && mcs == 0 ? 7 : nprb == 3 && mcs == 2 ? 18 : 0; }

static bool ul_lost(void) { return lost() || (cfg.up_loss && lrand48() % 100 < (long)cfg.up_loss); }

static bool block_read(void) { return w.was_read; }
static bool let_gone(void) { return w.gone || ta_dead(c.done); }

static double link_ms(void);	/* since the present link's start, < 0: none */
static bool deaf;	/* cfg.deaf_kept */
static void cell_ul(long n, int got)
{
	const int p = (int)(n % 8);
	w.gone |= w.srb2_end && n > w.srb2_end;
	if (ta_dead(n) && got != b_prach && got != b_msg3) got = b_none;
	if (w.gone && got != b_prach && got != b_msg3) return;
	if (got == b_prach) c.rar = n + 4, res->seen[s_needless] += tower_conn_live(&conn) && !ta_dead(n) && !w.gone && n > c.msg4_until;
	if (got == b_msg3 && burst.mac[0] == S3_LTE_KNOCK_MARKER) {
		if (!tower_conn_live(&conn) || (cfg.lab && lrand48() % 100 < 15)) return;
		w.more = cfg.lab && (burst.mac[3] & 63U);
		ta_ul(n, got, true);
		c.want = w.asked = !cfg.lab || (burst.mac[3] & 63U);	/* its report: nothing to send, nothing granted */
		c.want_at = n + 4;
		w.asked_at = n;
		memset(c.ul_tx, 0, sizeof(c.ul_tx));
		if (cfg.lab) reconfigure(n);
	} else if (got == b_msg3 && !ul_lost() && !deaf && !(cfg.lab && lrand48() % 100 < 10)) {
		refusing = cfg.refuses && link_ms() > cfg.refuses && link_ms() < cfg.refuses + 8000;
		ta_ul(n, got, false);
		memset(&w, 0, sizeof(w));
		place.sr = 0;
		if (cfg.stuck && lrand48() % 3 == 0) w.dead = n + cfg.stuck;
		w.home = (int)(lrand48() % 8);
		w.small = lrand48() % 2;
		w.asked = true;
		memcpy(identity, burst.mac, 6);
		c.msg4_from = n + 4 + lrand48() % 2;
		c.msg4_until = c.msg4_from + 40;
		c.want = true;
		c.want_at = c.msg4_from + 20 + lrand48() % 60;
		w.asked_at = c.msg4_from;
		memset(c.ul_tx, 0, sizeof(c.ul_tx));
		c.dl_from = c.dl_next = 0;
		tower_conn_start(&conn);
	}
	if (got == b_pusch && burst.a.cqi_len == 32 && burst.a.ri_len == 1 && burst.a.mcs == 29 && air[(n - 4) % NAIR].grant.cqi && !ul_lost()) w.cqi_at = n + 330;
	unsigned offset = 0;
	const unsigned every = place.sr ? lte_sr_period(place.sr_index, &offset) : 1;
	if (got == b_sr && (n - offset) % every == 0 && !ul_lost() && (!cfg.lab || lrand48() % 100 >= 60) && tower_conn_live(&conn)) c.want = w.asked = true, c.want_at = n + 4, w.asked_at = n;
	if (cfg.lab && got == b_pusch) {
		const struct air *b = &air[(n - 4) % NAIR];
		if (!burst.a.ack_len) burst.a.nack = false, burst.a.ack_len = b->dl && lrand48() % 100 == 0;	/* no bit: read as an ACK by mistake */
	}
	if (cfg.lab && got == b_pusch && burst.a.ack_len) {
		const struct air *b = &air[(n - 4) % NAIR];
		if (b->dl && burst.a.nack) w.rep[b->pid] = true;
		if (b->dl && !burst.a.nack && b->pid == 4) w.re.acked = true;
		if (b->dl && !burst.a.nack && b->pid == 2) w.poll.acked = true;
	}
	if (c.ul_tx[p] && c.due[p] == n) {
		struct air *f = &air[(n + 4) % NAIR];
		const bool ok = got == b_pusch && burst.size == tb_bytes(w.g[p].nprb, w.g[p].mcs) && burst.rb == w.g[p].rb && !ul_lost();
		f->phich = ok || (got != b_pusch && !cfg.no_regrant);	/* nothing there reads as ACK */
		f->phich_rb = w.g[p].rb;
		w.g[p].again = !ok && !cfg.no_regrant;
		if (!ok) {
			if (++c.ul_tx[p] > 5) c.ul_tx[p] = 0, w.g[p].again = false, c.want |= w.asked;
			else if (cfg.no_regrant) c.due[p] = n + 8;
		} else {
			const uint8_t *pdu;
			size_t size;
			res->seen[s_burst] += w.g[p].mcs == 2;
			res->seen[s_small] += w.g[p].nprb == 1;
			res->seen[s_again] += c.ul_tx[p] > 1;
			c.ul_tx[p] = 0;
			w.asked = false;
			{
				const uint8_t *r;
				size_t k;
				if (tower_mac_ul_sdu(burst.mac, burst.size, 29, &r, &k) == 0) w.more = r[0] & 63U;	/* a short report */
			}
			memcpy(c.rx, burst.mac, burst.size);
			c.rx_size = burst.size;
			if (!cfg.texts && tower_mac_ul_sdu(c.rx, c.rx_size, 2, &pdu, &size) == 0) {	/* our message on SRB2: not the core's */
				struct s3_lte_rlc_status st;
				if (!s3_lte_rlc_status_parse(pdu, size, &st) && st.ack_sn == 1 && !st.nacks) w.srb2_end = 0;
			} else {
				const bool was = res->attached;
				if (w.re.left && tower_mac_ul_sdu(c.rx, c.rx_size, 1, &pdu, &size) == 0) {
					struct s3_lte_rlc_status st;
					if (!s3_lte_rlc_status_parse(pdu, size, &st) && ((st.ack_sn - w.re.sn - 1) & 1023) < 512) w.re.left = 0;
				}
				if (cfg.lab && tower_mac_ul_sdu(c.rx, c.rx_size, 3, &pdu, &size) == 0) {
					struct s3_lte_rlc_status st;
					if (w.dead) return;
					if (w.sn && !s3_lte_rlc_status_parse(pdu, size, &st) && ((st.ack_sn - w.sn) & 1023) < 512) {
						w.named = st.nacks && st.nack_sn[0] == w.sn - 1;
						if (!w.named) w.sn = w.poll.left = 0;
						else c.dl_next = n;	/* the lab cell sends it four subframes on */
					}
				}
				if (tower_mac_ul_sdu(c.rx, c.rx_size, TOWER_DRB_LCID, &pdu, &size) == 0 || link_.state != TOWER_ATTACH_ACTIVE) w.user = n;
				if (tower_mac_ul_wants(c.rx, c.rx_size) & TOWER_UL_DATA) w.open = 0;
				const bool nowhere = w.dead && n > w.dead && tower_mac_ul_sdu(c.rx, c.rx_size, TOWER_DRB_LCID, &pdu, &size) == 0;
				if (nowhere) ;
				else if (!was || !cfg.false_ack || lrand48() % 100 >= (long)cfg.false_ack) uplink(n / 10);
				if (cfg.lab && (tower_mac_ul_wants(c.rx, c.rx_size) & TOWER_UL_DATA) && !conn.more) c.dl_next = MAX(c.dl_next, n + (link_.state == TOWER_ATTACH_ACTIVE ? 40 + lrand48() % 60 : 100 + lrand48() % 200));
				if (!was && res->attached && !cfg.texts) w.srb2_at = n + 30, w.srb2_end = n + 1000;
			}
			if (conn.more) w.burst = n + 45, c.want = true, c.want_at = n + 4;
			if (cfg.deaf_signin && !res->attached && c.ta_ok != NO && lrand48() % 10 == 0) c.ta_ok = n - ta_timer - 1;
			if (cfg.shy && conn.more && res->attached && lrand48() % 25 == 0) c.ta_ok = n - ta_timer - 1;	/* over in mid-packet */
		}
		ta_ul(n, got, ok);	/* after the core: the first command follows the whole SetupComplete */
	}
	if (got != b_pusch && got != b_msg3) ta_ul(n, b_none, false);
	if (tower_conn_live(&conn) && !ta_dead(n) && n >= c.dl_next) {
		/* The core's next block; none, and the last one's poll is open: that one again (the core itself waits 200 ms). */
		uint8_t next[sizeof(block)];
		int size = tower_conn_dl(&conn, (uint32_t)(n / 10), next);
		struct s3_lte_dl_mac m;
		if (cfg.lab) {	/* a packet of the bearer: once, and again when a STATUS names it; between, its first byte with a poll every 100 ms (extra_dl) */
			const bool data = size > 0 && s3_lte_dl_mac_demux(next, (size_t)size, &m) > 0 && m.sdu[0].lcid == 3 && (m.sdu[0].bytes[0] & 0x80U);
			const uint8_t *d = m.sdu[0].bytes;
			const int sn = data ? 1 + ((d[0] & 3) << 8 | d[1]) : 0;
			w.open = 0;
			if (size <= 0 || (data && (w.dead || (sn == w.sn && !w.named)))) return;
			if (data && sn != w.sn) {
				const uint8_t piece[] = {0x23, 5, 0x1f, (uint8_t)((d[0] & 0x93U) | 0x68U), d[1], 0, 0, d[2]};
				w.sn = sn;
				w.poll = (struct extra){.size = 26, .sn = sn, .left = polls_max + 1, .from = -100, .next = n + 100};
				memcpy(w.poll.mac, piece, sizeof(piece));
			}
			if (data) w.named = false;
		}
		if (size <= 0 && !w.open) return;
		w.gone |= size <= 0 && w.open == 1 && !cfg.shy;	/* ~0.5 s without a STATUS: the cell drops the connection */
		if (size > 0) memcpy(block, next, (size_t)size), c.dl_size = size, w.open = tower_conn_polls(block) ? 10 : 0;
		else w.open--;
		/* The cell's smallest block, 88 bits as a timing command's: a STATUS alone fills it up with padding. */
		if (size > 0 && s3_lte_dl_mac_demux(block, (size_t)size, &m) == 1 && m.sdu[0].size <= 8 && !(m.sdu[0].bytes[0] & 0x80U)) {
			uint8_t small[11] = {(uint8_t)(0x20 | m.sdu[0].lcid), (uint8_t)m.sdu[0].size, 0x1f};
			memcpy(small + 3, m.sdu[0].bytes, m.sdu[0].size);
			memcpy(block, small, sizeof(small));
			c.dl_size = sizeof(small);
		}
		if ((block[0] & 0x1fU) == TOWER_DRB_LCID) w.user = n;
		c.ndi ^= 1;
		w.rep[3] = false;
		c.dl_from = n + (cfg.lab && c.dl_next == n ? 4 : 3 + lrand48() % 5);
		c.dl_next = c.dl_from + 45;
		w.was_read = c.dl_acked = false;
		if (cfg.lab) w.open = 0;
		else if (!w.split_done && s3_lte_dl_mac_demux(block, (size_t)c.dl_size, &m) > 0 && m.sdu[0].lcid == 3 && m.sdu[0].size > 8 &&
		    (m.sdu[0].bytes[0] & 0x80U)) {	/* the first byte of its data field as a segment; the core sends the rest when asked */
			const uint8_t *d = m.sdu[0].bytes, piece[] = {0x23, 5, 0x1f, (uint8_t)((d[0] & 0x93U) | 0x68U), d[1], 0, 0, d[2]};
			w.split_done = true;
			w.open = 10;
			memset(block, 0, sizeof(block));
			memcpy(block, piece, sizeof(piece));
		}
	}
}

/* Its copies: five, 8 ms apart, and all of it again every 100 ms until our STATUS. */
static void extra_dl(long n, struct air *a, struct extra *x, int pid)
{
	if (!x->left) return;
	if (n >= x->next && !a->dl) {
		if (x->left == 1 && x == &w.poll) {
			w.dead = n;
			w.sn = x->left = 0;
			if (verbose) printf("  %9.2f ms cell: the bearer is dead\n", now / MS);
			return;
		}
		x->from = n, x->next = n + 100, x->left--, x->acked = w.rep[pid] = false;
		if (verbose && x == &w.poll) printf("  %9.2f ms cell: packet %d polled\n", now / MS, x->sn - 1);
	}
	if (n < x->from + 40 && (n - x->from) % 8 == 0 && !x->acked && !a->dl) {
		put_dl(a, true, pid);
		memcpy(a->mac, x->mac, x->size);
		a->size = x->size;
		a->ndi = x->left & 1;
	}
}

static double link_ms(void);	/* since the present link's start, < 0: none */

static void cell_dl(long n, struct air *a)
{
	if (cfg.moves && !moved && link_ms() > cfg.moves) moved = true, c.ta_ok = n - ta_timer - 1;
	const int q = (int)((n + 4) % 8);
	static long slip_at;
	if (cfg.slip && n > slip_at) origin += slip_at ? 5 * 240.0 : 0, slip_at = n + cfg.slip / 2 + lrand48() % cfg.slip;
	a->rar = c.rar == n;
	a->msg4 = c.msg4_from != NO && n >= c.msg4_from && n < c.msg4_until && (n - c.msg4_from) % 8 == 0;
	static bool dropped, was_deaf;
	if (cfg.deaf_kept && !was_deaf && link_ms() > cfg.deaf_kept) was_deaf = deaf = true;
	if (cfg.drop && !dropped && link_ms() > cfg.drop) dropped = w.gone = true, conn.phase = 4;	/* over */
	if (cfg.quiet && link_.state == TOWER_ATTACH_ACTIVE && n > w.user + (long)cfg.quiet) tower_attach_release(&link_);
	if (w.gone) return;
	if (cfg.lab && w.more && !c.want && n >= w.again_at) c.want = true, c.want_at = n, w.again_at = n + 50;
	if (ta_dead(n)) {
		c.want = false;
		a->order = tower_conn_live(&conn) && n % 40 == 7 && !cfg.no_order;
		return;
	}
	const bool ta = ta_copy(n) && c.ta_open, fast = n < w.burst;
	if (ta && !cfg.shy && lrand48() % 10 < (cfg.lab ? 2 : 7)) c.want = true, c.want_at = n;
	const bool moved = cfg.asks && s3_softsim_bearer(), asks = moved && n >= w.cqi_at;	/* the report first: every 8 ms */
	if (!place.sr) sr_resource = moved ? 40 : 11, sr_sf = moved ? 3 : 1;
	if (asks && n % 8 == w.home) {
		a->dci0 = true;
		a->grant = (struct esp_sdr_ul_grant){.mcs = 29, .cqi = 1, .riv = 40, .cce = 3};
	}
	const bool again = c.ul_tx[q] && w.g[q].again && c.due[q] == n - 4;	/* due four subframes ago: once more */
	const bool fresh = !c.ul_tx[q] && ((c.want && n >= c.want_at && (fast || n % 8 == w.home || ta || cfg.lab)) || (fast && n % 10 < 8));
	if (!asks && (again || fresh)) {
		if (fresh) {
			c.want = false;
			c.ul_tx[q] = 1;
			c.ul_ndi[q] ^= 1;
			w.g[q].nprb = w.asked && w.small && n < w.asked_at + 150 ? 1 : 3;
			w.g[q].mcs = fast ? 2 : 0;
			if (cfg.lab && !fast) w.g[q].nprb = (const uint8_t[]){1, 2, 2, 2, 3, 3, 3, 3, 3, 3}[lrand48() % 10];
		}
		w.g[q].rb = (uint8_t)(4 + lrand48() % 90);
		w.g[q].again = false;
		c.due[q] = n + 4;
		grants += fresh;
		res->seen[s_repeats] += again;
		a->dci0 = true;
		a->grant = (struct esp_sdr_ul_grant){.mcs = w.g[q].mcs, .ndi = c.ul_ndi[q], .riv = w.g[q].rb, .cce = w.g[q].nprb};
	}
	extra_dl(n, a, &w.re, 4);
	extra_dl(n, a, &w.poll, 2);
	if (cfg.lab && a->dl && n == c.dl_from) c.dl_from++;
	if (c.dl_from && !a->dl && !c.dl_acked && n >= c.dl_from && n < c.dl_from + 40 && (n - c.dl_from) % 8 == 0) put_dl(a, true, 3);
	if (ta && !a->dl) {
		if (n == c.ta_at - 1) w.rep[5] = false;
		put_dl(a, true, 5);
		memcpy(a->mac, (const uint8_t[]){0x3d, 0x1f, 31, 0}, 4);	/* a TA command, padding */
		a->size = 11;
		a->ta = true;
		a->ndi = c.ta_at / ta_period & 1;
	}
	if (w.srb2_end && n >= w.srb2_at && (n - w.srb2_at) % 40 < 33 && (n - w.srb2_at) % 8 == 0 && !a->dl) {
		put_dl(a, true, 6);
		memset(a->mac, 0, sizeof(a->mac));
		memcpy(a->mac, (const uint8_t[]){0x22, 6, 0x1f, 0xa0, 0, 0x20, 1, 2, 3}, 9);	/* AMD PDU 0, P = 1 */
		a->size = 18;
		a->ndi = (n - w.srb2_at) / 40 & 1;
		if ((n - w.srb2_at) % 40 == 0) w.rep[6] = false;
	}
	a->rep = a->dl && w.rep[a->pid];
}

/* ---- the receiver: what lte20_front.c, lte20_pdcch.c and lte20_pdsch.c would find ---- */
struct lte20_carrier lte20_carrier;
struct lte_regs l20_regs;
float l20_cfo_hz;
int32_t esp_sdr_fofs_khz;

/* 16 MS/s words with this cell's PSS and SSS (symbols 5 and 6 of subframes 0 and 5), when they fall into the capture. */
static void pss_words(uint32_t *words, size_t count, double t0)
{
	static uint32_t seed = 1;
	deaf = false;
	if (cfg.lab) cpu(200000);	/* the search's own time */
	const bool fade = cfg.lab && lrand48() % 2;	/* its PSS and SSS come and go */
	const long n = sf_at(t0 + LAT + 6933 * 15.0 * 2) / 5 * 5;
	const double at = (sf_start(n) - t0 - LAT) / 15.0 + 6933;
	cs_synth_words(words, (int)count, at > -4000 && at < 40000 && n <= vanished && !fade ? (int)lround(at) : 40000, cfg.hidden ? cell_pci + 6 : cell_pci, (int)(n % 10),
		       (float)true_cfo(cell_dl_mhz), 150, 10, &seed);
}
void l20_harq_age(uint32_t sf) { (void)sf; }
int lte_regs_make(int id, int nprb, int res_, bool ext, struct lte_regs *out) { (void)out; return id == cell_pci && nprb == 100 && res_ == 2 && !ext ? 0 : -1; }
int32_t esp_sdr_get_lo_residual_hz(void) { return 0; }

int esp_sdr_rx_capture_span_at(enum esp_sdr_rate rate, size_t count, uint64_t at, uint32_t max_us, esp_sdr_rx_span_fn_t fn,
			       void *user, struct esp_sdr_rx_span *span)
{
	struct esp_sdr_rx_burst b;
	(void)fn; (void)user;
	const int ret = esp_sdr_rx_capture_at(rate, count, &b, at, max_us, &span->t0);
	span->segs = 1;
	span->seg[0].words = b.words;
	span->seg[0].count = span->count = (uint32_t)count;
	return ret;
}

static double sample40(const struct esp_sdr_rx_span *s, long n) { return (sf_start(n) - (double)s->t0 - LAT) / 6.0; }
static bool idle(long n) { const struct air *a = &air[n % NAIR]; return !a->dl && !a->msg4 && !a->rar && !a->dci0 && n % 5 != 0; }

int lte20_refine(const struct esp_sdr_rx_span *s, int nominal, int radius, bool *locked, float *hz)
{
	const int slot = nominal > 15000 ? 20000 : 0;	/* the second slot's measure */
	play();
	nominal -= slot;
	const long n = sf_at((double)s->t0 + LAT + nominal * 6.0);
	const double at = sample40(s, n);
	/* Symbols 1 and 2 of an idle subframe are empty: a control capture then shows its start by symbol 0 only. */
	*locked = n <= vanished && fabs(at - nominal) <= radius && (s->count > 12000 || !idle(n));
	if (cfg.noisy && s->count <= 12000 && idle(n)) {	/* or a tone 5 MHz off the centre: a lock at -5 kHz */
		cpu(200);
		*locked = lrand48() % 100 < (long)cfg.noisy;
		if (hz) *hz = -5000;
		return nominal + (int)(lrand48() % (2 * 24 + 1)) - 24;
	}
	cpu(600);
	if (hz) *hz = (float)(true_cfo(cell_dl_mhz) + 30 * (drand48() - 0.5));
	return (*locked ? (int)lround(at) : nominal) + slot;
}

/* The subframe at start: NULL when it is another one, or the FFT would start outside the CP. */
static const struct air *see20(const struct esp_sdr_rx_span *s, int start, unsigned sf, long *n)
{
	play();
	*n = sf_at((double)s->t0 + LAT + start * 6.0);
	if (cfg.vanish && vanished > *n && link_ms() > cfg.vanish) vanished = *n;
	return *n < 0 || *n > vanished || *n > c.done || (unsigned)(*n % 10) != sf || fabs(sample40(s, *n) - start) > 90 || mhz != (uint32_t)cell_dl_mhz ||
	       (cfg.warm && fabs(true_cfo(cell_dl_mhz)) > 2500) ?	/* taken off symbol by symbol only */
	       NULL : &air[*n % NAIR];
}

static long looked = NO;	/* the subframe of the last look */
int lte20_control(const struct esp_sdr_rx_span *s, int start, unsigned sf, const struct lte20_request *req, struct lte20_control *out)
{
	long n;
	const struct air *a = see20(s, start, sf, &n);
	const unsigned sfn = (unsigned)(n / 10 % 1024);
	const bool page = req->rnti == 0xfffe && a && a->page, si = req->rnti == 0xffff && (sf == 5 ? sfn % 2 == 0 : sfn % 16 == 0 && sf == 2), ra = req->rnti == 2;
	*out = (struct lte20_control){.cfi = 2, .phich = -1, .pcfich_quality = 1, .snr_db = 20};
	cpu(req->want & LTE20_WANT_FAST ? 1500 : 2500);
	looked = a ? n : NO;
	if (!a) return -EIO;
	if ((req->want & LTE20_WANT_PHICH) && a->phich != NO && a->phich_rb == req->phich_prb) out->phich = a->phich;
	const bool mine = req->rnti == RNTI;
	if ((req->want & LTE20_WANT_DL) && ((mine && (a->dl || a->msg4)) || (ra && a->rar) || si || page)) {	/* a loss is the data's (lte20_pdsch) */
		out->dl_found = true;
		out->dl = (struct lte20_dl_grant){.rnti = req->rnti, .mcs = 4, .ndi = a->msg4 ? 0 : a->ndi, .harq = a->msg4 ? 0 : a->pid,
						  .tbs = mine && a->ta ? 88 : mine && a->dl ? (uint16_t)(8 * a->size) : 256, .modulation = 2};
		if (mine && a->rep) out->dl.mcs = 29, out->dl.tbs = 0;
	}
	out->order = mine && a->order;
	if ((req->want & LTE20_WANT_UL) && mine && a->dci0 && !lost()) {
		out->ul_found = true;
		out->ul = (struct lte20_ul_grant){.rb_start = (uint8_t)a->grant.riv, .nprb = a->grant.cce, .mcs = a->grant.mcs, .ndi = a->grant.ndi,
						  .cqi = a->grant.cqi};
	}
	return 0;
}

bool lte20_control_dl(uint16_t rnti, struct lte20_control *out)
{
	const struct air *a = &air[looked % NAIR];
	cpu(1500);
	if (looked < 0 || rnti != RNTI || !a->dl) return false;
	out->dl = (struct lte20_dl_grant){.rnti = rnti, .mcs = a->rep ? 29 : 4, .ndi = a->ndi, .harq = a->pid, .tbs = a->rep ? 0 : a->ta ? 88 : (uint16_t)(8 * a->size), .modulation = 2};
	return out->dl_found = true;
}

int lte20_pdsch(const struct esp_sdr_rx_span *s, int start, unsigned sf, const struct lte20_control *control,
		const struct lte20_dl_grant *g, uint8_t *out, size_t cap)
{
	long n;
	const struct air *a = see20(s, start, sf, &n);
	(void)control;
	if (!a || s->count < LTE20_SF_CAPTURE) return -ENODATA;
	cpu(4000);
	if (g->rnti == 0xffff) return si_message((int)sf, (unsigned)(n / 10 % 1024), out, cap);
	if (g->rnti == 0xfffe) return a->page && !lost() ? memcpy(out, a->mac, TOWER_PAGE_BYTES), TOWER_PAGE_BYTES : -EBADMSG;
	if (g->rnti == RNTI && a->dl && g->tbs != (a->ta ? 88 : 8 * a->size)) return -EBADMSG;
	if (lost()) return -EBADMSG;
	if (g->rnti == 2) return rar_message(10, out, cap);
	if (a->msg4) return msg4_message(out);
	if (a->pid == 3) {
		if (w.was_read) res->seen[s_twice]++;
		else res->seen[s_read]++, res->seen[s_delay] += (unsigned)(n - c.dl_from);
		w.was_read = true;
	}
	memcpy(out, a->mac, a->size);
	return a->size;
}

/* ---- the send side below lte20_ul.c ---- */
int esp_sdr_pucch1a_prb(const struct esp_sdr_pucch1a_config *p, unsigned prb[2]) { (void)p; prb[0] = prb[1] = 0; return 0; }
int msg3_real_bank_shift_slots(int a, int b) { (void)a; (void)b; spend(700); return 0; }
int msg3_real_stage_shift_rb(int d) { st.shift = d; spend(500); return 0; }
int msg3_real_stage_shift_rb_async(int d) { st.shift = d; spend(100); return 0; }

/* ---- the board and the console ---- */
int board_xtal_load(int32_t *ppb) { *ppb = cfg.stored; return 0; }
int board_xtal_store(int32_t ppb) { (void)ppb; return 0; }
int sdr_console_printf(const char *fmt, ...)
{
	char line[400];
	va_list ap;
	va_start(ap, fmt);
	const int n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (verbose) printf("  %9.2f ms %s", now / MS, line);
	return n;
}

/* The library's lines: no time (the console's writer only queues them). */
static void trace(void *arg, int level, const char *fmt, ...)
{
	va_list ap;
	(void)arg; (void)level;
	if (!verbose) return;
	va_start(ap, fmt);
	printf("  %9.2f ms ", now / MS);
	vprintf(fmt, ap);
	va_end(ap);
}
int lte20_init(void) { return 0; }
int32_t ue20_cell(void) { return 0; }
void ue20_cell_done(bool good, bool never) { (void)good; (void)never; }
void ue20_carrier(int32_t khz) { LTE20_DL_MHZ = (uint16_t)(khz / 1000); }

/* ---- the phone's application and the server behind the core ---- */
enum kind { DNS, DNS10, UDP, TCP, LONG, IDLE, AGAIN, QUIET };	/* what a case sends (cfg.sr_hold) */
enum { asks_again = 5000, up_queue = 4, window = 5744, segment = 834, page = 12000, request = 200 };
static struct {
	enum kind kind;
	unsigned want, sent, got, made, links;	/* DNS and UDP packets; links with an address */
	double at, up_at, down_at;		/* the last packet up, the link's start, the last answer (or the link's start) */
	double born;				/* QUIET: when the packet sent last was made; the next one 5 to 25 s after it */
} app;
static double ms_since(double at) { return (now - at) / MS; }
static double link_ms(void) { return app.links ? ms_since(app.up_at) : -1; }

/* One end of a TCP connection, without its opening: byte k of a stream is k * 7 + side. A lost piece (the link's end)
 * goes again after 3 s; the receiver acknowledges every second piece or after 250 ms, as lwIP. */
static struct end {
	unsigned side, all, acked, next, seen, owed;
	double sent_at, seen_at;
} me, srv;
static size_t tcp_out(struct end *e, uint8_t *ip, unsigned mss, unsigned most, const uint8_t from[4], const uint8_t to[4])
{
	if (e->next > e->acked && ms_since(e->sent_at) > 3000) e->next = e->acked;
	const unsigned room = e->acked + most - e->next, n = MIN(MIN(e->all - e->next, mss), room);
	if (!n && !(e->owed > 1 || (e->owed && ms_since(e->seen_at) > 250))) return 0;
	const uint8_t head[40] = {0x45, 0, (uint8_t)((40 + n) >> 8), (uint8_t)(40 + n), (uint8_t)(e->next >> 8), (uint8_t)e->next, 0x40, 0, 64, 6,
				  [24] = (uint8_t)(e->next >> 24), (uint8_t)(e->next >> 16), (uint8_t)(e->next >> 8), (uint8_t)e->next,
				  (uint8_t)(e->seen >> 24), (uint8_t)(e->seen >> 16), (uint8_t)(e->seen >> 8), (uint8_t)e->seen, 0x50, 0x10};
	memcpy(ip, head, 40);
	memcpy(ip + 12, from, 4);
	memcpy(ip + 16, to, 4);
	const uint16_t sum = s3_lte_inet_checksum(ip, 20, 0);
	ip[10] = (uint8_t)(sum >> 8); ip[11] = (uint8_t)sum;
	for (unsigned k = 0; k < n; k++) ip[40 + k] = (uint8_t)((e->next + k) * 7 + e->side);
	if (n) e->next += n, e->sent_at = now;
	e->owed = 0;
	return 40 + n;
}
static void tcp_in(struct end *e, const uint8_t *ip, size_t size)
{
	const unsigned seq = (unsigned)ip[26] << 8 | ip[27], ack = (unsigned)ip[30] << 8 | ip[31];
	if (size < 40 || ip[9] != 6) return;
	if (ack > e->acked && ack <= e->all) e->acked = ack, e->next = MAX(e->next, ack);
	if (size > 40 && !e->owed++) e->seen_at = now;
	if (seq != e->seen) return;	/* a gap or a copy: only acknowledged */
	for (unsigned k = 40; k < size; k++, e->seen++) res->broken += ip[k] != (uint8_t)(e->seen * 7 + !e->side);
}

/* The server: UDP comes back from it, 700 bytes larger; TCP: the page once the request is whole. */
bool tower_host_on(void) { return app.kind >= UDP; }
void tower_host_up(const uint8_t *ip, size_t size)
{
	if (ip[9] == 6) {
		tcp_in(&srv, ip, size);
		if (srv.seen == request) srv.all = page;
	} else {
		server_echo(ip, size, size + (app.kind == UDP ? 700 : 0));
	}
}
size_t tower_host_down(const uint8_t ue[4], uint8_t *ip, size_t capacity)
{
	if (app.kind == TCP) return tcp_out(&srv, ip, MIN(segment, capacity - 40), window, server, ue);
	return server_next(ip);
}

uint8_t *tower_host_stranger(const uint8_t first[4], uint32_t here, size_t *size) { return (void)first, (void)here, (void)size, NULL; }
bool tower_host_waits(const uint8_t ue[4], bool keep) { return (void)ue, (void)keep, app.kind == TCP && srv.acked < srv.all; }
static void hold_up(void *arg, const uint8_t ip[4], const uint8_t dns[4])
{
	(void)arg; (void)ip; (void)dns;
	app.links++;
	app.up_at = app.down_at = now;
	app.sent = app.got;		/* what an ended link took along goes again */
	me.next = me.acked;
}
static size_t hold_ul(void *arg, uint8_t *b, size_t cap)
{
	uint32_t random[2];
	(void)arg;
	if (app.kind == TCP) return tcp_out(&me, b, cap - 40, up_queue * (cap - 40), net.ue_ip, server);
	if (cfg.every && app.made > app.got && ms_since(app.born) > 10000) app.sent = ++app.got;	/* no answer in time */
	if (!cfg.every && app.sent > app.got && ms_since(app.at) > asks_again) app.sent = app.got;
	const unsigned at_once = app.kind == UDP ? up_queue : app.kind == DNS10 ? app.want : 1;
	if (app.sent == app.want || app.sent - app.got >= at_once) return 0;
	if (app.kind == QUIET && app.sent == app.got) {	/* a new one; else the last one goes again, or went with an ended link */
		static double next;
		if (!next) next = now + 5e3 * MS;
		if (app.made == app.got) {
			if (now < next) return 0;
			app.born = next, app.made++, next += (cfg.every ? cfg.every : 5e3 + lrand48() % 20000) * MS;
		}
	} else if (app.kind >= LONG && ms_since(app.at) < (app.kind == IDLE ? 10000 : cfg.shy ? 2000 : 1000) && app.sent) return 0;
	if (app.sent == 0) sdr_random_fill(random, sizeof(random));
	app.at = now;
	app.sent++;
	if (app.kind <= DNS10) {
		static const uint8_t query[] = {0x4c, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0, 0, 1, 0, 1};
		memcpy(b + 28, query, sizeof(query));
		b[29] = (uint8_t)(0x54 + app.sent);
		return udp_build(b, net.ue_ip, net.ip, 50000, 53, 7919 * app.sent, sizeof(query));
	}
	memset(b + 28, (int)app.sent, 30);
	return udp_build(b, net.ue_ip, server, 50000, 7, app.sent, 30);
}
static bool over(void)
{
	if (app.kind == TCP) return me.seen == page;
	if (cfg.texts) return app.got && texts_go();
	if (cfg.shy && app.links && ms_since(app.down_at) > 15000) res->stuck++, app.down_at = now;
	if (app.kind == LONG || app.kind == IDLE) return app.links && ms_since(app.up_at) > (cfg.warm ? 180000 : 70000);
	return app.got >= app.want;
}
static void hold_dl(void *arg, const uint8_t *ip, size_t size)
{
	(void)arg;
	if (app.kind == TCP) tcp_in(&me, ip, size);
	else if (app.kind == QUIET) {
		if (app.got < app.made && (!cfg.every || (ip[28] == (uint8_t)app.made && ms_since(app.born) < 10000))) res->wait[app.got++] = (unsigned)ms_since(app.born);
		app.sent = MAX(app.sent, app.got);
	} else app.got += udp_ok(ip, size), app.sent = MAX(app.sent, app.got);	/* a late answer to one asked again */
	res->packets++;
	app.down_at = now;
	res->answered |= over();
}
/* AGAIN: after five answers the cell releases the connection, by its message. */
static bool hold_keep(void *arg)
{
	static bool let_go;
	(void)arg;
	if (app.kind == AGAIN && app.got >= 5 && !let_go) let_go = true, tower_attach_release(&link_);
	if (cfg.texts || cfg.every) res->answered = over();
	if ((app.kind == LONG || app.kind == IDLE) && over()) res->answered = true, res->link_s = (unsigned)(ms_since(app.up_at) / 1000);
	return !res->answered;
}

uint8_t lte20_pmi_seen, lte20_pmi_sent;
const struct s3_lte_ded *__real_s3_softsim_ded(void);
const struct s3_lte_ded *__wrap_s3_softsim_ded(void)
{
	static const struct s3_lte_ded d = {.n = 1, .sr = 1, .sr_index = 8, .sr_resource = 40, .aperiodic = 5, .beta = 0xacf, .tm = 4};
	if (cfg.lab && place.sr) return &place;
	return cfg.asks && s3_softsim_bearer() ? &d : __real_s3_softsim_ded();
}

enum { max_tries = 12 };
static void child(unsigned seed)
{
	srand48((long)seed);
	origin = now - 240000.0 * 10 * drand48();
	for (unsigned i = 0; i < NAIR; i++) air[i].phich = NO;
	t_start = now;
	const struct lte_ue_config config = {cfg.stored, 17, true, trace, NULL};
	const struct lte_ue_tower tower = {cell_dl_mhz * 1000U, cfg.pin ? (uint16_t)cfg.pin : UINT16_MAX, 20};
	struct lte_ue_hold hold = {hold_up, hold_ul, hold_dl, hold_keep, NULL};
	texts_set(&hold);
	struct lte_ue_sim sim;
	struct lte_ue *ue;
	strcpy(sim.imsi, sub.imsi);
	memcpy(sim.k, sub.key, 16);
	memcpy(sim.opc, sub.opc, 16);
	if (lte_ue_start(&config, &ue) != 0 || lte_ue_load_sim(ue, &sim) != 0) _exit(2);
	app.kind = (enum kind)cfg.sr_hold;
	app.want = (const unsigned[]){1, 10, 20, 0, 200, 200, 10, ARRAY_SIZE(res->wait)}[app.kind];
	if (cfg.every) app.want = 24;
	if (cfg.warm && app.kind == LONG) app.want = 500;
	me = (struct end){.side = 0, .all = request};
	srv = (struct end){.side = 1};
	for (; !res->answered && res->tries < max_tries; res->tries++) {
		app.down_at = now;	/* a sign-in's time does not count */
		const lte_ue_err_t err = lte_ue_hold(ue, &tower, &hold);
		if (verbose) printf("  try %u: %s, stage %d\n", res->tries, lte_ue_err_text(err), ue->status.stage);
	}
	res->ms = (unsigned)((now - t_start) / MS);
	res->links = app.links;
	res->grants = grants;
	if (verbose) printf("  answered %d, attached %d, %u attempts, %u ms\n", res->answered, res->attached, res->tries, res->ms);
	fflush(stdout);
	_exit(0);
}

static int by_value(const void *a, const void *b) { return *(const unsigned *)a < *(const unsigned *)b ? -1 : *(const unsigned *)a > *(const unsigned *)b; }

int main(int argc, char **argv)
{
	static const struct config all[] = {
		/* name, tower, crystal, stored, SI window, packets, decode time, loss %, least % answered, % more lost up */
		{"20 MHz, crystal -20 ppm", false, -20000, -20000, 20, 0, 1.0, 0, 95},
		{"stored value 4 ppm off", false, -20000, -24000, 20, 0, 1.0, 0, 95},
		{"decodes 1.2 x slower", false, -10000, -10000, 20, 0, 1.2, 0, 90},
		{"15 % of the blocks lost", false, -10000, -10000, 20, 0, 1.0, 15, 80},
		{"20 % of the uplink lost", false, -10000, -10000, 20, 0, 1.0, 0, 80, 0, 20},
		{"10 queries", false, -20000, -20000, 20, DNS10, 1.0, 0, 95},
		{"10 queries, 5 % lost", false, -20000, -20000, 20, DNS10, 1.0, 5, 90},
		{"UDP both ways, 20 x 730 B", false, -20000, -20000, 20, UDP, 1.0, 0, 95},
		{"TCP, a page of 12 KB", false, -20000, -20000, 20, TCP, 1.0, 0, 95},
		{"TCP, 5 % lost", false, -20000, -20000, 20, TCP, 1.0, 5, 90},
		{"a link of 70 s", false, -20000, -20000, 20, LONG, 1.0, 0, 95},
		{"70 s, no word of the timer", false, -20000, -20000, 20, LONG, 1.0, 0, 95, .no_order = true},
		{"70 s, the clock slips", false, -20000, -20000, 20, LONG, 1.0, 0, 90, .slip = 14000},
		{"70 s, idle, clock on noise", false, -20000, -20000, 20, IDLE, 1.0, 0, 90, .noisy = 100},
		{"70 s, re-joins all along", false, -20000, -20000, 20, LONG, 1.0, 0, 90, .shy = true},
		{"70 s, SIB2 changes", false, -20000, -20000, 20, LONG, 1.0, 0, 90, .moves = 20000},
		{"10 queries, 10 % false ACK", false, -20000, -20000, 20, DNS10, 1.0, 0, 90, .false_ack = 10},
		{"10 queries, CQI wanted", false, -20000, -20000, 20, DNS10, 1.0, 0, 90, .asks = true},
		{"sign-in, timer runs out", false, -20000, -20000, 20, 0, 1.0, 0, 90, .no_order = true, .deaf_signin = true},
		{"released, and back", false, -20000, -20000, 20, AGAIN, 1.0, 0, 95},
		{"10 queries, no grant after a NACK", false, -20000, -20000, 20, DNS10, 1.0, 0, 90, .no_regrant = true},
		{"the same, 20 % of the uplink lost", false, -20000, -20000, 20, DNS10, 1.0, 0, 80, 0, 20, .no_regrant = true},
		{"TCP 12 KB, no grant after a NACK", false, -20000, -20000, 20, TCP, 1.0, 0, 90, .no_regrant = true},
		{"pinned, and there", false, -20000, -20000, 20, 0, 1.0, 0, 95, .pin = cell_pci},
		{"pinned, behind a neighbour", false, -20000, -20000, 20, 0, 1.0, 0, 95, .pin = cell_pci, .hidden = true},
		{"pinned, another one there", false, -20000, -20000, 20, 0, 1.0, 0, 0, .pin = cell_pci + 6},
		{"10 min, quiet 5 to 25 s", false, -20000, -20000, 20, QUIET, 1.0, 0, 95, .quiet = 10000},
		{"the same, gone at 33 s", false, -20000, -20000, 20, QUIET, 1.0, 5, 95, .quiet = 10000, .drop = 33000},
		{"10 min, bearers get stuck", false, -20000, -20000, 20, QUIET, 1.0, 0, 95, .quiet = 10000, .stuck = 10000},
		{"the kept clock goes wrong", false, -20000, -20000, 20, QUIET, 1.0, 0, 95, .quiet = 10000, .deaf_kept = 33000},
		{"the cell refuses for 8 s", false, -20000, -20000, 20, QUIET, 1.0, 0, 95, .quiet = 10000, .refuses = 33000},
		{"lab, a packet every 25 s", false, -20000, -20000, 20, QUIET, 1.0, 2, 95, .quiet = 10200, .every = 25000, .lab = true, .no_order = true},
		{"lab, a packet every 10 s", false, -20000, -20000, 20, QUIET, 1.0, 2, 95, .quiet = 10200, .every = 10000, .lab = true, .no_order = true},
		{"lab, a packet every 90 s", false, -20000, -20000, 20, QUIET, 1.0, 2, 95, .quiet = 10200, .every = 90000, .lab = true, .no_order = true},
		{"70 s, the cell goes away", false, -20000, -20000, 20, LONG, 1.0, 0, 0, .pin = cell_pci, .vanish = 20000},
		{"text messages", false, -20000, -20000, 20, 0, 1.0, 0, 95, .texts = true},
		{"a text wakes the phone", false, -20000, -20000, 20, 0, 1.0, 0, 95, .quiet = 10000, .texts = true},
		{"text messages, 10 % lost", false, -20000, -20000, 20, 0, 1.0, 10, 90, .texts = true},
		{"3 min, the crystal warms", false, -20000, -20000, 20, LONG, 1.0, 0, 95, .warm = 6000},
		{"10 min, warming, rests", false, -20000, -20000, 20, QUIET, 1.0, 0, 95, .quiet = 5000, .warm = 6000},
	};
	unsigned runs = 12, only = 99, seed0 = 1, failed = 0;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v")) verbose = true;
		else if (argv[i][0] == '-') only = (unsigned)atoi(argv[i] + 1);
		else if (argv[i][0] == 's') seed0 = (unsigned)atoi(argv[i] + 1);
		else if (argv[i][0] == 'r') rel_state = atoi(argv[i] + 1);
		else if (argv[i][0] == 't') rel_ms = (unsigned)atoi(argv[i] + 1);
		else runs = (unsigned)atoi(argv[i]);
	}
	symbol_us = 250;
	sync_words = pss_words;
	long_s = 10;	/* the timing advance timer */
	struct result *r = mmap(NULL, runs * sizeof(*r), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (r == MAP_FAILED) return 2;
	for (unsigned k = 0; k < ARRAY_SIZE(all); k++) {
		if (only != 99 && k != only) continue;
		cfg = all[k];
		const unsigned crashed = fork_runs(r, runs, seed0);
		unsigned t[11] = {0}, e[8] = {0}, broken = 0, stuck = 0, claimed = 0, blind = 0;
		for (unsigned i = 0; i < runs; i++) {
			const unsigned v[] = {r[i].answered, r[i].attached, r[i].tries, r[i].late_ul, r[i].grants, r[i].ul,
					      r[i].ta_sent, r[i].ta_acked, r[i].reused, r[i].packets, r[i].links};
			for (unsigned j = 0; j < 8; j++) e[j] += r[i].seen[j];
			for (unsigned j = 0; j < 11; j++) t[j] += v[j];
			broken += r[i].broken;
			claimed += r[i].false_ack;
			blind += r[i].blind_tx;
			stuck += r[i].stuck + r[i].astray;
			if (!r[i].answered) r[i].ms = 999999;
		}
		unsigned at[5] = {0};
		for (unsigned i = 0; i < runs; i++) at[0] += r[i].after_tx, at[1] += r[i].after_cipher, at[2] += r[i].old_key, at[3] += r[i].rel_done, at[4] += r[i].rel_read;
		t[8] += at[0] + at[1] + at[2];
		if (rel_state >= 0 || getenv("ATTACK")) printf("  release in state %d + %u ms: done in %u runs, read by the phone in %u; after the phone read it: %u cipher calls, %u blocks sent; keys of an earlier sign-in used %u times\n", rel_state, rel_ms, at[3], at[4], at[1], at[0], at[2]);
		qsort(r, runs, sizeof(*r), by_ms);
		unsigned waits[1000], n = 0;
		for (unsigned i = 0; i < runs && cfg.quiet; i++) for (unsigned j = 0; j < 40 && n < 1000; j++) if (r[i].wait[j]) waits[n++] = r[i].wait[j];
		qsort(waits, n, sizeof(*waits), by_value);
		/* A block the cell lost must be sent again on the same link: at most 1.5 links a run. A release is not seen at all. */
		const bool ok = !blind && !crashed && !t[8] && !broken && t[0] * 100 >= cfg.min_ok * runs && (!(cfg.false_ack || cfg.moves) || 2 * t[10] <= 3 * runs) && (!(cfg.quiet || cfg.sr_hold == AGAIN) || t[10] <= runs + runs / 8) && (!cfg.warm || cfg.sr_hold != LONG || t[9] >= 175 * runs) && (!cfg.every || n * 100 >= 85 * 24 * runs) && !stuck &&
				claimed <= 3 + e[s_read] / 25;	/* blocks we acknowledged and never read */
		failed += !ok;
		printf("%-24s done %u/%u, attached %u, %.2f sign-ins, %.2f links, %u packets down, %u/%u ms, %u crashed%s %s\n", cfg.name, t[0], runs,
		       t[1], (double)t[2] / runs, (double)t[10] / runs, t[9], r[runs / 2].ms, r[runs * 9 / 10].ms, crashed,
		       t[8] ? ", KEYS MISUSED" : blind ? ", SENT WITHOUT ITS CELL" : broken ? ", BYTES WRONG" : stuck ? ", STUCK" : "", ok ? "ok" : "FAIL");
		printf("    %u bursts for %u grants, %u late; blocks in a burst %u, asked again %u of %u, small first %u; TA commands %u, "
		       "acknowledged %u; needless preambles %u; read %u, after %.1f ms, twice %u, acknowledged unread %u\n", t[5], t[4], t[3], e[s_burst], e[s_again],
		       e[s_repeats], e[s_small], t[6], t[7], e[s_needless], e[s_read], (double)e[s_delay] / MAX(e[s_read], 1U), e[s_twice], claimed);
		if (n) printf("    from packet to answer: %u ms (middle), %u (9 of 10), %u (longest) of %u%s\n", waits[n / 2], waits[n * 9 / 10], waits[n - 1], n, cfg.every ? ", no answer in 10 s: the rest of 24 a run" : "");
	}
	return failed != 0;
}
