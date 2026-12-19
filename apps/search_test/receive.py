# SPDX-License-Identifier: AGPL-3.0-or-later
"""Look for LTE synchronization signals using ESP-SDR burst firmware."""
import argparse
from collections import Counter
import ctypes
from pathlib import Path
import time
import zlib

import serial


def command(port, text):
    port.write((text + "\n").encode())
    line = port.readline().decode("ascii").strip()
    if not line or line.startswith("ERR"):
        raise RuntimeError(f"{text}: {line or 'timeout'}")
    return line


def connect(port, slow):
    port.timeout = 0.4
    nonce = f"SYNC {time.monotonic_ns() % 1000000000}"
    for attempt in range(10):
        if slow and attempt == 5:
            port.baudrate = 1000000
        port.reset_input_buffer()
        port.write((nonce + "\n").encode())
        if port.readline().strip() == nonce.encode():
            break
        time.sleep(0.25)
    else:
        raise RuntimeError("No ESP-SDR SYNC response")
    port.timeout = 2
    info = command(port, "INFO").split()
    if len(info) != 4 or info[1:3] != ["6", "burst"]:
        raise RuntimeError(f"Expected ESP-SDR v6 burst firmware, got {info}")
    print(*info, flush=True)
    return min(int(info[3]), 16380)


def capture(port, count):
    # Rate code 6 is 16 MS/s. CAP preserves the native 32-bit dump words.
    header = command(port, f"CAP {count} 6").split()
    if len(header) != 4 or header[:2] != ["DATA", str(count)]:
        raise RuntimeError(f"Invalid capture header {header}")
    data = port.read(4 * count)
    if len(data) != 4 * count or zlib.crc32(data) != int(header[2], 16):
        raise RuntimeError(f"Short or corrupt capture ({len(data)} bytes)")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port")
    parser.add_argument("mhz", nargs="+", type=int)
    parser.add_argument("--bursts", type=int, default=32)
    parser.add_argument("--slow-uart", action="store_true")
    args = parser.parse_args()
    if args.bursts < 1:
        parser.error("Expected a positive burst count")
    search = ctypes.CDLL(str(Path(__file__).resolve().parent / "build/search.so")).search
    search.argtypes = [ctypes.c_char_p, ctypes.c_int]
    with serial.Serial(args.port, 2000000, timeout=2, write_timeout=2) as port:
        count = connect(port, args.slow_uart)
        if args.slow_uart:
            if port.baudrate != 1000000 and command(port, "BAUD 1000000") != "OK BAUD 1000000":
                raise RuntimeError("UART speed change failed")
            port.baudrate = 1000000
            time.sleep(0.1)
            count = min(count, 8192)
        try:
            for freq in args.mhz:
                if command(port, f"FREQ {freq}") != "OK":
                    raise RuntimeError("Tuning failed")
                hits = Counter()
                for _ in range(args.bursts):
                    pci = search(capture(port, count), count)
                    if pci < -1:
                        raise RuntimeError("Unsupported burst size or allocation failure")
                    if pci >= 0:
                        hits[pci] += 1
                repeated = {pci: n for pci, n in hits.items() if n >= 2}
                print(f"{freq} MHz, {args.bursts} bursts, repeated PCI candidates {repeated}", flush=True)
        finally:
            if args.slow_uart:
                command(port, "BAUD 2000000")
                port.baudrate = 2000000
                time.sleep(0.1)
            port.write(b"RELEASE\n")


if __name__ == "__main__":
    main()
