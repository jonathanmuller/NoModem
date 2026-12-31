# Getting started

Two ways in: **with just a board** (the cell scanner: receive only, no SIM, works anywhere), then **with a lab**
(signing in, sockets, 20 MHz, the test cells for 4G and 5G: transmits, lab only).

## With just a board: the cell scanner

`apps/cell_scan` lists the LTE cells the board hears and measures the board's crystal. It contains no transmit
code (the build checks the image and stops if any is linked), so an antenna is fine here. Receiving the broadcast
part of LTE is allowed in most countries; check your local rules.

You need any ESP32-S3 board with 4 MB flash or more (a WROOM dev kit is the easiest) and its native USB port (often marked "USB"). The PCB
antenna hears strong cells; a "-1U" kit with an external antenna hears more.

**Flash it** from the browser: open the [flash page](https://jonathanmuller.github.io/NoModem/) in
Chrome or Edge, plug the board in, press Install (leave "erase" unticked to keep a stored crystal value). Or build
it with ESP-IDF v6.1.1:

```sh
. ~/esp/esp-idf-v6.1.1/export.sh
cd apps/cell_scan
idf.py set-target esp32s3
idf.py build flash monitor
```

If the board's only USB port goes through a USB-UART chip (CH343, CP2102) instead of the S3's native USB, use
`idf.py -D CONSOLE_UART=1 set-target esp32s3`: the console then runs on UART0 (115200 baud), the port that chip
gives you.

**Commands** at the `lte>` prompt:

| Command | What |
|---|---|
| `scan` | Every 100 kHz of the FDD downlink bands the radio reaches (1840-1880, 1930-2020, 2110-2200, 2350-2360, 2620-2690 MHz); any key stops it (every `scan` form), the table then shows what it found so far |
| `scan <band>` | The full reachable range of one band, e.g. `scan 4` (2110–2155 MHz) or `scan 41` (TDD, 2496–2690 MHz). On shared frequencies a cell may be labelled with another band until SIB1 identifies it. |
| `scan <from> <to>` | A range in MHz, e.g. `scan 2110 2170` |
| `nr` / `nr <band>` / `nr <MHz>` | 5G NR cells (n1, n3 above 1840 MHz, n7, n25, n30, n34, n38-n41, n66, n70): SSB frequency, PCI, signal and the MIB. Faster after an LTE `scan` has stored the crystal. No SIB1, so no operator name |
| `lock <MHz> [PCI]` | Signal meter for the strongest cell there (or that PCI), a line about every second; any key stops |
| `xtal` / `xtal set <ppb>` / `xtal clear` | Show / store by hand (a value you measured, e.g. with `ppb` below and `lock`) / forget the crystal correction |
| `selftest` | Made-up cells through the detector: should end with `0 wrong` and `0 phantoms` |
| `diag <MHz>` | One raster point with every step of the search printed (the crystal value is not stored) |
| `ppb <value>` | Sets the crystal correction (ppb, positive when the board's clock runs high) until the next reset, without storing it: for a board whose cells never give a MIB. A steady `lock` offset of +46.9 kHz at 2137.5 MHz is `ppb -21941` |
| `gain <index>` | Fixed receive gain, an index into the radio's gain table, not dB (the start sets 40; `-1` hands it to the radio's AGC) |
| `heap` | Free internal RAM, its low point, and the unused stack of the scan task |

**The table:** frequency, band, cell number (PCI), FDD or TDD, width and antenna ports (from the cell's MIB),
signal (dB, relative to this board's input) and SNR. For 10, 15 and 20 MHz FDD cells and 15 and 20 MHz TDD cells (1, 2
or 4 ports), `details` shows the cell's SIB1: its operators (PLMN, MCC/MNC), area code (TAC) and 28-bit cell identity;
TDD cells also their UL/DL configuration and special subframe pattern (`TDD config 2/7`). 15 and 20 MHz need
a board with PSRAM (`details: 15/20 MHz cells need a board with PSRAM`). Other widths say `details: 10, 15 and 20
MHz cells only for now`. 10 MHz TDD cells give their
MIB only (`TDD: SIB1 of 10 MHz TDD cells not yet`); extended-CP cells (rare) may be missed, and TDD ones say `TDD
extended CP: not supported`. Every cell also gets one `JSON` line.
A very strong cell (for example one cabled to the board) also reaches the radio 16, 32 or 48 MHz away from its
frequency, because the 16 MS/s capture folds them onto each other. The scanner re-checks every cell it finds with a
40 MS/s capture, where such copies land elsewhere, and lists only the real one.

> **Privacy:** a scan tells where you are. The cell identity, TAC and operator together point to the towers near
> you. Hide them before you post a scan (the issue template reminds you).

**Crystal:** each scan measures the board's crystal on the strongest cell it decoded, and stores the value in the
board's flash (NVS) when it is new or moved by more than 1 ppm. The connecting firmwares use it automatically
(below, "Crystal correction"). Flashing another firmware keeps it; erasing the whole flash removes it. A scan
starts with a ±50 kHz search (any board), then narrows to ±15 kHz once the crystal is known.

## With a lab

> **Lab use only.** Everything below assumes a shielded lab: the board cabled (through attenuators) to a test
> LTE cell you are authorized to use, with permission to transmit on its frequencies. Never connect an antenna.

### What you need

| What | Notes |
|---|---|
| An ESP32-S3 board | Any ESP32-S3 dev kit with 4 MB flash or more, and USB. A version with an antenna connector (e.g. "-1U" kits with U.FL) is easiest to cable. |
| A Monogoto SoftSIM | A software SIM: you get its profiles from Monogoto / Onomondo (see "The SIM" below). No SIM card slot is needed. |
| A test LTE cell | A lab eNodeB (for example srsRAN) that fits this code (see "The cell"), whose core network accepts your SIM. |
| RF cable + attenuators | Between the S3's antenna port and the cell, sized for the S3's maximum output. |
| A PC | Linux or macOS, with ESP-IDF **v6.1.1** and Python 3 (nothing else to install). |

### The cell

A build signs in to cells of one width: 10 MHz, or 20 MHz with `LTE_CELL_20MHZ=1` in the environment (experimental). On a
cell of the other width the console says which build it needs. A 10 MHz build knows one frequency; out of the box that is a
made-up **example cell** at the band centre: it builds and starts, but finds no cell. Put your cell's frequency in
first ("Your cell" below).

| | 10 MHz (the default) | 20 MHz (`LTE_CELL_20MHZ=1`, experimental) |
|---|---|---|
| Band | band 1 (example: 2140 / 1950 MHz, EARFCN 300) | any FDD band the S3 tunes (lab: band 7); downlink found by a scan or named in the build, uplink from SIB1's band |
| Cell number (PCI) | any: found on the chip (reference signals), tables made on the chip | any: found on the chip (PSS/SSS), tables made on the chip |
| Bandwidth | 50 PRB (10 MHz) | 100 PRB (20 MHz) |
| Ports, PHICH | two ports, normal CP, PHICH normal, Ng = 1 | two ports, normal CP, PHICH normal, any Ng (from the MIB) |
| Network code (PLMN) | read from the cell | read from the cell |
| Random access | read from the cell: preamble made on the chip for its root sequence and zone (any), kept in the `prach` flash partition; PRACH configurations 0-15 (format 0) | the same; SIB2 read again when SIB1's valueTag changes |

The preamble follows the cell: the first sign-in after a change makes it (about a second,
once; the console says "preamble made for the tower's settings") and the next sign-in uses it.

### The `private/` folder

Everything about your own lab stays in one folder, `private/`, at the top of the repo. The repo ships it with
**example values** (the example cell, a SoftSIM of zeros), so you can see exactly what goes where. Replace them with
yours, and **never commit or publish your real ones** (`git update-index --skip-worktree private/...` helps).

```
private/
├── lab_cell/                your cell (next section)
│   ├── sdkconfig.cell       a 10 MHz cell's values: frequencies, crystal
│   └── sdkconfig.cell20     a 20 MHz cell's, if you have one
├── sim/profile.txt          your SoftSIM profile, one line of hex ("The SIM" below)
├── board_mac                optional: your board's MAC, so the lab scripts find its port
└── privacy_terms.txt        optional: words scripts/lab/privacy_scan.sh must never find in public files
```

Steps:

1. Open the files in `private/`: each holds an example of what goes there.
2. Run the scanner on your cell (`scan`, or `lock <MHz>`): it gives the downlink frequency for `sdkconfig.cell` and
   stores the board's crystal value.
3. Write `sdkconfig.cell` ("Your cell" below).
4. Put the SoftSIM profile in `private/sim/profile.txt` ("The SIM" below).
5. Build with `LTE_SOCKETS_LAB=1` ("Build and flash the example" below).

### Your cell

The 10 MHz cell's frequencies are build settings (`menuconfig` → "LTE cell and board").
Keep yours in `private/lab_cell/sdkconfig.cell`, unpublished (whole MHz; one setting per line, no comments after a value):

```
CONFIG_LTE_CELL_DL_MHZ=2140
CONFIG_LTE_CELL_UL_MHZ=1950
```

A 20 MHz build finds the cell by itself, but signs in only to the frequencies you allow (kHz, comma separated), in
`private/lab_cell/sdkconfig.cell20`; the others it only prints. Or name one cell, then it does not search:

```
CONFIG_LTE_CELL_JOIN_KHZ="2650000"
```

(`CONFIG_LTE_CELL_DL_MHZ=2650` names it.) Only if you need them:

| Setting | What |
|---|---|
| `CONFIG_LTE_CELL_PCI` | Sign in to this cell number only; without it the board takes the cell it finds on the frequency |
| `CONFIG_LTE_BOARD_XTAL_PPB` | The crystal correction, instead of the scanner's stored value |

Then build with `LTE_SOCKETS_LAB=1` in the environment, in a new build folder: the build adds `sdkconfig.lab` (the
radio may transmit) and `private/lab_cell/sdkconfig.cell`, and stops without them. For a 20 MHz cell add
`LTE_CELL_20MHZ=1`: the build then takes `sdkconfig.cell20`.
`scripts/lab/build.sh` does this for the lab builds.

### The SIM

Order SoftSIMs from Monogoto. They come as a CSV file (columns ICCID, IMSI, MSISDN, profile). The `profile`
column is the SIM in hex: copy it for one SIM into a one-line text file, `private/sim/profile.txt`. It holds the SIM's
identity and keys: keep it secret. (Onomondo's own SoftSIMs give the same hex with the
[Onomondo SoftSIM CLI](https://github.com/onomondo/onomondo-softsim-cli): `softsim next --format=hex`.)

Your cell's core network must know this SIM (IMSI, K, OPc). The code asks for no APN: the network's default
APN is used.

In your own app you can also pass the SIM directly: `lte_netif_set_sim()` (IMSI, K, OPc) or
`lte_netif_set_sim_profile()` (the hex text). Both keep it in RAM only.

### Build and flash the example

```sh
# ESP-IDF v6.1.1, installed once with ./install.sh esp32s3 (see Espressif's guide)
. ~/esp/esp-idf-v6.1.1/export.sh
cd apps/lte_sockets
export LTE_SOCKETS_LAB=1                     # your cell (private/lab_cell, "Your cell") and transmit on
idf.py set-target esp32s3
idf.py menuconfig                            # check the settings below
idf.py build flash
```

Without `LTE_SOCKETS_LAB` the build is for the example cell, with transmit off. Two settings in `menuconfig` →
"Component config":

- **"The radio may transmit"** (`LTE_NETIF_ALLOW_TX`, in "LTE network interface"). Off by default: then the
  library refuses to start and sends nothing. `LTE_SOCKETS_LAB=1` turns it on: only in the lab setup described
  above.
- **"Board: crystal correction"** (`LTE_BOARD_XTAL_PPB`, in "LTE cell and board"). The default 0 means auto:
  the value the scanner stored on this board. See "Crystal correction" below.

For a 20 MHz cell: the same steps with `LTE_CELL_20MHZ=1` too, in another build folder.

**Transmit step at 20 MHz** (`LTE_NETIF_TX_GAIN`, default 14): it fits our cable. When yours loses more, the board hears
the cell but sign-ins end with "the tower gave no uplink turn" or "no data connection": go up one or two steps at a time,
to 17 at most; on a short cable with little attenuation go down. An existing build folder keeps its old value.

### Run it

From the repository root:

```sh
python3 scripts/load_sim.py --port /dev/ttyACM0 private/sim/profile.txt
```

This loads the SIM into the board's RAM and then shows the board's output (Ctrl-C to quit). Run it again after
every reset or flash: the board forgets the SIM. Don't use `idf.py monitor` for this: opening the port the usual
way resets the S3 and erases the SIM again.

The example then signs in, prints the address, does a DNS lookup, one UDP and one TCP exchange with the
network's DNS server, stops the library and starts it again, sends UDP on the new link, and stops. A good run prints, near the end:

```
lte_sockets: done: lookup OK, udp OK, tcp OK, after link loss OK
```

Typical: an address after 5 to 10 s. Failed sign-ins in between are normal; the library retries by itself.

On a 20 MHz cell the board starts with the last cell that worked, else it scans (about half a minute, or some 5 minutes
when no carrier is on a whole MHz) and tries the cells you allow, the strongest first. Each try ends with a line
`a20: attempt ... stage=...` that says how far it got.

### Crystal correction

The radio's frequency comes from the board's 40 MHz crystal, which is off by some ppm on every board.

**Auto (the default).** Leave `LTE_BOARD_XTAL_PPB` at 0. Run the scanner once on the board, near any LTE cell or in the
lab: it stores the board's value. `lte_sockets` and your own app on `lte_netif` then start from it. With nothing stored
they use 0.

**Manual.** Any other value wins over the stored one. To find it by hand, if sign-ins never get past "no tower
found" or "the tower gave no uplink turn":

1. Run the example and look for `lte: sync CFO=<n> Hz` lines (the frequency error seen on the cell).
2. New value = old value - n × 1000 / f, with f the cell's downlink in MHz. Example at 2140 MHz: CFO = +2000 Hz
   with -10000 → -10000 - 935 = -10935.
3. Rebuild and check again. A few kHz is fine (the lab board shows +1 to +3 kHz as it warms up).

The line only appears when the error is under about 5 kHz (2.4 ppm). If it never appears, the value is too far
off: try values 2000 apart (2000, -2000, 4000, -4000, ... up to about ±20000) until it does, then use the rule
above.

The phone follows the crystal as the chip warms and cools. A 20 MHz build finds its cell within about 6 ppm of the starting value
and stores what it learned; a 10 MHz build within about 8 ppm, and it starts from the stored value again after a reset.

### When it does not work

| You see | Usually |
|---|---|
| `ESP_ERR_NOT_ALLOWED` at start | "The radio may transmit" is off |
| `waiting for the SIM` forever | Load the profile with `scripts/load_sim.py` (after every reset) |
| Only "no tower found" | Cell off, the build's cell values ("Your cell"), cable, or crystal value far off |
| "the tower gave no uplink turn" most of the time | Crystal value, or uplink attenuation too high or too low |
| "access not confirmed by the tower" | Radio: the cell's answer to the first message never came (crystal, attenuation) |
| "the SIM keys were not accepted" / "the network refused the subscriber" | The core network doesn't know the SIM |
| "attached, but no data connection" | The core network has no default APN for this SIM |

## The test cell

`apps/cell_tower` makes one ESP32-S3 a small LTE test cell. It is experimental: what works and what does not is in the
[README](../README.md#progress).

> **Shielded lab or licence only.** The board sends nothing until it is built with `CELL_TOWER_LAB=1` **and** gets a
> start command. Cable it first. Phones on this cell cannot
> make calls, **also no emergency calls**: use only test phones, and keep all others out of its reach.

You need:

| What | Notes |
|---|---|
| An ESP32-S3 board | As for the phone side. Run the scanner on it once near a real cell first: the test cell uses the stored crystal value, and phones ignore a cell that is too far off frequency. |
| A cable and attenuators | Between the board's antenna port and the phone or modem under test, inside the shielded lab. |
| A test device with LTE band 1 | Tested with one Android phone. |
| A test SIM whose keys you know | A programmable SIM with IMSI, K and OPc. The network code must be a test or private one (MCC 001 or 999); with any other the cell refuses to start. |

Build and flash it (no files in `private/` are needed; the cell is fixed: 2140 MHz down, 1950 MHz up, 10 MHz wide):

```sh
cd apps/cell_tower
export CELL_TOWER_LAB=1      # transmit allowed: lab only
idf.py set-target esp32s3
idf.py build flash
```

This standard build is made for a normal phone. For our own S3 phone (`apps/lte_sockets`) the cell needs two more options in
its build: `export TOWER_DEFS="M4_MSG3_THIRD=1;M4_SI_WINDOW=1"`.

Without `CELL_TOWER_LAB=1` the board refuses to start the cell. Set it before the first `set-target`, in a new build
folder. The cell stops by itself after 30 minutes; reset the board and start it again for more.

Start it: open the board's serial port in a terminal and send one line with the card's values, separated by spaces (a second card can follow on the same line):

```
r <IMSI> <K, 32 hex digits> <OPc, 32 hex digits>
```

The board does not print the values and keeps them in RAM only, so send the line again after every reset. Your terminal
program may keep a log: these are your SIM's keys. The cell takes its network code from the first card, and stays
silent until it gets the line. `x` with a number
right behind it (`x-5000`) stores a crystal value in ppb by hand.

On the phone, add an APN for the test network (any name): some phones never try to sign in without one. Then turn
airplane mode off and wait: finding the cell can take more than a minute. A good sign-in prints:

```
auth: subscriber matched, STATUS then Authentication Request (1), frame ...
auth: RES verified (1), frame ...
attach: complete, the UE has its address (1), frame ...
```

**Internet for that phone, through a PC.** The lab build can hand the phone's packets to a computer on the board's USB
cable. After the start line, close the terminal and run this from the repository root (Python 3.8 or newer, `pip install pyserial`):

```sh
python3 scripts/lab/internet.py /dev/ttyACM0
```

The phone then reaches what the computer reaches: slowly, about 6 kB/s down and 4 kB/s up. Nobody reaches the phone from
outside. Ctrl-C ends it.

**Text messages.** Type `t 99910001 Hello` in that program: the text goes to the first card's phone, `99910002` is
the second card's. What a phone sends to `15550100` appears there; texts between the two cards work, too. Nothing leaves the cell.

## The 5G cell and phone

`apps/nr_cell` is a small 5G test cell, `apps/nr_phone` a 5G phone, still work in progress. How far each is:
[README](../README.md#progress). Both use one frequency: 2140 MHz down, 1950 MHz up (band n1).

> **Shielded lab or licence only**, as for the 4G test cell above, with the same rules: cable first, test devices and
> test SIMs only, **no calls to anybody, also no emergency calls**.

Run the scanner once on each board first: both use the crystal value it stores. Then build and flash, each on its own board:

```sh
cd apps/nr_cell                              # the cell
export NR_CELL_LAB=1                         # transmit allowed: lab only
idf.py set-target esp32s3
idf.py -p <port of the cell> build flash
```

```sh
cd apps/nr_phone                             # the phone
export NR_PHONE_LAB=1                        # transmit allowed: lab only
idf.py set-target esp32s3
idf.py -p <port of the phone> build flash
```

Without these settings the cell refuses to start and the phone only listens. Set them before the first `set-target`, in a
new build folder.

**Start the cell** with one line, as the 4G cell: `r <IMSI> <K, 32 hex digits> <OPc, 32 hex digits>`, up to three cards on
the line. It takes cards of a test network only (MCC 001 or 999), refuses all others, falls silent when a
device without one of its cards tries to join, and stops by itself after 30 minutes.

**The phone** has a prompt, `lte>`. It is `lte_netif` with the 5G radio, so everything after the sign-in goes through plain sockets:

| Type | What |
|---|---|
| `nr`, `sib1 2139.85` | Searches for 5G cells as the scanner does; looks for one cell and reads its settings. Nothing is sent |
| `card <IMSI> <K> <OPc> 15` | A test card (MCC 001 or 999), here with access class 15: our cell marks itself reserved for its operator, and a phone may come only with a card of that network and class 11 or 15 |
| `signin [SSB MHz] [step] [PCI]` | Signs in and stays online by itself until `off`. Without a frequency the phone looks where it was the last time, then in all of band n1, and takes the strongest cell that is for its card. It sends as loud as the cell asks, but never above the transmit step (0 to 17; 15, the default, fits our cable) |
| `ping 60 [host]` | Once a second for 60 seconds, the cell if no host is named |
| `name example.com`, `get <host>[:port][/path]` | A name lookup; a file by HTTP, with its rate |
| `text 15550100 Hello` | A text message to the cell's console. Texts that come are shown at any time |
| `wait 45` | Does nothing for so long: after 30 quiet seconds the cell lets the phone go, and it rests |
| `off` | Signs off, and says what the link was like |

For the internet the PC must have the cell's port: `python3 scripts/lab/internet.py <port of the cell>`. What you type there goes to the
cell: `t 99910001 Hello` sends a text to the first card's phone, also when it rests.

**A cell that is not ours** (yours to use, in band n1, 10 or 20 MHz wide, 15 kHz): the board must have a device number of its own, see the head of
`apps/nr_phone/CMakeLists.txt`; load the card with `scripts/load_sim.py` and name the cell: `signin <SSB MHz> <step> <PCI>`. What a
network refuses is not tried again before the standard allows it. What the phone cannot do yet: [roadmap](roadmap.md#5g-appsnr_cell-appsnr_phone-lab-only).

## The 3G cell and phone

`apps/umts_cell` is a small 3G test cell, `apps/umts_phone` a 3G phone, still work in progress. How far each is:
[README](../README.md#progress). Both use one frequency: 2140 MHz down, 1950 MHz up (band 1).

> **Shielded lab or licence only**, as for the 4G test cell above: cable first, test devices and test SIMs only. **A phone on this cell reaches
> nobody by a call, and emergency calls are refused.**

**One board or two.** One board alone sends and listens by turns: sign-in, text messages and slow data. For phone calls and
usable internet one board sends and a second one hears, each with its own cable to the phone, both on the PC's USB.

Run the scanner once on each board first: all of them use the crystal value it stores, and the cell does not start without one. Then:

```sh
cd apps/umts_cell                            # the phone: apps/umts_phone and UMTS_PHONE_LAB=1
export UMTS_CELL_LAB=1                       # transmit allowed: lab only
# export UMTS_CELL_PART=send                 # two boards: the sending one ...
# export UMTS_CELL_PART=hear                 # ... and the hearing one (it has no transmit code)
idf.py set-target esp32s3
idf.py -p <port> build flash
```

Set these before the first `set-target`, with a new build folder for each part. From the repository root, let the PC take the port:

```sh
python3 scripts/lab/internet.py <port>                                   # one board
python3 scripts/lab/umts_two.py <port of the sender> <port of the ear>   # two boards; needs libopencore-amrnb0 for calls
```

What you type there goes to the cell. Start it with one line, up to two cards on it:

```
s <seconds> <power step, 0 to 8> <barred, 0 or 1> <options> <IMSI> <K, 32 hex digits> <OPc, 32 hex digits>
```

Options, add them up: 1 for larger data blocks (faster), 2 for encryption, and with two boards 4 for a data channel. **For internet on two boards
use 5:** 38 kB/s down and 5.8 up with an Android phone. The channel comes with the phone's mobile data and goes after 30 quiet seconds; while one
phone has it, a second one and calls wait. **Phone calls work without encryption only**, and with mobile data switched off on the phone.
Start with a low power step.

| Type | What |
|---|---|
| `t 99910001 Hello` | A text to the first card's phone; `99910002` is the second card's. A phone's texts to `15550100` appear here |
| `o 99910001 15550123` | Two boards: calls the phone, with that number shown. `e` hangs up. A phone's own call is taken at once |
| any other key | The cell falls silent at once |

The far end of a call says a made-up vowel. What the phone says is only counted, never kept.

**The limits:** network codes 001 and 999 only, low power, one phone in a call.
After each run the board restarts and waits for the next line.

**The 3G phone** knows nothing of our cell: it finds a cell at 2140 MHz, reads its settings and signs in as any phone does. It has a made-up card at the start,
`999700000000001` with the published test keys of 3GPP TS 35.208 (set 1); that goes on the cell's start line. Its console:

| Type | What |
|---|---|
| `listen 20` | Finds the cell and reads it, 20 seconds. Sends nothing |
| `card <IMSI> <K> <OPc>` | Another card of a test network (001, 999) |
| `signin 2` | Signs in at power step 2 of 0 to 3 and stays online, back by itself after a lost link |
| `ping 600 - 5` | Pings the cell for 600 seconds, one every 5 |
| `name example.com`, `get example.com` | A name lookup; a page over TCP. The cell needs its PC program for these |
| `text 15550100 Hello` | A text message. Those that come are printed |
| `off` | Ends the link |

With nothing to do it listens at its paging times only. In your own app it is the interface of [Sockets](sockets.md), with `CONFIG_LTE_RADIO_3G`, at the moment for test cards only.

**What it cannot do:** its one radio either sends or hears, and the turn takes 0.4 ms. That is enough for the channels that phones share (RACH and FACH), not for a
dedicated channel, on which a phone sends and hears at the same time. So **no phone calls, no fast internet, and no cell that puts its phones on a dedicated
channel at once**, as many public networks do. The cell's common channel must have a spreading factor of 64 or more. No UEA2 and UIA2 yet: a cell must accept the
older UEA1 and UIA1, which every 3G phone has.

## The NB-IoT cell

`apps/nb_cell` is a small NB-IoT test cell: a carrier of its own, 200 kHz wide, at 2140 MHz down and 1950 MHz up (band 1). One board does it all.

> **Shielded lab or licence only**, as for the 4G test cell above: cable first, test devices and test SIMs only.

Run the scanner once on the board first: the cell uses the crystal value it stores, and does not start without one. Then:

```sh
cd apps/nb_cell
export NB_CELL_LAB=1                         # transmit allowed: lab only; before the first set-target, in a new build folder
idf.py set-target esp32s3
idf.py -p <port> build flash
```

Let the PC take the port, from the repository root: `python3 scripts/lab/internet.py <port>`. What you type there goes to the cell. Start it with
one line, up to three cards of one test network (001 or 999) on it:

```
s <seconds> <power step, 0 to 17> <barred, 0 or 1> <receiver gain, 0 to 90> [<cell's number, 0 to 503>] <IMSI> <K, 32 hex digits> <OPc, 32 hex digits>
```

Over our cable, step 8 and gain 70 were right: the device read -84 dBm. Start with less power.

| Type | What |
|---|---|
| `t 99910001 Hello` | A text to the first card's device, also when it rests; `99910002` is the second card's. A device's texts to `15550100` appear here |
| `p 5` | The cell pings the connected device every 5 seconds; `p 0` ends it. The answers are counted in the line that comes every 5 seconds |
| any other key | The cell falls silent at once |

All data goes the way that every NB-IoT device must know: inside the signalling messages, encrypted ("control plane"). So it is slow: a ping takes
0.3 s, and packets have 576 bytes at most. After 20 quiet seconds the cell lets the device go; it comes back by itself, or when the cell calls it.
The device must allow NB-IoT in band 1 and a cell without a second one beside it ("standalone").

**The device does not find the cell?** A cold board can be too far off its frequency: let it send for one or two minutes, then switch the device on.
**The cell was started again?** It has forgotten the device, which signs in anew by itself, usually within a minute.

## DECT NR+

`apps/dect`, one app for both sides, work in progress: how far it is says the [roadmap](roadmap.md#dect-nr). Two boards on a cable with an
attenuator, in a shielded lab: the app is [no approved DECT device](how-it-works.md#dect-nr). Run the scanner once on each board first, for
the crystal value. Then:

```sh
cd apps/dect
export DECT_LAB=1                            # transmit allowed: lab only
idf.py set-target esp32s3
idf.py -p <port> build flash
```

| Type | What |
|---|---|
| `ft 0 1667` | The fixed side at power step 0, the weakest of 0 to 17 (raise it until `SNR` in the report is above 10 dB), on channel 1667 (1890.4 MHz); odd channels 1657 to 1677. A third number is the receiver's gain, 60 unless given; a fourth the fastest kind of signal for data, 0 (robust) to 4 (fast), 4 unless given: the other side's answers say which one is used |
| `pt 0 1667` | The portable side: finds a fixed one on that channel, joins it and stays |
| `send Hello` | A text to the other side |
| `load` | A numbered piece of data in every packet, checked by the other side; `load 0` ends it |
| `off` | Ends it, with a line of results |

## Tests on a PC

They need no board and send nothing. Linux, a C compiler with 32-bit support (`gcc-multilib`); with `tshark` and Python's
`cryptography` more is checked. From the repository root:

| Script | What |
|---|---|
| `components/common/lte_sec/host/build.sh run` | Keys and ciphers against published values |
| `components/common/sms/host/run.sh` | Text messages: alphabets, long ones, copies, memory full |
| `components/modem/lte_ue/host/srb1_loss_test.sh`, `phone10_sim.sh`, `mhz20_sim.sh` | The 4G phone: lost messages, and whole links in a simulation |
| `components/tower/core/host/build.sh run`, `inet_test.sh`, `components/tower/enb/host/run.sh` | The 4G cell: sign-in, internet, radio side |
| `components/common/nr_l3/host/run.sh` | 5G messages, keys, phone and cell against each other |
| `components/modem/nr_ue/host/run.sh` | The 5G phone's access and sign-in against the cell's code, then minutes of its life: rest, texts, lost cells |
| `components/common/umts/host/run.sh` | 3G ciphers against published values, messages, phone and cell against each other |
| `components/tower/umts/host/run.sh` | The 3G apps themselves, each a process, over a made-up cable |
| `components/tower/nb/host/run.sh` | The NB-IoT cell: signals up and down, messages; with Python's `numpy` and `pycrate` a made-up device signs in, rests, pings and texts, with lost blocks too. Given a folder with srsRAN 4G's source and build, that judges the signals down |
| `components/common/dect/host/run.sh` | Both sides of a DECT NR+ link in simulated time: drifting crystals, breaks, lost packets, a weak signal. Given folders with DECT-NR-Plus-SDR and srsRAN 4G, that judges our signal and messages both ways |

The checks on GitHub run these. Four more are optional and not run there: `components/common/nr/host/run.sh` needs recordings
of 5G cells and `components/tower/nr/host/run.sh` srsRAN 4G's source and build (it judges the 5G cell's signals), as does
`components/modem/lte_ue/host/srsran/run.sh` (the 4G phone's signals, both ways): they are not in the repository; `components/tower/core/host/inet_sim.py` tests `internet.py` with a made-up phone and needs `sudo`.
