#ifndef S3_LTE_EVRING_H
#define S3_LTE_EVRING_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

/* Bounded diagnostic event ring. It wraps (keeping the latest events) so a long auth/SMC attempt cannot
 * fill it and drop the late post-SMC events needed for diagnosis. */
enum { S3_LTE_EVRING_MAX = 1024 };

struct s3_lte_diag_event {
	uint8_t kind;
	uint16_t a, b, c;
};

struct s3_lte_evring {
	struct s3_lte_diag_event ev[S3_LTE_EVRING_MAX];
	uint16_t head;
	uint16_t count;
};

static inline void s3_lte_evring_clear(struct s3_lte_evring *r)
{
	r->head = 0;
	r->count = 0;
}

static inline void s3_lte_evring_add(struct s3_lte_evring *r, unsigned kind, unsigned a, unsigned b,
				     unsigned c)
{
	uint16_t slot;

	if (r->count < S3_LTE_EVRING_MAX) {
		slot = (uint16_t)((r->head + r->count) % S3_LTE_EVRING_MAX);
		r->count++;
	} else {
		slot = r->head;
		r->head = (uint16_t)((r->head + 1U) % S3_LTE_EVRING_MAX);
	}
	r->ev[slot] = (struct s3_lte_diag_event){.kind = (uint8_t)kind, .a = (uint16_t)a,
						 .b = (uint16_t)b, .c = (uint16_t)c};
}

static inline const struct s3_lte_diag_event *s3_lte_evring_at(const struct s3_lte_evring *r, unsigned i)
{
	if (i >= r->count) return NULL;
	return &r->ev[(r->head + i) % S3_LTE_EVRING_MAX];
}

/* ev35/ev36: one answer outcome per received PDU. -EINPROGRESS is only a poll of the same unpopped PDU,
 * so it must not append an event on every session-loop iteration. */
static inline void s3_lte_diag_answer(struct s3_lte_evring *r, uint32_t sf, int n, int rrc,
				      unsigned check, unsigned nas, unsigned reply, unsigned msg_type,
				      bool rrc_smc, unsigned eea, unsigned eia, unsigned transaction)
{
	if (n == -EINPROGRESS) return;
	const unsigned b = ((unsigned)n & 0xffU) | ((unsigned)(uint8_t)rrc << 8);
	const unsigned c = ((unsigned)check & 3U) | (((unsigned)nas & 3U) << 2) |
			   (((unsigned)reply & 0xfU) << 4) | (((unsigned)msg_type & 0xffU) << 8);

	s3_lte_evring_add(r, 35, sf, b, c);
	if (rrc_smc)
		s3_lte_evring_add(r, 36, sf, (unsigned)eea | ((unsigned)eia << 8),
				  ((unsigned)check & 3U) | (((unsigned)transaction & 3U) << 2));
}

/* ev37: parsed NAS Security Mode Command optional IEs (what the network asked for) and replay.
 * ev38: SMC Complete queued for SRB1: PDCP length n, next RLC SN, selected algorithms and IMEISV request. */
static inline void s3_lte_diag_smc(struct s3_lte_evring *r, uint32_t sf, unsigned eea, unsigned eia,
				   unsigned imeisv_request, unsigned ksi, unsigned security,
				   unsigned caps0, unsigned caps1)
{
	const unsigned b = (eea & 7U) | ((eia & 7U) << 3) | ((imeisv_request & 7U) << 6) |
			   ((ksi & 0xfU) << 9) | ((security & 7U) << 13);
	const unsigned c = (caps0 & 0xffU) | ((caps1 & 0xffU) << 8);

	s3_lte_evring_add(r, 37, sf, b, c);
}

static inline void s3_lte_diag_smc_reply(struct s3_lte_evring *r, uint32_t sf, unsigned n,
					 unsigned next_sequence, unsigned eea, unsigned eia,
					 unsigned imeisv_request)
{
	const unsigned b = (n & 0xffU) | ((imeisv_request & 1U) << 8);
	const unsigned c = (next_sequence & 0x3ffU) | ((eea & 7U) << 10) | ((eia & 7U) << 13);

	s3_lte_evring_add(r, 38, sf, b, c);
}

/* ev41: NAS/RRC answer protection outcome (type, security header, integrity result, PDCP check, n, cause). */
static inline void s3_lte_diag_protect(struct s3_lte_evring *r, uint32_t sf, int n, unsigned msg_type,
				       unsigned security, unsigned integrity, unsigned check,
				       unsigned cause)
{
	if (n == -EINPROGRESS) return;
	const unsigned b = (msg_type & 0xffU) | ((security & 0xfU) << 8) |
			   ((integrity & 3U) << 12) | ((check & 3U) << 14);
	const unsigned c = ((unsigned)n & 0xffU) | ((cause & 0xffU) << 8);

	s3_lte_evring_add(r, 41, sf, b, c);
}

/* ev43: UL RLC STATUS queued for a downlink poll: ACK_SN, NACK count, PDU bytes, VR(H). */
static inline void s3_lte_diag_status_queued(struct s3_lte_evring *r, uint32_t sf, unsigned ack_sn,
					     unsigned nacks, unsigned bytes, unsigned vr_h)
{
	const unsigned b = (ack_sn & 0x3ffU) | ((nacks & 0x3fU) << 10);
	const unsigned c = (bytes & 0xffU) | ((vr_h & 0xffU) << 8);

	s3_lte_evring_add(r, 43, sf, b, c);
}

/* ev44: SRB1 UL RLC control PDU fired: size, PHR/pad/BSR flags, first two PDU bytes. */
static inline void s3_lte_diag_ul_control(struct s3_lte_evring *r, uint32_t sf, unsigned size,
					  bool phr, bool pad, bool bsr, unsigned pdu0, unsigned pdu1)
{
	const unsigned b = (size & 0xffU) | ((phr ? 1U : 0U) << 8) | ((pad ? 1U : 0U) << 9) |
			   ((bsr ? 1U : 0U) << 10);
	const unsigned c = (pdu0 & 0xffU) | ((pdu1 & 0xffU) << 8);

	s3_lte_evring_add(r, 44, sf, b, c);
}

/* ev45: SRB1 UL RLC DATA PDU fired: SN, new/BSR/poll/resend flags, PDCP offset and byte count. */
static inline void s3_lte_diag_ul_data(struct s3_lte_evring *r, uint32_t sf, unsigned sequence,
				       bool new_pdu, bool bsr, bool poll, bool resend,
				       unsigned offset, unsigned bytes)
{
	const unsigned b = (sequence & 0x3ffU) | ((new_pdu ? 1U : 0U) << 10) |
			   ((bsr ? 1U : 0U) << 11) | ((poll ? 1U : 0U) << 12) |
			   ((resend ? 1U : 0U) << 13);
	const unsigned c = (offset & 0x7fU) | ((bytes & 0x7fU) << 7);

	s3_lte_evring_add(r, 45, sf, b, c);
}

#endif
