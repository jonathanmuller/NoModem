#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
set -eu
case "${1:-}" in
    esp32|esp32c3|esp32c6) target=$1 ;;
    *) echo "Usage: $0 esp32|esp32c3|esp32c6" >&2; exit 2 ;;
esac
root=$(cd "$(dirname "$0")/../.." && pwd)
app="$root/apps/standalone_rx"
src="$app/build/esp-sdr"
revision=3ab3b65bb62f2d9427ee33c2c3b627427e729294
if [ ! -d "$src/.git" ]; then
    git clone https://github.com/ESPARGOS/esp-sdr.git "$src"
    git -C "$src" checkout --detach "$revision"
fi
cd "$src"
if [ "$(git rev-parse HEAD)" != "$revision" ]; then
    echo "Expected ESP-SDR $revision in $src" >&2
    exit 1
fi
git submodule update --init --recursive
if ! git apply --reverse --check "$app/receiver.patch" 2>/dev/null; then
    git apply "$app/receiver.patch"
fi
out="$app/build/$target"
idf.py -B "$out" -D "NOMODEM=$root" -D "SDKCONFIG=$out/sdkconfig" \
    -D "IDF_TARGET=$target" -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults.$target" build
