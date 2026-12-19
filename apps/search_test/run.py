# SPDX-License-Identifier: AGPL-3.0-or-later
"""Load search_test into RAM, keeping the console open to avoid a USB reset."""
import argparse
import time

import esptool

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("port")
parser.add_argument("image", nargs="?", default="build/search_test.bin")
args = parser.parse_args()
with esptool.detect_chip(args.port) as chip:
    try:
        esptool.load_ram(chip, args.image)
        console = chip._port
        console.timeout = 1
        deadline = time.monotonic() + 300
        while time.monotonic() < deadline:
            line = console.readline().decode(errors="replace").strip()
            if line:
                print(line, flush=True)
            if line.startswith("search_test:"):
                raise SystemExit(0 if line == "search_test: 0 errors" else 1)
            if "FAIL:" in line or "Guru Meditation" in line:
                raise SystemExit(1)
        raise SystemExit("No test result within 120 seconds")
    finally:
        chip.hard_reset()
