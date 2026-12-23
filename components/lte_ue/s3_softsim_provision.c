/* SPDX-License-Identifier: AGPL-3.0-or-later */

#include "lte_ue_priv.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "uicc/utils.h"

/* The loaded profile (RAM: a reset empties it); SQN state and session live in RTC memory. */
static struct s3_softsim_profile loaded_profile;

/* Remote SIM (PC/USIM APDU proxy over the USB console): the profile carries only the IMSI. AUTHENTICATE is
 * sent to the PC as "@SIMAUTH <id> <rand><autn>" and the PC answers "@SIMRSP <id> OK <res> <ck> <ik>",
 * "@SIMRSP <id> AUTS <auts>" or "@SIMRSP <id> ERR <sw>". Polling is non-blocking; the attach loop keeps
 * running while the card exchange is in flight. */
#define REMOTE_SIM_LINE_MAX 192U
#define REMOTE_SIM_TIMEOUT_US 1500000

static enum s3_sim_mode sim_mode = S3_SIM_NONE;
static char active_apn[S3_LTE_NAS_APN_MAX + 1];

/* Configured SoftSIM default APN. The lab/real-USIM build leaves CONFIG_LTE_NAS_APN empty; a Monogoto
 * SoftSIM build may set it, or the console can override it with s3_softsim_set_apn(). */
static void active_apn_set(const char *apn)
{
	ss_memzero(active_apn, sizeof(active_apn));
	if (apn && apn[0] && s3_lte_nas_apn_valid(apn)) {
		const size_t n = strnlen(apn, sizeof(active_apn) - 1);
		memcpy(active_apn, apn, n);
		active_apn[n] = '\0';
	}
}

static void softsim_default_apn(void)
{
	static const char apn[] = S3_LTE_NAS_APN;

	active_apn_set(s3_lte_nas_apn_valid(apn) ? apn : "");
}

static struct {
	bool pending, done, overflow;
	uint32_t id;
	uint8_t rand[16], autn[16];
	int64_t started_us;
	int result;
	char line[REMOTE_SIM_LINE_MAX];
	size_t line_len;
	struct s3_softsim_response response;
} remote;

static void remote_reset(void)
{
	ss_memzero(&remote, sizeof(remote));
}

static int remote_hex_decode(const char *hex, uint8_t *out, size_t max, size_t *out_len)
{
	const size_t n = strlen(hex);

	if (n % 2 != 0 || n / 2 > max) return -1;
	for (size_t i = 0; i < n / 2; i++) {
		unsigned v = 0;
		for (int k = 0; k < 2; k++) {
			const char c = hex[2 * i + k];
			unsigned d;
			if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
			else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
			else return -1;
			v = v << 4 | d;
		}
		out[i] = (uint8_t)v;
	}
	*out_len = n / 2;
	return 0;
}

static void remote_handle_line(char *line)
{
	char *save = NULL;
	char *tag = strtok_r(line, " \t", &save);
	char *id = strtok_r(NULL, " \t", &save);
	char *kind = strtok_r(NULL, " \t", &save);

	if (!tag || strcmp(tag, "@SIMRSP") != 0 || !id || !kind || !remote.pending || remote.done) return;
	char *end = NULL;
	const unsigned long got = strtoul(id, &end, 16);
	if (!end || *end || got != remote.id) return;
	if (strcmp(kind, "OK") == 0) {
		char *res = strtok_r(NULL, " \t", &save);
		char *ck = strtok_r(NULL, " \t", &save);
		char *ik = strtok_r(NULL, " \t", &save);
		size_t res_len = 0, ck_len = 0, ik_len = 0;
		if (!res || !ck || !ik ||
		    remote_hex_decode(res, remote.response.res, sizeof(remote.response.res), &res_len) != 0 ||
		    remote_hex_decode(ck, remote.response.ck, sizeof(remote.response.ck), &ck_len) != 0 ||
		    remote_hex_decode(ik, remote.response.ik, sizeof(remote.response.ik), &ik_len) != 0 ||
		    res_len < 4 || ck_len != 16 || ik_len != 16) return;
		remote.response.res_len = (uint8_t)res_len;
		remote.result = 0;
	} else if (strcmp(kind, "AUTS") == 0) {
		char *auts = strtok_r(NULL, " \t", &save);
		size_t auts_len = 0;
		if (!auts ||
		    remote_hex_decode(auts, remote.response.auts, sizeof(remote.response.auts), &auts_len) != 0 ||
		    auts_len != 14) return;
		remote.result = -EAGAIN;
	} else if (strcmp(kind, "ERR") == 0) {
		remote.result = -EACCES;
	} else {
		return;
	}
	remote.done = true;
}

static void remote_poll(void)
{
	int ch;

	while ((ch = sdr_console_getc()) >= 0) {
		if (ch == '\r') continue;
		if (ch == '\n') {
			remote.line[remote.line_len < sizeof(remote.line) ? remote.line_len : sizeof(remote.line) - 1] = '\0';
			if (!remote.overflow && remote.pending && !remote.done) remote_handle_line(remote.line);
			remote.line_len = 0;
			remote.overflow = false;
			continue;
		}
		if (remote.line_len < sizeof(remote.line) - 1) remote.line[remote.line_len++] = (char)ch;
		else remote.overflow = true;
	}
}

int s3_softsim_remote_authenticate(const uint8_t rand[16], const uint8_t autn[16],
				   struct s3_softsim_response *response)
{
	if (!response) return -EINVAL;
	if (sim_mode != S3_SIM_REMOTE) return -ENODATA;
	if (!remote.pending || memcmp(remote.rand, rand, 16) != 0 || memcmp(remote.autn, autn, 16) != 0) {
		static const char hex[] = "0123456789ABCDEF";
		char req[96];
		size_t at = 0;
		remote.pending = true;
		remote.done = false;
		remote.overflow = false;
		remote.line_len = 0;
		remote.id = remote.id + 1U ? remote.id + 1U : 1U;
		memcpy(remote.rand, rand, 16);
		memcpy(remote.autn, autn, 16);
		remote.started_us = esp_timer_get_time();
		memcpy(req + at, "@SIMAUTH ", 9);
		at += 9;
		for (int i = 7; i >= 0; i--) req[at++] = hex[(remote.id >> (4 * i)) & 0xF];
		req[at++] = ' ';
		for (unsigned i = 0; i < 16; i++) {
			req[at++] = hex[rand[i] >> 4];
			req[at++] = hex[rand[i] & 0xF];
		}
		for (unsigned i = 0; i < 16; i++) {
			req[at++] = hex[autn[i] >> 4];
			req[at++] = hex[autn[i] & 0xF];
		}
		req[at++] = '\n';
		(void)sdr_console_write(req, at);
	}
	remote_poll();
	if (remote.done) {
		const int rc = remote.result;
		ss_memzero(response, sizeof(*response));
		if (rc == 0) *response = remote.response;
		else if (rc == -EAGAIN) memcpy(response->auts, remote.response.auts, sizeof(response->auts));
		ss_memzero(&remote.response, sizeof(remote.response));
		remote.pending = false;
		remote.done = false;
		return rc;
	}
	if (esp_timer_get_time() - remote.started_us >= REMOTE_SIM_TIMEOUT_US) {
		remote.pending = false;
		remote.done = false;
		return -EIO;
	}
	return -EINPROGRESS;
}

bool s3_softsim_remote_active(void)
{
	return sim_mode == S3_SIM_REMOTE;
}

/* USIM SQN state (TS 33.102 C.2) in RTC slow memory; a tagged checksum tells it from power-on noise. */
#define SQN_STATE_MAGIC 0x53514e31U /* "SQN1" */
static SDR_RTC_NOINIT struct {
	uint32_t magic, check;
	struct s3_softsim_sequence sequence;
} sqn_state;

static uint32_t sqn_check(void)
{
	const uint8_t *bytes = (const uint8_t *)&sqn_state.sequence;
	uint32_t hash = 2166136261U;
	for (size_t i = 0; i < sizeof(sqn_state.sequence); i++) hash = (hash ^ bytes[i]) * 16777619U;
	return hash;
}

static void sqn_reset(void)
{
	ss_memzero(&sqn_state.sequence, sizeof(sqn_state.sequence));
	sqn_state.check = sqn_check();
	sqn_state.magic = SQN_STATE_MAGIC;
}

/* One attach's SRB1 session (NAS/AS security, PDCP COUNTs, bearer) in RTC slow memory; CK, IK, K_eNB never kept.
 * Serving network defaults to menuconfig's PLMN (LTE_CELL_MCC/MNC) until SIB1's is set. The magic also covers the
 * layout including the active APN, so stale RTC bytes from an older image are cleared. */
#define SESSION_MAGIC 0x53524233U /* "SRB3": SRB1 session with apn[] */
static SDR_RTC_NOINIT struct {
	uint32_t magic;
	struct s3_lte_srb1_session s;
} session_state;

static struct s3_lte_srb1_session *session(void)
{
	struct s3_lte_srb1_session *s = &session_state.s;
	if (session_state.magic != SESSION_MAGIC) {
		ss_memzero(&session_state, sizeof(session_state));
		s3_lte_srb1_session_start(s);
		(void)s3_lte_serving_network(CONFIG_LTE_CELL_MCC, CONFIG_LTE_CELL_MNC, CONFIG_LTE_CELL_MNC_DIGITS,
					     s->nas.sn_id);
		session_state.magic = SESSION_MAGIC;
	}
	s->nas.ue_eea = S3_LTE_NAS_UE_EEA;
	s->nas.ue_eia = S3_LTE_NAS_UE_EIA;
	s->srb2_tx = false; /* The rach_msg3 UL path sends on LCID 1 only. */
	return s;
}

/* Start a new attach session and put the active subscriber's APN into its RTC copy. */
static void session_reset(void)
{
	struct s3_lte_srb1_session *s = session();

	s3_lte_srb1_session_start(s);
	ss_memzero(s->apn, sizeof(s->apn));
	if (active_apn[0]) {
		const size_t n = strnlen(active_apn, sizeof(s->apn) - 1);
		memcpy(s->apn, active_apn, n);
		s->apn[n] = '\0';
	}
}

static struct s3_lte_nas_sec *nas_sec(void)
{
	return &session()->nas;
}

/* The default bearer's user plane, restarted every attach (K_UPenc stays in the AS context). */
static struct s3_lte_up up_state;

static struct s3_lte_up_store up_store;

int s3_softsim_udp_query(const uint8_t **pdu)
{
	struct s3_lte_srb1_session *s = session();
	struct s3_lte_up *up = &up_state;
	int rc = s3_lte_up_start(up, &s->bearer, &s->as);
	if (rc == 0) {
		uint32_t random[2];
		sdr_random_fill(random, sizeof(random));
		rc = s3_lte_up_dns_query(up, &s->as, S3_LTE_UP_DNS_NAME, (uint16_t)random[0],
					 (uint16_t)(49152U + (random[0] >> 16) % 16384U),
					 (uint16_t)random[1]);
	}
	if (rc < 0) {
		up->state = S3_LTE_UP_IDLE;
		up->ul_size = 0;
		up->error = (int8_t)MAX(rc, INT8_MIN);
	} else if (pdu) {
		*pdu = up->ul_pdu;
	}
	up->tried = 1;
	return rc;
}

/* Hold mode (lte_ue_hold in lte_ue.h) */

/* Two packet slots (PDCP header + IP), alternating; started: link up told. */
static uint8_t hold_slot[2][S3_LTE_PDCP_DRB_HEADER + LTE_UE_HOLD_MTU];
static bool hold_started;
static const struct lte_ue_hold *hold_hooks;

void s3_softsim_hold_set(const struct lte_ue_hold *hold)
{
	hold_hooks = hold;
}

bool s3_softsim_hold_keep(void)
{
	const struct lte_ue_hold *h = hold_hooks;
	return !h || !h->keep || h->keep(h->arg);
}

/* The next packet from the hold's source behind the PDCP header: its size, 0 none. */
static size_t hold_take(uint8_t *slot)
{
	const struct lte_ue_hold *h = hold_hooks;
	return h && h->next_ul ? h->next_ul(h->arg, slot + S3_LTE_PDCP_DRB_HEADER, LTE_UE_HOLD_MTU) : 0U;
}

int s3_softsim_hold_first(const uint8_t **pdu)
{
	struct s3_lte_srb1_session *s = session();
	struct s3_lte_up *up = &up_state;
	const struct lte_ue_hold *h = hold_hooks;
	if (!hold_started) {
		int rc = s3_lte_up_start(up, &s->bearer, &s->as);
		memset(&up_store, 0, sizeof(up_store));
		up->store = &up_store;
		up->tried = 1;
		if (rc < 0) {
			up->error = (int8_t)MAX(rc, INT8_MIN);
			return rc;
		}
		hold_started = true;
		up->held = true;	/* hold mode: the DL watch past the first reply, the open-SDU NACK */
		if (h && h->up) h->up(h->arg, up->ue_ip, up->dns_ip);
		return -EAGAIN;
	}
	const size_t n = hold_take(hold_slot[0]);
	if (!n) return -EAGAIN;
	const int rc = s3_lte_up_ip_first(up, &s->as, hold_slot[0], sizeof(hold_slot[0]),
					  hold_slot[0] + S3_LTE_PDCP_DRB_HEADER, n);
	if (rc < 0) up->error = (int8_t)MAX(rc, INT8_MIN);
	else if (pdu) *pdu = hold_slot[0];
	return rc;
}

int s3_softsim_hold_next(unsigned k, unsigned delta)
{
	uint8_t *slot = hold_slot[k & 1U];
	const struct s3_lte_srb1_tx *tx = &up_state.tx;
	if (tx->submitted < tx->length) return -EBUSY;	/* before taking a packet off the source */
	const size_t n = hold_take(slot);
	if (!n) return -EAGAIN;
	return s3_lte_up_ip_next(&up_state, &session()->as, slot, sizeof(hold_slot[0]),
				 slot + S3_LTE_PDCP_DRB_HEADER, n, k, delta);
}

void s3_softsim_udp_swap(struct s3_lte_srb1_tx *tx)
{
	s3_lte_up_swap_tx(&up_state, tx);
}

int s3_softsim_udp_rx_mac(const uint8_t *mac, size_t size, unsigned delta)
{
	if (up_state.state == S3_LTE_UP_IDLE) return 0;
	return s3_lte_up_rx_mac(&up_state, &session()->as, mac, size, delta);
}

bool s3_softsim_udp_status_due(unsigned delta)
{
	return up_state.state != S3_LTE_UP_IDLE &&
	       (up_state.rx.status_needed || s3_lte_up_nack_due(&up_state, delta));
}

int s3_softsim_udp_status(uint8_t *out, size_t capacity)
{
	if (up_state.state == S3_LTE_UP_IDLE) return 0;
	return s3_lte_up_status(&up_state, out, capacity);
}

struct s3_lte_up *s3_softsim_udp(void)
{
	return &up_state;
}

void s3_softsim_udp_status_sent(const uint8_t *pdu, size_t size, unsigned delta)
{
	s3_lte_up_status_sent(&up_state, pdu, size, delta);
}

void s3_softsim_udp_resend_start(void)
{
	if (up_state.state != S3_LTE_UP_IDLE) s3_lte_up_resend_start(&up_state);
}

static unsigned udp_resend_loops(void)
{
	return S3_SOFTSIM_UDP_RESEND_LOOPS + (up_state.watch ? S3_LTE_UP_POLLS + 1U : 0U);
}

bool s3_softsim_udp_resend_due(void)
{
	const struct s3_lte_rlc_retx *r = &up_state.retx;
	return up_state.state != S3_LTE_UP_IDLE && r->enabled && r->queued && r->loops < udp_resend_loops();
}

void s3_softsim_udp_knocked(void)
{
	s3_lte_srb1_knocked(&up_state.tx);
	struct s3_lte_rlc_retx *r = &up_state.retx;
	r->loops = (uint8_t)MIN(r->loops, udp_resend_loops() - 2U);
}

void s3_softsim_udp_resend_done(int sr, int seed)
{
	struct s3_lte_rlc_retx *r = &up_state.retx;
	r->loops++;
	for (unsigned i = 0; i < r->logs; i++) {
		struct s3_lte_rlc_retx_log *row = &r->log[i];
		if (row->result == S3_LTE_RLC_RETX_MAX || row->seed >= 0) continue;
		row->sr = (int16_t)sr;
		row->seed = (int16_t)seed;
		row->result = sr < 0 ? S3_LTE_RLC_RETX_NO_SR : seed < 0 ? S3_LTE_RLC_RETX_NO_SEED :
			      S3_LTE_RLC_RETX_UNSENT;
	}
}

int s3_softsim_set_serving_plmn(unsigned mcc, unsigned mnc, unsigned mnc_digits)
{
	uint8_t sn_id[3];
	int rc = s3_lte_serving_network(mcc, mnc, mnc_digits, sn_id);
	if (rc == 0) memcpy(nas_sec()->sn_id, sn_id, sizeof(sn_id));
	return rc;
}

static void sqn_load(void)
{
	if (sqn_state.magic != SQN_STATE_MAGIC || sqn_state.check != sqn_check()) sqn_reset();
}

int s3_softsim_answer_srb1(uint8_t *pdcp, size_t size, struct s3_lte_srb1_event *ev,
			   struct s3_lte_nas_dl *msg, uint8_t *auth, uint8_t *out,
			   size_t capacity)
{
	if (sim_mode == S3_SIM_NONE || !loaded_profile.imsi[0]) return -ENODATA;
	sqn_load();
	int rc = s3_lte_srb1_answer(session(), &loaded_profile, &sqn_state.sequence, pdcp, size,
				    ev, msg, auth, out, capacity);
	sqn_state.check = sqn_check();
	return rc;
}

int s3_softsim_srb1_followup(struct s3_lte_srb1_event *ev, uint8_t *out, size_t capacity)
{
	return s3_lte_srb1_followup(session(), ev, out, capacity);
}

const struct s3_lte_bearer *s3_softsim_bearer(void)
{
	const struct s3_lte_srb1_session *s = session();
	return (s->bearer.flags & S3_LTE_BEARER_ACCEPTED) ? &s->bearer : NULL;
}

const struct s3_lte_ded *s3_softsim_ded(void)
{
	const struct s3_lte_srb1_session *s = session();
	return s->ded.n ? &s->ded : NULL;
}

int s3_softsim_prepare_attach(uint8_t transaction, bool pdn_pco, uint8_t *out, size_t capacity)
{
	if (sim_mode == S3_SIM_NONE || !loaded_profile.imsi[0]) return -ENODATA;
	/* A new attach: no security context, PDCP COUNTs from the start. */
	session_reset();
	ss_memzero(&up_state, sizeof(up_state));
	hold_started = false;	/* hold mode: this try's bearer tells the link up again */
	const struct s3_lte_attach_request request = {
		.imsi = loaded_profile.imsi, .transaction = transaction, .plmn_index = 1,
		.eea_algorithms = S3_LTE_NAS_UE_EEA, .eia_algorithms = S3_LTE_NAS_UE_EIA,
		.apn = active_apn, .pdn_pco = pdn_pco,
	};
	return s3_lte_attach_srb1(&request, out, capacity);
}

int s3_softsim_install(const char *hex, size_t len)
{
	struct s3_softsim_profile candidate = {0};
	int rc = !hex || len > S3_SOFTSIM_HEX_MAX ? -EINVAL : s3_softsim_decode(hex, len, &candidate);

	if (rc == 0) s3_softsim_set(&candidate);
	s3_softsim_profile_clear(&candidate);
	return rc;
}

void s3_softsim_set(const struct s3_softsim_profile *profile)
{
	if (!profile) return;
	s3_softsim_profile_clear(&loaded_profile);
	loaded_profile = *profile;
	sim_mode = S3_SIM_SOFTSIM;
	remote_reset();
	sqn_reset();
	softsim_default_apn();
	session_reset();
	ss_memzero(&up_state, sizeof(up_state));
	hold_started = false;
}

bool s3_softsim_loaded(void)
{
	return sim_mode != S3_SIM_NONE;
}

enum s3_sim_mode s3_softsim_mode(void)
{
	return sim_mode;
}

const char *s3_softsim_apn(void)
{
	return active_apn;
}

int s3_softsim_set_apn(const char *apn)
{
	const char *value = apn && strcmp(apn, "default") != 0 ? apn : "";

	if (!s3_lte_nas_apn_valid(value)) return -EINVAL;
	if (sim_mode == S3_SIM_REMOTE) return value[0] ? -EPERM : 0;
	if (sim_mode == S3_SIM_NONE) return value[0] ? -ENODATA : 0;
	active_apn_set(value);
	session_reset();
	ss_memzero(&up_state, sizeof(up_state));
	hold_started = false;
	return 0;
}

void s3_softsim_clear(void)
{
	s3_softsim_profile_clear(&loaded_profile);
	sim_mode = S3_SIM_NONE;
	remote_reset();
	sqn_reset();
	active_apn_set("");
	session_reset();
	ss_memzero(&up_state, sizeof(up_state));
	hold_started = false;
}

int s3_softsim_remote_off(void)
{
	if (sim_mode == S3_SIM_SOFTSIM) return -EBUSY;
	if (sim_mode == S3_SIM_REMOTE) {
		s3_softsim_clear();
		return 0;
	}
	remote_reset();
	return 0;
}

int s3_softsim_install_remote(const char *imsi, size_t len)
{
	if (!imsi || len != 15) return -EINVAL;
	for (size_t i = 0; i < len; i++) {
		if (imsi[i] < '0' || imsi[i] > '9') return -EINVAL;
	}
	struct s3_softsim_profile profile;

	ss_memzero(&profile, sizeof(profile));
	memcpy(profile.imsi, imsi, len);
	s3_softsim_profile_clear(&loaded_profile);
	loaded_profile = profile;
	s3_softsim_profile_clear(&profile);
	sim_mode = S3_SIM_REMOTE;
	remote_reset();
	sqn_reset();
	active_apn_set("");
	session_reset();
	ss_memzero(&up_state, sizeof(up_state));
	hold_started = false;
	return 0;
}
