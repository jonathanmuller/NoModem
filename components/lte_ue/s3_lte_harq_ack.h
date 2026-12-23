#ifndef S3_LTE_HARQ_ACK_H
#define S3_LTE_HARQ_ACK_H

#include <stdbool.h>
#include <stdint.h>

/* Outcome of one UL grant's HARQ bookkeeping in ul_commit_grant(). */
enum s3_lte_harq_ack_action {
	S3_LTE_HARQ_ACK_NONE = 0,
	S3_LTE_HARQ_ACK_FRESH_TOGGLE, /* NDI differs, fresh ACK for the stored TB */
	S3_LTE_HARQ_ACK_STALE_TOGGLE, /* NDI differs but skipped/old/too late: no ACK credit */
	S3_LTE_HARQ_ACK_WAIT_RETX,    /* same NDI on an unacknowledged TB: wait for a resend */
};

/* Update the per-process pending-retransmission bit for one grant. A stale NDI toggle keeps/sets the bit so
 * later toggles before an actual PUSCH fire (which clears it) cannot be mistaken for a fresh ACK. */
static inline unsigned s3_lte_harq_ack_update(uint8_t *again, unsigned process, bool has_block, bool stale,
					      bool phich_nack, unsigned block_ndi, uint32_t block_tx_sf,
					      uint32_t sf, unsigned grant_ndi, uint32_t harq_ack_sf,
					      bool pending_block)
{
	const uint8_t bit = (uint8_t)(1U << process);
	/* A PHICH NACK says the eNB did not decode this TB: a later NDI toggle is a new TB/flush, not its ACK. */
	const bool fresh = has_block && !stale && !phich_nack && block_ndi <= 1U && !(*again & bit) &&
			   block_tx_sf != 0U && sf >= block_tx_sf && sf - block_tx_sf <= harq_ack_sf;

	if (has_block && grant_ndi != block_ndi) {
		if (fresh) {
			*again &= (uint8_t)~bit;
			return S3_LTE_HARQ_ACK_FRESH_TOGGLE;
		}
		*again |= bit;
		return S3_LTE_HARQ_ACK_STALE_TOGGLE;
	}
	*again &= (uint8_t)~bit;
	if (pending_block) {
		*again |= bit;
		return S3_LTE_HARQ_ACK_WAIT_RETX;
	}
	return S3_LTE_HARQ_ACK_NONE;
}

/* The actual PUSCH transmission clears the pending-retransmission bit. */
static inline void s3_lte_harq_fired(uint8_t *again, unsigned process)
{
	*again &= (uint8_t)~(1U << process);
}

#endif
