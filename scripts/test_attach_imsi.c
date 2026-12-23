/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host check of the IMSI in the EPS Attach Request (TS 24.301 9.9.3.12), 6 to 15 digits:
 * cc -std=gnu11 -Wall -Wextra -Icomponents/modem/lte_ue scripts/test_attach_imsi.c components/modem/lte_ue/s3_lte_attach.c && ./a.out */
#include <stdio.h>
#include <string.h>

#include "s3_lte_attach.h"

static int bad;

/* id: the EPS mobile identity expected, its length octet first; NULL: refused. */
static void check(const char *imsi, bool pdn_pco, const uint8_t *id)
{
	static const uint8_t head[] = {0x07, 0x41, 0x71}, capability[] = {2, 0xa0, 0x20};
	static const uint8_t esm[] = {0, 5, 0x02, 0x01, 0xd0, 0x11, 0xd1};
	static const uint8_t esm_pco[] = {0, 10, 0x02, 0x01, 0xd0, 0x11, 0x27, 4, 0x80, 0x00, 0x0d, 0x00};
	const struct s3_lte_attach_request request = {.imsi = imsi, .transaction = 2, .plmn_index = 1,
						      .eea_algorithms = 0xa0, .eia_algorithms = 0x20, .pdn_pco = pdn_pco};
	uint8_t want[64], out[64], nas[64] = {0};
	size_t n = 0;
	int len = s3_lte_attach_setup_complete(&request, out, sizeof(out));

	if (id) {
		memcpy(want, head, sizeof(head)), n = sizeof(head);
		memcpy(want + n, id, id[0] + 1U), n += id[0] + 1U;
		memcpy(want + n, capability, sizeof(capability)), n += sizeof(capability);
		memcpy(want + n, pdn_pco ? esm_pco : esm, pdn_pco ? sizeof(esm_pco) : sizeof(esm));
		n += pdn_pco ? sizeof(esm_pco) : sizeof(esm);
	}
	/* The NAS octets start one bit into out[2], after their length. */
	for (size_t i = 0; len > 0 && i < (size_t)len - 3; i++) nas[i] = (uint8_t)(out[2 + i] << 7 | out[3 + i] >> 1);
	const bool ok = id ? len == (int)n + 3 && out[1] == 0 && out[2] >> 1 == (int)n && !memcmp(nas, want, n) &&
				     s3_lte_attach_setup_complete(&request, out, n + 3) == len &&
				     s3_lte_attach_setup_complete(&request, out, n + 2) < 0 :
			     len < 0;
	if (!ok) printf("BAD: IMSI '%s' pdn_pco %d: returned %d\n", imsi, pdn_pco, len);
	bad += !ok;
}

int main(void)
{
	for (int pco = 0; pco < 2; pco++) {
		check("001010123456789", pco, (const uint8_t[]){8, 0x09, 0x10, 0x10, 0x10, 0x32, 0x54, 0x76, 0x98});
		check("00101012345678", pco, (const uint8_t[]){8, 0x01, 0x10, 0x10, 0x10, 0x32, 0x54, 0x76, 0xf8});
		check("9010112345678", pco, (const uint8_t[]){7, 0x99, 0x10, 0x10, 0x21, 0x43, 0x65, 0x87});
		check("001011", pco, (const uint8_t[]){4, 0x01, 0x10, 0x10, 0xf1});
		check("00101", pco, NULL);
		check("0010101234567890", pco, NULL);
		check("00101012345678a", pco, NULL);
	}
	if (bad) return 1;
	puts("ok: IMSI of the EPS Attach Request");
	return 0;
}
