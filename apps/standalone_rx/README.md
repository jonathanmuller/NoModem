# On-device LTE synchronization search

The board tunes, captures and searches for LTE synchronization signals. A serial
terminal sends commands and prints results. No host DSP is required. This is an
experimental receiver for the ESP32D0WDV3, ESP32C3 and ESP32C6.
It doesn't decode broadcast channels, correct the crystal, transmit LTE or attach
to a network. We tested the ESP32D0WDV3 on a Cheap Yellow Display (CYD) board.
The display and touch controller are unused.

## Build and flash

Use a Linux ESP-IDF 6.1.1 shell. From the NoModem root, choose the target
and port below. Flashing replaces the installed firmware.

| Tested chip | ESP-IDF target | Connection | Example port |
| --- | --- | --- | --- |
| ESP32D0WDV3 | `esp32` | UART bridge | /dev/ttyUSB0 |
| ESP32C3 | `esp32c3` | Native USB Serial/JTAG | /dev/ttyACM1 |
| ESP32C6 | `esp32c6` | Native USB Serial/JTAG | /dev/ttyACM0 |

```sh
t=esp32
port=/dev/ttyUSB0
apps/standalone_rx/build.sh "$t"
(cd "apps/standalone_rx/build/$t" && python -m esptool --chip "$t" -p "$port" -b 460800 write-flash @flash_args)
python -m serial.tools.miniterm "$port" 2000000 --eol LF --echo
```

The build script clones [ESP-SDR](https://github.com/ESPARGOS/esp-sdr/tree/3ab3b65)
under the ignored build directory, checks out a pinned revision, and applies
the command and build integration there. Use the same checkout for all three
targets. If you have just run the RAM test and ESP32C6 flash commands time out,
unplug and reconnect it.

## Serial commands

Send one line at a time. Wait for each command to finish.

- `LTE TEST` generates a known noisy cell in the capture buffer. Expect
  `LTE TEST OK` within two minutes. This tests identification without RF.
- `LTE 2120 5` tunes to 2120 MHz and processes five independent bursts.
  Replace 2120 with a local LTE downlink center in whole MHz (1840–2690).
  The accepted range does not guarantee PLL lock. Choose 1–100 bursts.
  Each result gives the burst number, candidate PCI and search time in ms.
- `LTE SCAN 2119 2121 5` searches 2119, 2120 and 2121 MHz in order,
  five bursts each. The bounds are inclusive. After each frequency,
  `REPEAT` lines summarize any candidate seen at least twice there.
  Scans accept at most 100 bursts in total. Choose a short range first
  because the serial interface waits for the entire scan to finish.

Both receive commands print `END` after the last result. Use Ctrl+] to
exit miniterm. The scan step is 1 MHz and the detector accepts offsets
within ±50 kHz. A sweep skips centers between those windows.

PCI -1 means no strong candidate. Each burst covers about 1 ms with long
gaps. Look for repeats at the same frequency. A repeat alone doesn't verify
a cell. Omit cell identities from public reports. On RISC-V, individual
bursts can take tens of seconds, especially when testing multiple candidates.

## Memory and validation

The serial dispatcher handles one request at a time. On ESP32C3 and ESP32C6, the radio
backend reserves a region below its snapshot. The detector stores two decimated
phases there after capture. It then uses 48 KiB of the consumed snapshot for
the PSS reference and work arrays, releasing them before the next capture.
These assumptions depend on the pinned backend's memory map. The
ESP32D0WDV3 uses the ordinary allocating path. On the ESP32C3 and ESP32C6 the FFT uses a
block-scaled integer transform with Q24 twiddles. The detector yields
between root searches and identification candidates to let the idle task run. Only synthetic
signal generation runs at idle priority.

Run `make -C apps/search_test check` to test both storage paths on the host.
The original S3 scanner retains its normal memory allocation and radio driver.
