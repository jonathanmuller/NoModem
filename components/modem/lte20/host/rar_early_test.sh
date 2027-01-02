#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Real lte20_pdsch() decode test for single-slot RAR early exit, >=296-bit TBs, DAC bank isolation, and full-subframe fallback.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../../.." && pwd)
phy=$repo/components/common/lte_phy
out=${OUT:-$here/build}
mkdir -p "$out/inc"
cp "$repo/components/tower/enb/host/stub/sdr_os.h" "$out/inc/sdr_os.h"
: > "$out/inc/sdkconfig.h"

flags="-O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -fno-strict-aliasing -D_GNU_SOURCE \
 -fsanitize=address,undefined -fno-sanitize-recover=all \
 -include $repo/components/common/sdr_os/include/sdr_builtins.h \
 -I$out/inc \
 -I$repo/components/modem/lte20 -I$repo/components/modem/lte20/include \
 -I$phy -I$phy/include -I$repo/components/common/esp_sdr/include -I$repo/components/common/sdr_os/include \
 -I$repo/components/modem/lte_ue -I$repo/components/modem/lte_ue/include"
srcs="$here/rar_early_test.c $repo/components/modem/lte20/lte20_pdsch.c \
 $phy/cbsegm.c $phy/crc.c $phy/ra.c $phy/rm_turbo.c $phy/sequence.c $phy/tc_interl_lte.c \
 $phy/turbo.c $phy/turbo_ref.c $phy/vecstub.c"
# shellcheck disable=SC2086
${CC:-cc} $flags -Desp_sdr_tx_loop_buf=no_banks -c "$repo/components/tower/enb/host/host_stubs.c" -o "$out/host_stubs.o"
# Default (chip DAC bank) build: verifies bank 0 early try and bank 2 isolation before full-subframe fallback.
# shellcheck disable=SC2086
${CC:-cc} $flags $srcs "$out/host_stubs.o" -lm -o "$out/rar_early_test"
"$out/rar_early_test"
# Any-cell (heap workspace) build.
# shellcheck disable=SC2086
${CC:-cc} $flags -DCONFIG_LTE_PHY_ANY_CELL=1 $srcs "$out/host_stubs.o" -lm -o "$out/rar_early_test_anycell"
"$out/rar_early_test_anycell"
