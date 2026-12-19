# Experimental cell search on ESP32D0WDV3, ESP32C3 and ESP32C6

Two tests share the PSS and SSS detector from [cell_scan](../cell_scan) and a scalar FFT.
The RAM test runs on the chip. For live signals, the chip captures samples and a Linux
computer searches them. Neither path uses the S3 radio driver, decodes MIB/SIB1,
calibrates the crystal, transmits LTE or attaches to a network. We tested the ESP32D0WDV3 on a Cheap Yellow Display (CYD) board using its
serial port only. Its display and touch controller are unused.

## Synthetic test on the board

Use the ESP-IDF 6.1.1 shell with esptool 5.7.0. From this directory, choose
`esp32` (ESP32D0WDV3, UART), `esp32c3` or `esp32c6` (native USB Serial/JTAG).

```sh
idf.py set-target esp32c6
idf.py build
python run.py /dev/ttyACM0
```

The loader resets the board, runs from RAM and resets again. Power cycle the ESP32C6
if it stops responding to flash commands afterward. Allow a few minutes on RISC-V.
Success prints `search_test: 0 errors`. Three noisy FDD bursts cover the three PSS
roots, both frame halves and offsets of −12, 0 and +12 kHz. The fourth contains
only noise. Timings exclude signal synthesis. This is a smaller test than the
S3 scanner's selftest.

## Live receive test

Install [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) burst firmware once.
This replaces the board's flash application. From a separate ESP-SDR checkout
with the same ESP-IDF environment, choose the correct target and port.

```sh
git checkout 3ab3b65
git submodule update --init --recursive
t=esp32c6
idf.py -B build-$t -DIDF_TARGET=$t -DSDKCONFIG=build-$t/sdkconfig \
  -DSDKCONFIG_DEFAULTS=sdkconfig.defaults.$t build
idf.py -B build-$t -p /dev/ttyACM0 flash
```

Back in `apps/search_test`, use the IDF Python environment (pyserial), Make
and a host C compiler. Run the command for the connected board.

```sh
make check
python receive.py /dev/ttyACM0 2120 2140 2160 --bursts 100
python receive.py /dev/ttyACM1 2120 --bursts 100
python receive.py /dev/ttyUSB0 --slow-uart 2120 --bursts 64
```

The client uses ESP-SDR v6's raw `CAP` command with rate code 6 (16 MS/s).
It checks the CRC of each burst before decoding. Native USB uses up to 16,380
samples. The CYD's serial bridge needed 1 Mbaud and 8,192 samples for reliable
transfers. The raw command is implementation-specific to the tested firmware.

Supply whole MHz center frequencies. Each burst covers at most 1.024 ms, with
gaps during transfer. The host reports the first strong identity per burst
within ±50 kHz and prints candidates repeated at least twice per frequency.
An empty result can mean a missed signal. A repeated candidate still needs
broadcast-channel validation. Keep cell identities out of public reports.

## Board report

Tested with NoModem c47d28d, ESP-IDF 6.1.1 and ESP-SDR 3ab3b65.
All three boards reported 4 MB flash and 40 MHz crystals. All passed the
four synthetic cases. The timings are for the three synthetic cells at
160 MHz CPU clock. Live results are from selected runs at 2120 MHz.

| Chip | Search and identify per burst | Live result |
| --- | ---: | --- |
| ESP32C6 v0.2 | 5.54–5.70 s | Same candidate in 3/100 bursts |
| ESP32C3 v0.4 | 10.05–10.32 s | Valid captures, no repeat in 350 bursts |
| ESP32D0WDV3 v3.1 | 0.75–0.78 s | Same candidate as ESP32C6 in 7/64 bursts |

The burst counts describe individual runs under uncontrolled RF conditions.
They do not measure relative receiver sensitivity.
