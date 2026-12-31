# Roadmap

What comes next, roughly in order. Items marked **good first issue** need no lab and no transmitting: a board, an
antenna and a PC are enough.

## Cell scanner (`apps/cell_scan`)

| Item | Notes | |
|---|---|---|
| SIB1 details for 20 MHz cells | Done with lte20's decoders; their work memory goes to PSRAM (boards without PSRAM: not enough internal RAM yet) | |
| SIB1 details for 5 MHz cells (and 3 / 1.4 MHz) | 15 MHz done (lte20 at 75 PRB); today `details: 10, 15 and 20 MHz cells only for now`; the any-cell tables already cover 6-100 PRB | good first issue |
| SIB1 for 1-port cells | Done for 10, 15 and 20 MHz (single-port port-0 CRS and RE mapping across dl_rar and lte20) | |
| Weak cells: MIB over several frames | One frame today: cells below about -4 dB SNR show `no MIB (weak?)` | |
| TDD cells | MIB of TDD cells (normal CP) done, SIB1 of 15 and 20 MHz ones too, with the UL/DL configuration. 10 MHz TDD cells: no SIB1 yet (the 50 PRB decoder knows FDD's DCI 1A size only). Extended CP: not supported | |
| Extended cyclic prefix | Rare; detection is weak today and there are no details | |
| 5G NR: SIB1 and the operator name | `nr` finds 5G cells and reads the MIB today (new, little tested). The 5G phone (`apps/nr_phone`) reads SIB1 already; the scanner does not use that code yet | |
| More bands | Only what the S3 radio tunes to (1840-2690 MHz in parts); a board that reaches more, or a report of what yours reaches | good first issue (board report) |
| Faster full scan | About 3000 points; the search per point could skip quiet points earlier | |
| Re-measure the crystal while signed in | The connecting firmwares start from the stored value but do not store what they learn | |

## Connecting (lab only)

| Item | Status |
|---|---|
| 20 MHz: sockets, with the same API | work: 10 of 10 runs of the example on a lab's cell |
| 20 MHz: links that last | address kept through 9 of 9 runs of 10 minutes, 396 of 396 name lookups answered (12 asked again, the slowest after 15 s); open: a rare crash (2 in about 12 hours before that), and a faster first answer after a quiet time (about 3 s) |
| 20 MHz: faster downloads | open; the phone cannot answer a data block in time, so what it misses comes again only later |
| Longer links (no reconnect every minute) | built, being tested |
| Faster uplink | |
| 10 MHz: signing in without per-cell tables | built, being tested |
| IPv6 | |

## Test cell (`apps/cell_tower`, lab only)

| Item | Status |
|---|---|
| A phone signs in with a test SIM | done with one Android phone, over a cable |
| Power control from the cell | works for the phone's data blocks; not for its scheduling requests |
| Timing corrections from the cell (the timing advance stays 0; a cabled phone holds 15 minutes without them) | next |
| Several phones at a time | tried in the lab with two phones; one of them still loses requests, so it is not in this code |
| Ping and DNS answered over the radio | works with one Android phone: 600 of 600 pings in 10 minutes |
| Internet through a PC (`scripts/lab/internet.py`) | works with one Android phone, about 6 kB/s down and 4 kB/s up |
| Text messages, back from idle | work with one Android phone, over a cable |
| Our own S3 phone on our own cell | works over a cable with two build options of the cell ([how to](getting-started.md)): sign-in, name lookups, text messages both ways, also long ones and with special letters, back from idle when the cell calls (7 of 7 times, 1 s after the text was sent) |
| Our own phone when a cell lets it go | open: it leaves without confirming the release (36.331 5.3.8.3). Our cell repeats it for about a second and cannot hear the phone come back meanwhile |
| Phone and cell disagree about the end of the sign-in | open, seen in the simulation only: the phone's last sign-in message is lost, it counts itself connected, and the cell still waits. The app's watch for a silent link should end that |
| Our own cell, more like an ordinary one | next: all pilots in the subframe it pages in, and grants in more than one subframe of a frame. Then the phone's code for our cell alone can go (`raster`, `rach_late`, the silent pilots in `esp_sdr_dl_track_cfo`) |
| Phone: other makers' cells | 20 MHz: one lab base station. 10 MHz: open since the code changed; two antenna ports only |
| Phone: real calls | not planned: they need a call server (IMS) |

## 5G (`apps/nr_cell`, `apps/nr_phone`, lab only)

| Item | Status |
|---|---|
| Cell: sign-in, encryption, internet through a PC, text messages, back from idle | done with one commercial 5G modem, over a cable: 726 of 726 pings in 12 minutes, 3 to 5 kB/s down |
| Cell: really wider than 10 MHz | open; 20 and 30 MHz are only announced |
| Cell: a call with a commercial phone | open; needs a call server (IMS), which nobody has written here |
| Phone: internet, text messages, coming back | work on boards, with our own cell: 621 of 621 pings in 10 minutes, 5.2 kB/s down, texts both ways, also out of rest. It came back by itself after five rests of about 190 s, and when the cell was gone for 8 s and for about 45 s (one try each) |
| Phone: sign in to a cell that is not ours | open: a lab's network refused our card (cause 27, no 5G for it) before the SIM check; it takes a card that network allows. The settings of srsRAN 4G's 5G base station are read and accepted in a test on the PC |
| Phone: what other cells ask for | done on the PC: transmit power by the standard's rule, periodic channel reports, power headroom, timing timer, shared and brief answers. Open: a second bandwidth part, control regions of 2 or 3 symbols, blocks as a bitmap, 16QAM down, DFT uplink, reports on demand, the repeated registration of a phone that rests for long (T3512) |
| Phone: wider than 10 MHz | orders are read on up to 102 blocks (18 MHz), a data block on up to 48 blocks within 14.7 MHz: more the radio does not deliver for a whole slot |

## 3G

`apps/umts_cell`, `apps/umts_phone`, lab only.

| Item | Status |
|---|---|
| Cell on one board: sign-in, encryption, text messages | done with one Android phone, over a cable |
| Cell on two boards: the same, and phone calls | done with one Android phone, over a cable: 5 of 5 calls to the phone, 4 of 5 from it |
| Calls from the phone, every time | open; once the hearing board did not find the phone on the call's channel, and the call was given up after 12 s |
| Cell on two boards: internet | done with the same phone: 38 kB/s down for one file, 5.8 kB/s up, small web pages after 1 s |
| Internet: websites in the phone's browser | done: readable after 3 to 17 s; the first one after the sign-in 26 to 45 s before the faster channel, open |
| Internet: runs over 6 minutes | open |
| Internet: a second phone at the same time | open; one phone has the data channel, and the hearing board hears no other meanwhile |
| Internet on one board, at a usable speed | open; about 0.6 kB/s up |
| Internet: faster still | open; the phone's way up is the next limit, it needs a turbo decoder |
| Cell on two boards without a PC between them | open; the PC carries the hearing board's lines |
| Cell on one board: long runs | 22 minutes with our own phone, none of its 1,082 blocks lost; with an ordinary phone open |
| Two commercial phones at once | open: not tried. The cell offers one signature and one place to knock, so of two that come at once it reads one, and the other repeats |
| Calls with encryption, or beside mobile data | open; the cell refuses them |
| Phone: sign in, encryption, address, pings | works over a cable with our own cell on one board, which it treats as any other: online after 6 s |
| Phone: sockets (names, UDP, TCP), text messages both ways, back after a lost link | works on the same cell; a small web page came at 0.35 kB/s. Texts of up to 330 letters, in parts. "There is room again" after a refused text: on a PC only |
| Phone: 10 minutes on one link | done on the same cell: 121 of 121 pings answered, 22 minutes on one link |
| Phone: sign in to a cell that is not ours | open: none was at hand. On a PC it signs in to a cell with quite other settings, and reads the channels of a third |
| Phone: calls, fast internet | not by the standard with one radio: on a dedicated channel a phone sends and hears at the same time |
| Phone: cells that put phones on a dedicated channel at once | open. In a simulation with a strict cell one radio is enough for the signalling: it sends 9 of the 15 slots of each frame and hears 5; 510 of 510 text messages in five runs of 10 minutes. It needs at least 3.5 dB more power up and 8 to 9 dB more down, cannot follow the cell's power commands as the standard asks, and is for a cable or a phone that stands still. Missing: the setup straight onto that channel, two boards for a cell of our own, and a real 3G cell as proof |
| Phone: its crystal drifts with the chip's temperature | followed: 2 ppm in 22 minutes on the board, 10 ppm in 50 s on a PC |
| Cell: its crystal drifts with the chip's temperature | open: it sends with the value stored on the board. A phone that is connected follows; one that searches may find it late, if it is several ppm off |
| Phone: the repeated registration of a phone that rests for long (often about an hour) | open; the network may then forget it, and it signs in anew with its next packet |
| Phone: a cell that says "CM service accept" to a text on an open connection, as real networks may | written by the standard, not tested: our cell never says it, it changes the keys instead |
| Phone: UEA2 and UIA2, common channels under spreading factor 64, frequencies other than 2140 MHz | open |

## NB-IoT

`apps/nb_cell`, lab only.

| Item | Status |
|---|---|
| Cell: found, sign-in, encryption, address | done with one commercial modem (nRF9151), over a cable: 5 of 5 tries with the present settings. With an older one five runs failed: the cell told devices to stay away below -100 dBm, and in the three of them that were measured the modem heard it at just that level. The limit is -116 dBm now |
| Cell: 10 minutes on one link | done with the same modem: 122 of 122 pings, about 0.3 s each |
| Cell: names, UDP, TCP through a PC | done with the same modem: a name after 0.8 s, 500 bytes there and back in 1.7 s, a page of 891 bytes after 2.4 s. Larger files: not tried |
| Cell: text messages | done with the same modem, one each way: to a device that rests it was there 1 s after it was typed |
| Cell: back from a rest | done with the same modem, five times in 5 minutes |
| Cell: back after the cell was gone | done with the same modem, 3 of 3 tries: the cell was off for 20 s, and 39 to 68 s after its restart the modem had signed in anew by itself. Once the cell went off during a link, twice while the modem rested |
| Cell: a device at rest after such a restart | no loss in the last two runs, 9 minutes each. In two runs before, the modem lost the cell for a second up to six minutes. The limit of -100 dBm is the likely cause, not proven: in the last two runs the cell went off while the modem rested, not during a link, and the level was 1 to 3 dB over the old limit |
| Cell: on a second board | found and signed in after the board had sent for a good minute (one try), not after a cold start. A long run there is open: that one ended after about 4 minutes, when the board fell off its USB port |
| Cell: found by a device that does not know it | done: `%NCELLMEAS` found six of six cell numbers (2, 3, 74, 126, 300, 503) within 24 s, and the modem has signed in with each of them |
| Cell: a weak signal | open: nothing is repeated, so it does not reach the places NB-IoT is made for |
| Cell: long sleep (PSM, eDRX), fewer and shorter turns of the radio | open |
| Cell: several devices at once | open: a second one that signs in takes the place of the first. Up to three cards are known |
| Cell: its crystal drifts with the chip's temperature | open: it sends with the value stored on the board. On one board the crystal moves by about 4 ppm between cold and warm, too much for a modem that searches; let such a board send for a minute first. A connected device follows. A correction by the chip's temperature is in work, for all cells |
| Cell: beside a 4G carrier or in it, two antennas, uplink tones of 3.75 kHz, several tones at once | open; the cell announces that it has none of it |
| Phone | not begun |

## DECT NR+

`apps/dect`, lab only.

| Item | Status |
|---|---|
| Signal and messages | done on a PC, both ways against [DECT-NR-Plus-SDR](https://github.com/maximpenner/DECT-NR-Plus-SDR), an independent program |
| Two boards: beacon, sign-in, data both ways | done over a cable, with numbered pieces of data; no internet yet |
| Lost packets repeated, all data in order | done over a cable, one board at the end of its range: 10 minutes, twice, the last time about 26,900 and 29,600 pieces, all right and in order |
| Two boards for 10 minutes without losing the link | done, one run |
| With another maker's device | open |
| Listening until the moment of sending | open; the radio's turn leaves a gap of 0.04 ms at best, 0.15 ms now, which the standard does not allow |
| IP over it (the standard knows IPv6 only) | open |
| Encryption, packets longer than 0.4 ms from us, more than one link | open |

Reports help too: a [scan report](../.github/ISSUE_TEMPLATE/scan-report.yml) or a
[board report](../.github/ISSUE_TEMPLATE/board-report.yml) tells which boards, antennas and bands work.
