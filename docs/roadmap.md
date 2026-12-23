# Roadmap

What comes next, roughly in order. Items marked **good first issue** need no lab and no transmitting: a board, an
antenna and a PC are enough.

## Cell scanner (`apps/cell_scan`)

| Item | Notes | |
|---|---|---|
| SIB1 details for 20 MHz cells | Done with lte20's decoders; their work memory goes to PSRAM (boards without PSRAM: not enough internal RAM yet) | |
| SIB1 details for 5 MHz cells (and 3 / 1.4 MHz) | 15 MHz done (lte20 at 75 PRB); today `details: 10, 15 and 20 MHz cells only for now`; the any-cell tables already cover 6-100 PRB | good first issue |
| SIB1 for 1-port cells | 2- and 4-port cells (SFBC-FSTD) done; 1-port cells show `details: 2- and 4-port cells only for now` | good first issue |
| Weak cells: MIB over several frames | One frame today: cells below about -4 dB SNR show `no MIB (weak?)` | |
| TDD cells | Normal CP: MIB and, with PSRAM, SIB1 on two-port 20 MHz cells. Other widths and ports still need SIB1 | |
| Extended cyclic prefix | Rare; detection is weak today and there are no details | |
| More bands | Only what the S3 radio tunes to (1840-2690 MHz in parts); a board that reaches more, or a report of what yours reaches | good first issue (board report) |
| Faster full scan | About 3000 points; the search per point could skip quiet points earlier | |
| Re-measure the crystal while signed in | The connecting firmwares start from the stored value but do not store what they learn | |

## Connecting (lab only)

| Item | Status |
|---|---|
| 20 MHz: DNS answered every time | in progress |
| 20 MHz: sockets (needs a smaller memory footprint first) | |
| Longer links (no reconnect every minute) | |
| Faster uplink | |
| Signing in without per-cell tables (use the scanner's any-cell tables) | |
| IPv6 | |

Reports help too: a [scan report](../.github/ISSUE_TEMPLATE/scan-report.yml) or a
[board report](../.github/ISSUE_TEMPLATE/board-report.yml) tells which boards, antennas and bands work.
