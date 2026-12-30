<div align="center">

# NoModem: 4G and 5G on a $5 ESP32-S3

### Need 4G in your project? Add a library, not a modem.

No modem chip. No SIM card. No extra hardware. Just an ESP32-S3.

![chip](https://img.shields.io/badge/chip-any_ESP32--S3-blue)
![framework](https://img.shields.io/badge/ESP--IDF-6.1.1-blue)
![licence](https://img.shields.io/badge/licence-AGPL--3.0-lightgrey)
[![sponsor](https://img.shields.io/badge/sponsor-%E2%9D%A4-ff69b4)](https://github.com/sponsors/jonathanmuller)

<img src="docs/img/devkitc-1.jpg" alt="ESP32-S3-DevKitC-1, a simple ESP32-S3 dev board" height="240">&nbsp;&nbsp;&nbsp;<img src="docs/img/s3-board.jpg" alt="Our development board, built around an ESP32-S3-WROOM-1U module" height="240">

<sub><b>Any ESP32-S3 should do.</b> Left: a plain dev kit (photo: Espressif). Right: our own board; its extra parts only helped debugging.</sub>

</div>

## The goal

**📦 4G as easy as Wi-Fi.** Your project needs to go online where there is no Wi-Fi? Add NoModem to your ESP-IDF project. Three calls,
then your sockets work as they always did:

```c
esp_netif_t *lte = lte_netif_create(&config);
lte_netif_set_sim_profile(hex, strlen(hex));    /* your SIM, as a file */
lte_netif_start(lte);                           /* online, and back online by itself */
```

**📡 One $5 chip for 3G, 4G and 5G, both ways.** An ESP32 can join a Wi-Fi network (**STA**) or be one (**AP**). NoModem brings the
same to mobile networks: the chip is a phone that joins the network, or the cell that phones join.

**This is real 4G, not a simulation.** The chip signs in to real base stations with a real mobile subscription, gets its IP address
from the operator and talks to the internet, with the same standard and the same encryption as your phone.

## Progress

**🎯 The target: 100 % in all six columns.** Then one $5 chip can sign in, go online, text and call on 3G, 4G and 5G, as the
phone and as the cell. This is where it stands today:

| | 3G phone | 3G cell | 4G phone | 4G cell | 5G phone | 5G cell |
|---|:---:|:---:|:---:|:---:|:---:|:---:|
| **Find the network** | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ |
| **Sign in with a SIM** | 🟡 | ✅ | ✅ | ✅ | 🟡 | ✅ |
| **Get data** | 🟡 | ✅ | ✅ | ✅ | 🟡 | ✅ |
| **SMS (send, receive)** | 🟡 | ✅ | 🟡 | ✅ | 🟡 | ✅ |
| **Phone call** | – | 🟡 | ⬜ | ⬜ | ⬜ | ⬜ |
| **All features** | **0 %** | **67 %** | **85 %** | **79 %** | **14 %** | **80 %** |

✅ works with equipment we did not build · 🟡 partly, or only between our own boards · ⬜ not yet

**Phone** (STA) = the chip joins a network. **Cell** (AP) = phones join the chip. [Help it reach 100 %](#help-it-reach-100-).

<details>
<summary><b>Every feature, one by one</b></summary>
<br>

✅ confirmed · 🟡 partly, or only between our own boards · ⬜ not yet · – does not apply

| | 3G phone | 3G cell | 4G phone | 4G cell | 5G phone | 5G cell |
|---|:---:|:---:|:---:|:---:|:---:|:---:|
| **Confirmed** | **0 of 10** | **8 of 12** | **11 of 13** | **11 of 14** | **2 of 14** | **12 of 15** |
| Find the cell / be found | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ |
| Read / send the cell's settings | 🟡 | ✅ | ✅ | ✅ | ✅ | ✅ |
| Sign in with a SIM | 🟡 | ✅ | ✅ | ✅ | 🟡 | ✅ |
| Encryption | 🟡 | ✅ | ✅ | ✅ | 🟡 | ✅ |
| IP address | 🟡 | ✅ | ✅ | ✅ | 🟡 | ✅ |
| Ping and DNS | 🟡 | ✅ | ✅ | ✅ | 🟡 | ✅ |
| Internet (UDP, TCP) | 🟡 | ✅ | ✅ | ✅ | 🟡 | ✅ |
| SMS | 🟡 | ✅ | 🟡 | ✅ | 🟡 | ✅ |
| Phone calls | – | 🟡 | ⬜ | ⬜ | ⬜ | ⬜ |
| Comes back after a lost link | 🟡 | 🟡 | ✅ | ✅ | 🟡 | ✅ |
| Stable for 10 minutes | 🟡 | 🟡 | ✅ | ✅ | 🟡 | ✅ |
| 10 MHz wide | – | – | ✅ | ✅ | 🟡 | ✅ |
| 20 MHz wide | – | – | ✅ | ⬜ | 🟡 | 🟡 |
| 30 MHz wide | – | – | – | – | 🟡 | 🟡 |
| Several phones at once | – | ⬜ | – | 🟡 | – | ✅ |

- **4G phone:** on a lab's 20 MHz base station it kept its address through 9 of 9 runs of 10 minutes, and 396 of 396 name
  lookups were answered (12 times asked again, the slowest after 15 s); these runs span the last four builds, all within one night. A
  rare crash (2 in about 12 hours of links before that) is not explained yet; after one forced at the console the phone had
  its address again by itself within 5 s. On our own 10 MHz cell, over a cable, it had an address 2 to 18 s after the start.
  Text messages went both ways there, special letters too, and one of 400 letters was there and back after 8 s; after a rest
  of 190 s it had a text 1 s after it was sent, 7 of 7 times. The 10 MHz code has not met a cell of another maker
  since it changed. Real phone calls need a call server (IMS) and stay out.
- **4G cell:** one Android phone at a time, about 6 kB/s down and 4 kB/s up; 600 of 600 pings in 10 minutes. Text messages go
  both ways, also when the phone was idle.
- **5G phone:** on two tries a lab's network refused our card before the SIM check: no 5G for this card. On our own cell, over a
  cable, it was online after 3.5 s, had 621 of 621 pings answered in 10 minutes (70 ms on the mean), looked up names, loaded a file of
  200 kB at 5.2 kB/s, and sent and got text messages; one of 209 letters arrived in two parts. After five rests of about 190 s it was
  back at once: a ping answered within 0.3 s, or the cell's text there within a second. When the cell was gone for 8 s it kept its
  address; when it was gone for about 45 s it signed in again by itself, some 2 s after the cell was back (one try each).
- **5G cell:** the modem held a link for 12 minutes, 726 of 726 pings, 3 to 5 kB/s down. 20 and 30 MHz are only announced: all
  it sends and hears fits in 10 MHz.
- **3G cell:** tested with one Android phone. Two boards (one sends, one hears): signed in after 4 s; text messages both ways;
  3,022 blocks from the phone read and 31 broken in 5 minutes. Calls, without encryption only: 5 of 5 to the phone, 4 of 5
  from it (once the second board did not find the phone on the call's channel). Internet on a data channel of its own: 38 kB/s
  down for one file over 40 s, up to 66 in all, and up to 5.8 kB/s up, 3 of 3 small web pages after 1 s each, pings 0.1 to 0.4
  s; right after the sign-in, while the phone's apps catch up, a ping took up to 7.6 s. In the phone's own browser Hacker News
  was complete after 3 to 8 s and a Wikipedia article could be read after 4 to 17 s, as much as the phone's apps left of the
  line; the first article after the sign-in took 26 to 45 s, because the phone's apps and the browser itself load much else
  then (at 24.5 kB/s, not measured again since). One phone at a time on that channel. One board alone, no PSRAM needed:
  sign-in after 8 s, encryption, text messages, no calls, and slow internet: about 0.6 kB/s up, which the phone's own apps
  fill; 1,028 blocks from the phone read and none broken in 2 minutes. Measured with an older test program only: 12 minutes on one
  link. Two phones at once: not tried with ordinary ones. They share one place to knock, and when both come at once one of them is read and the
  other repeats; on a PC both then sign in after 8 s. The far end of a call is a program on a PC.
- **3G phone:** reads a cell's settings and signs in as any phone does; tried on our own cell only, over a cable. Online after 6 s,
  encrypted; 121 of 121 pings answered in 10 minutes, after 1 s on the mean; a name after 0.7 s, a small web page at 0.35 kB/s; text
  messages both ways, up to 330 letters tried, also when it rested: there about 3 s after they were sent. It kept one link for 22 minutes,
  through three rests of 190 s. When the cell was off for 18 s, it signed in again by itself. It follows the cell when its crystal drifts
  with the chip's warmth: 2 ppm in that run. Phone calls are not possible with one radio, nor are cells that put their phones on a
  dedicated channel at once: there a phone must send and hear at the same time.

</details>

## How it works

1. **The radio:** the S3's Wi-Fi radio becomes a software-defined radio, based on
   [esp-sdr](https://github.com/ESPARGOS/esp-sdr). It reads the raw radio wave as numbers, and plays computed waves back out.
2. **The modem:** everything a modem chip does, in software on the two 240 MHz cores: signal processing, protocols, encryption.
   Parts come from [srsRAN](https://github.com/srsran/srsRAN_4G). The hard part is time: when a cell asks, the answer
   must leave exactly 4 ms later.
3. **The SIM:** a file instead of a card, a [SoftSIM](#the-sim-is-a-file-softsim).
4. **For your app:** a normal ESP-IDF network interface. Your sockets work as on Wi-Fi.

More in [How it works](docs/how-it-works.md).

## Try it in 5 minutes

The **cell scanner** shows the 4G and 5G cells around you. You need an ESP32-S3 and a USB cable, no SIM and no lab: it only
listens, and has no transmit code at all.

**1. Flash it** from Chrome or Edge on the [flash page](https://jonathanmuller.github.io/NoModem/), or
[build it](docs/getting-started.md#with-just-a-board-the-cell-scanner).

**2. Scan** (about a minute per band; the first scan on a new board takes longer):

```
lte> scan 1
   MHz   band  PCI  type  width   ports  signal (dB, relative)  SNR (dB)  details
  2140.0    1   37  FDD   10 MHz      2                  -47.8       9.6  PLMN 001/01 TAC 4321 cell 26113
  2145.0    1  211  FDD   10 MHz      2                  -55.2       4.1  no SIB1 (weak?)
```
<sub>(example values)</sub>

**No cells?** Go near a window and try `scan 3`, `scan 7` or `scan` for all bands. `selftest` tells you if the board is fine, `nr` looks
for 5G cells, `lock 2140.0` is a live signal meter. [All commands](docs/getting-started.md#with-just-a-board-the-cell-scanner)

> **Privacy:** a scan tells where you are. Hide the cell identity and area code before you post one.

## Connect to a real network (lab)

The chip speaks the same 4G as any phone, so technically a base station is a base station. **Legally it is different:** mobile
frequencies belong to the operators, and transmitting on them without permission is **illegal** almost everywhere and can disturb
real phones. So we connect in a shielded lab, over a cable, to base stations we are allowed to use, and that is the only way we
support. Transmitting is **off by default** in every build.

### The SIM is a file (SoftSIM)

A SIM card keeps your identity and a secret key. When a phone signs in, the network asks a question that only this key can
answer. A **SoftSIM** is the same thing as a file: here the ESP32-S3 gives the answer.

- **Where to get one:** from a provider, with a data plan, for example [Monogoto](https://monogoto.io) (the one we test with)
  or [Onomondo](https://onomondo.com). You get one long line of hex.
- **You cannot copy your own SIM card or eSIM into it:** they are built so that the key never comes out.
- **It is not free internet:** a network lets in only the SIMs it knows, and the data goes on that SIM's plan.
- **Keep the file secret:** whoever has it has your SIM.

### In four steps

1. **Find your cell** with the scanner and note its MHz. This also measures your board's crystal, which connecting needs.
2. **Write its frequencies** into `private/lab_cell/sdkconfig.cell`; in band 1, up is down minus 190. The board finds the
   rest by itself. (For a 20 MHz cell it is [another file](docs/getting-started.md#your-cell).)

   ```
   CONFIG_LTE_CELL_DL_MHZ=2140
   CONFIG_LTE_CELL_UL_MHZ=1950
   ```
3. **Put your SoftSIM** into `private/sim/profile.txt`. Never publish the `private/` folder with your own values.
4. **Build, flash, load the SIM:**

   ```sh
   cd apps/lte_sockets
   export LTE_SOCKETS_LAB=1        # transmit allowed: lab only
   idf.py set-target esp32s3
   idf.py build flash
   python3 ../../scripts/load_sim.py --port /dev/ttyACM0 ../../private/sim/profile.txt
   ```

About 10 seconds later you are online:

```
lte_sockets: LTE connected: address 192.0.2.17, DNS server 198.51.100.53
lte_sockets: getaddrinfo(example.com): 203.0.113.10
lte_sockets: done: lookup OK, udp OK, tcp OK, after link loss OK
```
<sub>(example values)</sub>

Now [use it in your own app](docs/sockets.md).

Hardware, cabling, 20 MHz cells and troubleshooting: **[Getting started](docs/getting-started.md#with-a-lab)**.

## Be the network (lab)

One ESP32-S3 can also be the cell, with just enough core network behind it to check a test SIM and give out an IP address. (For
phone calls the 3G cell needs a second one.)
A PC on its USB cable brings the internet.

| | 3G cell | 4G cell | 5G cell |
|---|---|---|---|
| **App** | `apps/umts_cell` | `apps/cell_tower` | `apps/nr_cell` |
| **Tested with** | one Android phone | one Android phone | one commercial 5G modem |
| **Frequencies** | band 1, 5 MHz wide | band 1, 10 MHz wide | band n1, 10 MHz wide |
| **How to** | [The 3G cell and phone](docs/getting-started.md#the-3g-cell-and-phone) | [The test cell](docs/getting-started.md#the-test-cell) | [The 5G cell and phone](docs/getting-started.md#the-5g-cell-and-phone) |

Same rules as above: a shielded lab or a licence, cables, your own test devices. All take only test SIMs (network code
001 or 999). **Nobody can be reached by a phone call from these cells, and no emergency service:** a call on the 3G cell ends at a program
on the PC, and emergency calls are refused.

## Good to know

- **Made for small data:** a few kilobytes per second, and small packets on the way up. Right for sensors and messages, not for
  video.
- **Work in progress:** it has no radio certification. A product you sell today needs a certified modem.
- **It cannot listen to calls or messages.** The scanner reads only what a cell announces to every phone.
- **ESP32-S3 only.** It has the speed and the vector instructions this needs; other ESP32s are not supported.
  For the original ESP32-WROOM-32D, [an independent fork](https://github.com/mcallistertad/NoModem/blob/feature/esp32-classic/docs/esp32-scan.md)
  uses a computer to search for LTE and 5G NR synchronization signals. Read the fork's lab notes first, as ESP-SDR calibration can emit RF.
- **Frequencies:** about 1840 to 2780 MHz, where many 4G and 5G networks are. [All bands](docs/bands.md)

## Help it reach 100 %

**Pull requests are very welcome.** You do not need a lab:

- **[Pick a roadmap item](docs/roadmap.md)**: good first issues are marked.
- **[Report your board](../../issues/new?template=board-report.yml)** or **[post a scan](../../issues/new?template=scan-report.yml)**.
- **[Propose an idea](../../issues/new)**, even a wild one.

**What I lack is test equipment.** NoModem is a side project, and I have access to a lab only a few days at a time. With my own
equipment I could test every evening. Sponsors make that possible:

- ✅ **Bought, thanks to sponsors:** a Samsung Galaxy phone. It joins the S3's own cell, so that side is tested with a real phone.
- 🎯 **Next big target:** two bladeRF 2.0 radios, one as a reference cell and one as a reference phone.

**[❤️ Sponsor NoModem](https://github.com/sponsors/jonathanmuller)**

Thank you to everyone who sponsored, and a big thank you to the professor who lets me use the lab's test cell between their own
experiments.

<sub>NoModem has no token or coin. Any crypto using its name isn't mine.</sub>

## Docs and licence

[Getting started](docs/getting-started.md) · [How it works](docs/how-it-works.md) · [Sockets over LTE](docs/sockets.md) · [Roadmap](docs/roadmap.md)

**GNU AGPL-3.0** ([LICENSE](LICENSE)): use it, change it, share it; keep the credits, and publish the source of anything you
build on it, even when it is only used over a network. Built on [srsRAN 4G](https://github.com/srsran/srsRAN_4G),
[esp-sdr](https://github.com/ESPARGOS/esp-sdr), [onomondo-uicc](https://github.com/onomondo/onomondo-uicc) and
[esp-sdr-zephyr](https://github.com/cyber-murmel/esp-sdr-zephyr), the port this project started from. Details:
[third_party/README.md](third_party/README.md).
