/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include "scan_timing.h"

int main(void)
{
	/* PSS useful part, CPU cycles since frame start (240 MHz). */
	assert(scan_pss_cycles(CS_FDD_NORMAL, 0) == 104000U);
	assert(scan_pss_cycles(CS_FDD_NORMAL, 5) == 1304000U);
	assert(scan_pss_cycles(CS_TDD_NORMAL, 0) == 275500U);
	assert(scan_pss_cycles(CS_TDD_NORMAL, 5) == 1475500U);
	struct esp_sdr_mib a = {.ok = 1, .nprb = 100, .ports = 2, .sfn = 1022}, b = a;
	assert(!scan_mib_pair(&a, &b, 0));
	b.sfn = 2;
	assert(scan_mib_pair(&a, &b, 4));
	assert(!scan_mib_pair(&a, &b, 3));
	b.ports = 4;
	assert(!scan_mib_pair(&a, &b, 4));
	b.ports = 2;
	b.phich_res = 1;
	assert(!scan_mib_pair(&a, &b, 4));
	b.phich_res = 0;
	b.ok = 0;
	assert(!scan_mib_pair(&a, &b, 4));
	puts("FDD and TDD normal CP timing, PBCH confirmation and SFN wrap passed");
	return 0;
}
