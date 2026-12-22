#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Host only (GCC or Clang, GNU-compatible or Darwin linker): sh components/lte_phy/tests/pbch.sh
# Extra arguments are passed to cc, e.g. -fsanitize=address,undefined.
set -eu
cd "$(dirname "$0")/../../.."
phy=components/lte_phy
tmp=$(mktemp -d "${TMPDIR:-/tmp}/pbch.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
case $(uname -s) in
    Darwin) strip=-Wl,-dead_strip ;;
    *) strip=-Wl,--gc-sections ;;
esac
printf '#define CONFIG_LTE_PHY_ANY_CELL 1\n' > "$tmp/sdkconfig.h"
cat > "$tmp/sdr_os.h" <<'HEADER'
#include "sdkconfig.h"
uint32_t sdr_cycles32(void);
#define ROUND_UP(v,a) (((v)+(a)-1)&~((a)-1))
HEADER
cat > "$tmp/compat.h" <<'HEADER'
#include <complex.h>
#ifndef CMPLXF
#define CMPLXF(x,y) __builtin_complex((float)(x),(float)(y))
#endif
HEADER
# Discard unrelated PHY paths that depend on the embedded runtime.
"${CC:-cc}" -std=gnu11 -O2 -fno-strict-aliasing -ffunction-sections -fdata-sections \
    -Wno-unknown-attributes -include "$tmp/compat.h" -I"$tmp" -I"$phy" -I"$phy/include" \
    -Icomponents/esp_sdr/include -Icomponents/sdr_os/include -Ithird_party/srsran/include \
    "$@" "$phy/tests/pbch.c" "$phy/sequence.c" "$phy/dl_rar.c" "$strip" -lm -o "$tmp/pbch"
"$tmp/pbch"
