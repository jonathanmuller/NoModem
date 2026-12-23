#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Host tests, no ESP-IDF or radio needed.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
phy=../../components/lte_phy
echo '#define CONFIG_LTE_PHY_ANY_CELL 1' >"$tmp/sdkconfig.h"

check() {
    name=$1
    shift
    "${CC:-cc}" -std=c11 -Wall -Wextra -Werror ${CFLAGS:-} -Imain -I"$tmp" -I"$phy" -I"$phy/include" \
        -I../../components/lte20 "tests/${name}_test.c" "$@" -o "$tmp/$name"
    "$tmp/$name"
}

check scan_timing
check scan20_regs "$phy/cell_regs.c"
check sib1_tdd main/sib1.c
