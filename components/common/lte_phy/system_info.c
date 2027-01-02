/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>
#include <esp_sdr/dl_decode.h>
#include "lte_phy_internal.h"

static unsigned read_digits(struct rrc_bits *in, unsigned count)
{
	unsigned value = 0;
	for (unsigned i = 0; i < count; i++) value = 10 * value + rrc_read(in, 4);
	return value;
}

int esp_sdr_sib1_parse(const uint8_t *sib1, int size, struct esp_sdr_sib1_cell *out)
{
	static const uint8_t windows[] = {1, 2, 5, 10, 15, 20, 40};
	if (!sib1 || !out || size <= 0 || (size_t)size > SIZE_MAX / 8) return -EINVAL;
	*out = (struct esp_sdr_sib1_cell){0};
	struct rrc_bits in = {.bytes = sib1, .bits = (size_t)size * 8};
	if (rrc_read(&in, 2) != 1) return -ENOMSG;
	unsigned fields = rrc_read(&in, 3);
	bool csg = rrc_read(&in, 1);
	struct esp_sdr_sib1_cell cell = {.nplmn = rrc_read(&in, 3) + 1, .tdd = (fields & 2) != 0};
	if (cell.nplmn > 6) return -EBADMSG;
	for (int i = 0; i < cell.nplmn; i++) {
		int mcc = -1;
		if (rrc_read(&in, 1)) mcc = read_digits(&in, 3);
		int digits = rrc_read(&in, 1) + 2;
		int mnc = read_digits(&in, digits);
		rrc_read(&in, 1); /* cellReservedForOperatorUse */
		if (i == 0) {
			cell.mcc = mcc;
			cell.mnc = mnc;
			cell.mnc_digits = digits;
		}
	}
	rrc_read(&in, 16 + 28); /* trackingAreaCode, cellIdentity */
	cell.barred = rrc_read(&in, 1) == 0;
	rrc_read(&in, 2); /* intraFreqReselection and csg-Indication */
	if (csg) rrc_read(&in, 27);
	bool level_offset = rrc_read(&in, 1);
	rrc_read(&in, 6); /* q-RxLevMin */
	if (level_offset) rrc_read(&in, 3);
	if (fields & 4) rrc_read(&in, 6); /* p-Max */
	cell.band = rrc_read(&in, 6) + 1; /* freqBandIndicator */
	unsigned schedules = rrc_read(&in, 5) + 1;
	for (unsigned i = 0; i < schedules; i++) {
		unsigned period = rrc_read(&in, 3);
		if (period > 6) return -EBADMSG;
		if (i == 0) cell.si_period_frames = 8U << period;
		unsigned sibs = rrc_read(&in, 5);
		for (unsigned j = 0; j < sibs; j++) {
			bool extension = rrc_read(&in, 1);
			if (extension && rrc_read(&in, 1)) return -ENOTSUP;
			rrc_read(&in, extension ? 6 : 4);
		}
	}
	if (cell.tdd) rrc_read(&in, 7);
	unsigned window = rrc_read(&in, 3);
	cell.si_value_tag = rrc_read(&in, 5);
	if (in.truncated || window >= sizeof(windows)) return -EBADMSG;
	cell.si_window_ms = windows[window];
	*out = cell;
	return 0;
}

static unsigned uper_read_small(struct rrc_bits *in)
{
	if (!rrc_read(in, 1)) return rrc_read(in, 6);
	in->truncated = true;
	return 0;
}

static size_t uper_read_length(struct rrc_bits *in)
{
	size_t length = rrc_read(in, 8);
	if (length & 0x80U) {
		if (length & 0x40U) {
			in->truncated = true;
			return 0;
		}
		length = ((length & 0x3fU) << 8) | rrc_read(in, 8);
	}
	return length;
}

static void uper_skip_bits(struct rrc_bits *in, size_t count)
{
	if (count > in->bits - in->pos) {
		in->truncated = true;
		in->pos = in->bits;
	} else {
		in->pos += count;
	}
}

static void uper_skip_extensions(struct rrc_bits *in)
{
	const unsigned count = uper_read_small(in) + 1U;
	unsigned present = 0U;
	for (unsigned i = 0; i < count && !in->truncated; i++) present += rrc_read(in, 1);
	for (unsigned i = 0; i < present && !in->truncated; i++) {
		uper_skip_bits(in, 8U * uper_read_length(in));
	}
}

int esp_sdr_sib2_parse(const uint8_t *si, size_t size, struct esp_sdr_sib2_rach *out)
{
	if (!si || !out || size == 0 || size > SIZE_MAX / 8) return -EINVAL;
	struct rrc_bits in = {.bytes = si, .bits = size * 8};
	if (rrc_read(&in, 3) != 0) return -ENOMSG; /* SystemInformation-r8. */
	rrc_read(&in, 6); /* nonCriticalExtension and sib-TypeAndInfo list length. */
	if (rrc_read(&in, 5) != 0) return -ENOMSG; /* SIB2 is the first entry on this cell. */
	rrc_read(&in, 1); /* SIB2 extension flag. Its additions follow the base fields. */
	unsigned fields = rrc_read(&in, 2);
	if (fields & 2) {
		unsigned barring = rrc_read(&in, 2);
		rrc_read(&in, 1); /* ac-BarringForEmergency */
		if (barring & 2) rrc_read(&in, 12);
		if (barring & 1) rrc_read(&in, 12);
	}
	const bool extended = rrc_read(&in, 1); /* RadioResourceConfigCommonSIB. */
	const bool rach_ext = rrc_read(&in, 1) != 0U; /* RACH-ConfigCommon extensions. */
	bool group_a = rrc_read(&in, 1);
	unsigned preambles = 4 * (rrc_read(&in, 4) + 1);
	struct esp_sdr_sib2_rach rach = {.group_a_preambles = preambles};
	if (group_a) {
		const bool group_a_ext = rrc_read(&in, 1) != 0U;
		rach.group_a_preambles = 4 * (rrc_read(&in, 4) + 1);
		rrc_read(&in, 5); /* messageSizeGroupA and messagePowerOffsetGroupB. */
		if (group_a_ext) uper_skip_extensions(&in);
	}
	rrc_read(&in, 10); /* Power ramping parameters, preambleTransMax. */
	const unsigned window = rrc_read(&in, 3);
	rach.rar_window = window < 7 ? window + 2 : 10; /* ra-ResponseWindowSize: 2..8, 10 subframes. */
	rach.contention_timer = 8 * (rrc_read(&in, 3) + 1);
	rach.max_msg3_tx = rrc_read(&in, 3) + 1;
	if (rach_ext) uper_skip_extensions(&in);
	rrc_read(&in, 2); /* BCCH modification period. */
	rach.paging_cycle = (uint16_t)(32U << rrc_read(&in, 2));
	rach.paging_nb = (uint16_t)(128U >> rrc_read(&in, 3));
	rach.root = rrc_read(&in, 10);
	rach.prach_index = rrc_read(&in, 6);
	rach.high_speed = rrc_read(&in, 1);
	rach.zcz = rrc_read(&in, 4);
	rach.prach_rb = rrc_read(&in, 7);
	rrc_read(&in, 20); /* PDSCH and basic PUSCH configuration. */
	rach.group_hopping = rrc_read(&in, 1);
	rach.pusch_group = rrc_read(&in, 5);
	rach.sequence_hopping = rrc_read(&in, 1);
	rach.pusch_shift = rrc_read(&in, 3);
	rach.pucch_delta_shift = rrc_read(&in, 2) + 1;
	rach.pucch_cqi_prbs = rrc_read(&in, 7);
	rach.pucch_cs = rrc_read(&in, 3);
	rach.n1pucch = rrc_read(&in, 11);
	if (rrc_read(&in, 1)) { /* soundingRS-UL-ConfigCommon setup; srs-MaxUpPts takes no bits */
		rrc_read(&in, 1);
		rach.srs = (uint8_t)(0x80U | rrc_read(&in, 7));
		rach.srs_ack = rrc_read(&in, 1);
	}
	rrc_read(&in, 29); /* Common uplink power control. */
	rach.extended_ul_cp = rrc_read(&in, 1);
	if (in.truncated || rach.root > 837 || rach.group_a_preambles > preambles ||
	    rach.prach_rb > 94 || rach.pucch_delta_shift > 3 || rach.pucch_cqi_prbs > 98) {
		return -EBADMSG;
	}
	if (extended) uper_skip_extensions(&in);
	if ((fields & 1) && !in.truncated) {
		const bool timers_ext = rrc_read(&in, 1) != 0U;
		rrc_read(&in, 18); /* ue-TimersAndConstants */
		if (timers_ext) uper_skip_extensions(&in);
		const unsigned freq = rrc_read(&in, 2); /* ul-CarrierFreq, ul-Bandwidth, additionalSpectrumEmission */
		rrc_read(&in, (freq & 2 ? 16 : 0) + (freq & 1 ? 3 : 0) + 5);
		/* mbsfn-SubframeConfigList: one entry for every frame, a bit for each of subframes 1 2 3 6 7 8. */
		const unsigned entry = rrc_read(&in, 10), map = rrc_read(&in, 6);
		if (!in.truncated && entry == 0) rach.mbsfn = (uint16_t)((map & 1) << 8 | (map & 2) << 6 | (map & 4) << 4 |
									(map & 8) | (map & 16) >> 2 | (map & 32) >> 4);
	}
	*out = rach;
	return 0;
}

bool esp_sdr_srs_subframe(const struct esp_sdr_sib2_rach *c, unsigned sf)
{
	/* Bit n: subframe n; those with a period of 1, 2 or 5 written out. */
	static const uint16_t at[16] = {0x3ff, 0x155, 0x2aa, 0x021, 0x042, 0x084, 0x108, 0x063, 0x18c, 0x001, 0x002, 0x004, 0x008, 0x15f, 0x17f, 0};
	return c->srs && (at[c->srs & 15U] >> sf % 10U & 1U);
}

bool esp_sdr_srs_cuts(const struct esp_sdr_sib2_rach *c, unsigned nprb, unsigned sf, unsigned rb, unsigned n)
{
	/* 36.211 5.5.3.2: m_SRS,0 for 41 to 60, 61 to 80 and 81 to 110 blocks, in the middle. */
	static const uint8_t band[3][8] = {
		{48, 48, 40, 36, 32, 24, 20, 16},
		{72, 64, 60, 48, 48, 40, 36, 32},
		{96, 96, 80, 72, 64, 60, 48, 48},
	};
	const unsigned wide = band[(nprb > 60U) + (nprb > 80U)][c->srs >> 4 & 7U], first = nprb / 2U - wide / 2U;
	return esp_sdr_srs_subframe(c, sf) && rb < first + wide && rb + n > first;
}

unsigned esp_sdr_paging_wait(const struct esp_sdr_sib2_rach *c, unsigned id, unsigned sfn, unsigned sf)
{
	static const uint8_t places[3][4] = {{9}, {4, 9}, {0, 4, 5, 9}};
	const unsigned cycle = c->paging_cycle, all = cycle * c->paging_nb / 32U, frames = all < cycle ? all : cycle, some = all < cycle ? 1 : c->paging_nb / 32U;
	const unsigned at = 10U * (cycle / frames * (id % frames)) + places[some / 2U][id / frames % some];
	return (at + 10U * cycle - (10U * sfn + sf) % (10U * cycle)) % (10U * cycle);
}

bool esp_sdr_paged(const uint8_t *pcch, size_t size, const uint8_t tmsi[5])
{
	struct rrc_bits in = {.bytes = pcch, .bits = size * 8};
	if (rrc_read(&in, 1) || !rrc_read(&in, 1)) return false; /* Paging, with a list */
	rrc_read(&in, 3);
	for (unsigned left = rrc_read(&in, 4) + 1U; left && !in.truncated; left--) {
		const bool more = rrc_read(&in, 1), other = rrc_read(&in, 1), imsi = rrc_read(&in, 1);
		bool same = !imsi;
		if (more || other) return false; /* later releases' */
		if (imsi) for (unsigned digits = rrc_read(&in, 4) + 6U; digits; digits--) rrc_read(&in, 4);
		else for (unsigned i = 0; i < 5; i++) same &= rrc_read(&in, 8) == tmsi[i];
		rrc_read(&in, 1); /* cn-Domain */
		if (same && !in.truncated) return true;
	}
	return false;
}

bool esp_sdr_prach_format0_opportunity(unsigned index, unsigned sfn, unsigned subframe)
{
	/* FDD format 0, TS 36.211 table 5.7.1-2; bits 0-9 are subframes. */
	static const uint16_t subframes[] = {
		0x002, 0x010, 0x080, 0x002, 0x010, 0x080, 0x042, 0x084,
		0x108, 0x092, 0x124, 0x248, 0x155, 0x2aa, 0x3ff, 0x200,
	};
	if (index >= sizeof(subframes) / sizeof(subframes[0]) || subframe >= 10 ||
	    ((index < 3 || index == 15) && (sfn & 1))) return false;
	return (subframes[index] >> subframe) & 1;
}
