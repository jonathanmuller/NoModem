/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* cell_tables: the tables of one cell, made on a PC (docs/getting-started.md, "Your cell").
 *   cell_tables regs <pci> 50     components/lte_phy/pdcch_regs.h (the 10 MHz cell)
 *   cell_tables regs <pci> 100    components/lte20/l20_tables.h (the 20 MHz cell)
 *   cell_tables prach <root> <zone>   components/lte20/prach20.bin (SIB2's rootSequenceIndex and
 *                                     zeroCorrelationZoneConfig; preamble 10, PRACH configuration 3)
 * Output on stdout. The REG tables come from srsRAN's srsran_regs_init (two ports, normal CP, PHICH normal Ng=1),
 * the preamble from phy10's own generator (components/phy10/prach_gen.c). Build with srsRAN 4G (cc8f48a) built in
 * <srsRAN>/build:
 *   S=<srsRAN>; gcc -O2 -o cell_tables scripts/cell_tables.c -I$S/lib/include -I$S/build/lib/include \
 *     $S/build/lib/src/phy/libsrsran_phy.a $S/build/lib/src/support/libsupport.a \
 *     $S/build/lib/src/srslog/libsrslog.a -lfftw3f -lm -lpthread -lstdc++ */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "srsran/srsran.h"

#include "../components/phy10/prach_gen.c"

#include "fft1024_host.c"

static int emit(const uint32_t *words, unsigned count, void *arg)
{
	return fwrite(words, 4, count, arg) == count ? 0 : -1;
}

/* A REG as 12 * nprb * OFDM symbol + its first RE. */
#define REG(r) ((r)->l * nsc + (r)->k0)

static int regs(int pci, int nprb)
{
	srsran_cell_t cell = {.id = pci, .nof_prb = nprb, .nof_ports = 2, .cp = SRSRAN_CP_NORM,
			      .phich_length = SRSRAN_PHICH_NORM, .phich_resources = SRSRAN_PHICH_R_1,
			      .frame_type = SRSRAN_FDD};
	srsran_dci_cfg_t cfg = {0};
	srsran_dl_sf_cfg_t sf = {0};
	srsran_regs_t r;
	const unsigned nsc = 12U * nprb;
	if (srsran_regs_init(&r, cell)) return 1;
#define DCI(f) srsran_dci_format_sizeof(&cell, &sf, &cfg, SRSRAN_DCI_FORMAT##f)
	printf("// SPDX-License-Identifier: AGPL-3.0-or-later\n");
	if (nprb == 50) {
		printf("/* PDCCH REG order from srsRAN srsran_regs_init() (scripts/cell_tables.c regs %d 50). Do not edit.\n"
		       " * PCI %d, 50 PRB, two ports, normal CP, normal PHICH Ng=1.\n"
		       " * Each entry is 600 * OFDM symbol + first possible RE.\n */\n", pci, pci);
		printf("#define CELL_TAB_PCI %d\n#define CELL_DCI_1A_BITS %u\n", pci, DCI(1A));
		printf("/* PHICH groups (3 REGs each). */\n#define CELL_PHICH_REGS {");
		for (unsigned g = 0; g < r.ngroups_phich; g++)
			printf("%s{%u, %u, %u}", g ? ", " : "", REG(r.phich[g].regs[0]), REG(r.phich[g].regs[1]),
			       REG(r.phich[g].regs[2]));
		printf("}\n");
		printf("static const uint16_t cell_pdcch_regs[3][%u] = {\n", r.pdcch[2].nof_regs);
		for (int c = 0; c < 3; c++) {
			printf("\t{");
			for (unsigned i = 0; i < r.pdcch[c].nof_regs; i++)
				printf("%s%u,", i % 12 ? " " : "\n\t\t", REG(r.pdcch[c].regs[i]));
			printf("\n\t},\n");
		}
		printf("};\nstatic const uint16_t cell_pdcch_nregs[3] = { %u, %u, %u };\n", r.pdcch[0].nof_regs,
		       r.pdcch[1].nof_regs, r.pdcch[2].nof_regs);
	} else {
		printf("/* Generated with srsRAN's srsran_regs_init (scripts/cell_tables.c regs %d %d). Do not edit.\n"
		       " * PCI %d, %d PRB, two ports, normal CP, normal PHICH Ng=1.\n"
		       " * A REG entry is %u * OFDM symbol + its first RE (k0); its 4 data REs are the non-CRS REs from k0. */\n",
		       pci, nprb, pci, nprb, nsc);
		printf("#define L20_TAB_PCI %d\n#define L20_TAB_NPRB %d\n", pci, nprb);
		printf("#define L20_DCI_0_1A_BITS %u\n#define L20_DCI_1C_BITS %u\n#define L20_DCI_1_BITS %u\n"
		       "#define L20_DCI_2_BITS %u\n#define L20_DCI_2A_BITS %u\n", DCI(1A), DCI(1C), DCI(1), DCI(2), DCI(2A));
		printf("#define L20_PHICH_GROUPS %u\nstatic const uint16_t l20_pcfich_regs[4] = {", r.ngroups_phich);
		for (int i = 0; i < 4; i++) printf("%u,", REG(r.pcfich.regs[i]));
		printf("};\nstatic const uint16_t l20_phich_regs[%u][3] = {\n", r.ngroups_phich);
		for (unsigned g = 0; g < r.ngroups_phich; g++)
			printf("\t{%u,%u,%u,},\n", REG(r.phich[g].regs[0]), REG(r.phich[g].regs[1]), REG(r.phich[g].regs[2]));
		printf("};\nstatic const uint16_t l20_pdcch_nregs[3] = {%u, %u, %u};\n", r.pdcch[0].nof_regs,
		       r.pdcch[1].nof_regs, r.pdcch[2].nof_regs);
		for (int c = 0; c < 3; c++) {
			printf("static const uint16_t l20_pdcch_regs_cfi%d[%u] = {", c + 1, r.pdcch[c].nof_regs);
			for (unsigned i = 0; i < r.pdcch[c].nof_regs; i++) printf("%s%u,", i % 12 ? "" : "\n\t", REG(r.pdcch[c].regs[i]));
			printf("\n};\n");
		}
	}
	srsran_regs_free(&r);
	return 0;
}

int main(int argc, char **argv)
{
	static struct prach_work work;
	if (argc == 4 && !strcmp(argv[1], "regs") && (atoi(argv[3]) == 50 || atoi(argv[3]) == 100))
		return regs(atoi(argv[2]), atoi(argv[3]));
	if (argc == 4 && !strcmp(argv[1], "prach") && atoi(argv[2]) < 838 && atoi(argv[3]) < 16)
		return prach_gen(&work, atoi(argv[2]), atoi(argv[3]), 10, emit, stdout) ? 1 : 0;
	fprintf(stderr, "usage: cell_tables regs <pci> 50|100 | prach <root> <zone>\n");
	return 2;
}
