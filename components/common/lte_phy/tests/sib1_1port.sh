#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Host test of 1-port SIB1 decoding (10/15/20 MHz, FDD and TDD): sh components/common/lte_phy/tests/sib1_1port.sh
# Extra arguments are passed to cc, e.g. -fsanitize=address,undefined.
set -eu
cd "$(dirname "$0")/../../../.."
phy=components/common/lte_phy
l20=components/modem/lte20
tmp=$(mktemp -d "${TMPDIR:-/tmp}/sib1_1port.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
cat > "$tmp/compat.h" <<'HEADER'
#include <complex.h>
#include <stdlib.h>
#ifndef CMPLXF
#define CMPLXF(x,y) __builtin_complex((float)(x),(float)(y))
#endif
#define heap_caps_aligned_alloc(to,n,caps) aligned_alloc((to), (((size_t)(n) + (to) - 1) & ~((size_t)(to) - 1)))
HEADER
case $(uname -s) in
    Darwin) muldefs=-Wl,-multiply_defined,suppress ;;
    *) muldefs=-Wl,-z,muldefs ;;
esac
"${CC:-cc}" -std=gnu11 -O2 -g -Wall -Wno-unused-function -Wno-format -fno-strict-aliasing -D_GNU_SOURCE \
    -DPUSCH_ARENA_BYTES=36864 -include "$tmp/compat.h" -include components/common/sdr_os/include/sdr_builtins.h \
    -Icomponents/tower/enb/host/stub -I"$phy" -I"$phy/include" -I"$l20" -I"$l20/include" \
    -Icomponents/common/esp_sdr/include -Icomponents/common/sdr_os/include -Iapps/cell_scan/main \
    "$@" \
    "$phy/tests/sib1_1port.c" "$phy/dl_rar.c" "$l20/lte20_front.c" "$l20/lte20_pdcch.c" "$l20/lte20_pdsch.c" \
    apps/cell_scan/main/sib1.c components/tower/enb/host/host_stubs.c \
    "$phy/cell_regs.c" "$phy/dft_pruned.c" "$phy/vecstub.c" "$phy/sequence.c" "$phy/crc.c" "$phy/cbsegm.c" \
    "$phy/tc_interl_lte.c" "$phy/rm_turbo.c" "$phy/ra.c" "$phy/turbo.c" "$phy/turbo_ref.c" "$phy/lte_tables.c" \
    "$muldefs" -lm -o "$tmp/sib1_1port"
"$tmp/sib1_1port"
