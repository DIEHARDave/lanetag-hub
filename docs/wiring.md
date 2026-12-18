# Wiring

> **Untested on hardware.** Check every pin with a multimeter before
> plugging in an IFS: the IFS cable carries 24 V next to the data pair.

## Never hot-plug a unit

**Power everything off before you plug or unplug a unit's bus cable:**
the hub's USB and every unit's 24 V. This goes for an IFS and a BMCU
alike, at either end of the cable.

A bus plug carries the unit's power or ground next to the A/B pair, and
its pins don't make contact all at once. For a moment the data pins can
see the 24 V side before ground connects. RS-485 transceivers take about
−7 V to +12 V on A and B; past that they latch up or break. Nothing looks
or smells burnt afterwards.

What it looked like on the T1 (2026-12-18), after a day of plugging cables
in and out with power on:

- Plugging a BMCU in froze the hub: still on USB, answering nothing.
  Unplugging its USB didn't help (it stayed powered through the units'
  cables); only cutting all power did. A latched-up transceiver does this.
- The BMCU's line then filled with garbage, and later both units went
  silent for good, through any cable or wiring order.
- The hub's transceiver modules stopped passing data. A replaced module
  brought the IFS back.
- The BMCU stopped hearing the bus: its transceiver's DE/RE pins sat at
  1.9 V when they should be low, so its receiver stayed off. Its
  processor still answered over its own USB port.

If units go quiet after a replug, suspect the transceivers first: swap in a
fresh module before rewiring anything else.

To make the hub harder to break:

- Use transceivers rated for **±60 V or more** on A/B ("fault-protected"
  RS-485 parts) in place of plain MAX3485 modules.
- Or add an RS-485 TVS diode (SM712 type, made for the −7/+12 V range)
  across A and B to ground at each hub-side module.
- Tie the grounds (see [bmcu.md](bmcu.md)) before the data pair can
  connect: a plug whose ground pin is longer helps.

## Parts

| Part | Count | Notes |
|---|---|---|
| Board: RP2040-Zero, XIAO RP2350, XIAO SAMD21, ESP32-C3 SuperMini or ESP32-S3 DevKitC | 1 | |
| 3.3 V RS-485 transceiver module with **separate DE and RE pins** (MAX3485, SP3485) | 1 per IFS | Not 5 V MAX485 boards (5 V on RO harms the MCU), not "automatic direction" modules (a unit can't be picked) |
| 3.3 V RS-485 module for the printer side | 1 | Only for the AD5X IFS port link; not needed with USB |
| 4-pin Molex Micro-Fit 3.0 sockets / plugs | 1 per IFS (+1 printer side) | The IFS cable connector |
| 24 V → 5 V buck converter | 1 | Powers the board from the IFS 24 V |
| 24 V supply | for 4 units | The AD5X IFS port powers up to 3 units |

## IFS bus

All transceivers share one UART:

```
MCU TX ──┬── DI (unit 0) ─┐           ┌─ A/B ── IFS unit 0
         ├── DI (unit 1)  │ RS-485    ├─ A/B ── IFS unit 1
         └── …            │ modules   └─ …
MCU RX ──┬── RO (unit 0)  │
         ├── RO (unit 1) ─┘
         └── …
EN0 ── DE+RE (unit 0)    EN1 ── DE+RE (unit 1)    …
```

DE and RE of each module are tied to that unit's EN pin. EN high = the
module drives its unit's bus and its RO floats; EN low = it listens and
drives RO. The firmware keeps every EN high while idle, sets only the
addressed unit high while sending (the others listen to silent units),
then flips the addressed unit low and the others high while the reply
comes back, so only one RO drives RX at a time.

Third-party IFS cables may have A and B swapped: if a unit never answers,
swap them.

On MAX3485 modules marked `EN VCC RXD TXD GND` (RS485 V2.05), the data
lines cross (TX to RXD, RX to TXD):

| Module pin | Connects to |
|---|---|
| RXD (= DI) | MCU **TX** |
| TXD (= RO) | MCU **RX** |
| EN (= DE+RE) | that unit's EN pin |
| VCC | 3.3 V |
| GND (next to TXD) | GND |
| A / B | the IFS data pair |

## IFS socket

The IFS cable, the AD5X's IFS socket and the Flashforge VDS dryer socket
use the same connector and signals:

- **Connector:** 4-pin Molex Micro-Fit 3.0. For your own leads, the
  43020 (plug) and 43025 (receptacle) housings mate with each other.
- **Signals:** +24 V, GND and the RS-485 pair A/B, 115200 baud 8N1.
- **+24 V** comes from the printer side and powers the IFS. The hub can
  take its own 5 V from it through the buck converter. The VDS has its
  own supply and leaves this pin unused.
- **24 V and GND positions** are the same across brands, at least
  Flashforge and Bambu cables (per the IFS Jacker readme). **A/B** is
  swapped on some third-party cables: cross A and B at the RS-485 module.
- **Power budget:** one AD5X IFS port powers up to 3 IFS. Use a separate
  24 V supply for 4.

Sources: the [IFS Jacker](https://github.com/ninjamida/ifs-jacker) readme
and the [ff-vds](https://github.com/DIEHARDave/ff-vds) field reports (a VDS
in an AD5X IFS socket works over RS-485 on three pins: A, B, GND).

Layout from a community wiring diagram for a two-IFS RP2040-Zero build
(not measured by us yet), latch at the top:

```
      [ Retaining clip / latch ]
    +----------------------------+
    |   [  GND   ]   [ +24 V  ]  |  <-- Power
    |                            |
    |   [ Data 1 ]   [ Data 2 ]  |  <-- RS-485
    +----------------------------+
```

| Cable | Data 1 (below GND) | Data 2 (below +24 V) |
|---|---|---|
| Flashforge | B | A |
| Most others | A | B |

The diagram doesn't say whether this is the mating face or the wire side.
Seen from the other side, left and right swap, which puts **24 V where GND
is expected**.

**Confirm every pin before wiring**, printer on, nothing plugged in:

1. Find GND: continuity to the printer frame or the PSU negative terminal.
2. Measure each other pin against GND. The one at a steady 24 V is the
   supply.
3. The last two pins are A and B. If a unit never answers, swap them.

Never connect the +24 V pin to an RS-485 module or a board pin.

## Printer link

The default firmware answers on both links. Wire one of them:

- **USB**: the board's USB port to any Klipper host. The host
  sees a serial port and talks IFS to it. On an AD5X with Z-Mod this needs
  [zmod_afc_full](https://github.com/DIEHARDave/zmod_afc_full) with
  `ifs_port` set to the hub's port.
- **AD5X IFS port**: one more RS-485 module on the host UART (Host TX to
  RXD, Host RX to TXD, EN to Host EN), A/B to the printer's IFS socket. On
  Z-Mod set zmod_afc_full's `ifs_port: /dev/ttyS4`.

**Don't feed the board from two 5 V sources.** With the buck converter on
the board's 5 V pin, disconnect it before plugging in USB (to flash, for
example), or put a Schottky diode in the converter's 5 V line.

## Default pins

| Board | IFS TX / RX | IFS EN (units 0-3) | Host TX / RX / EN |
|---|---|---|---|
| RP2040-Zero | GP4 / GP5 (UART1) | GP6, GP7, GP8, GP9 | GP0 / GP1 / GP2 (UART0) |
| XIAO RP2350 | D6 (GP0) / D7 (GP1) | D0, D1, D2, D4 | D9 (GP4) / D3 (GP5) / D5 |
| XIAO SAMD21 | D6 / D7 (SERCOM4) | D0, D1, D2, D3 | D4 / D5 / D8 (SERCOM2; UART pins fixed) |

XIAO SAMD21 with BMCUs (docs/bmcu.md): a BMCU's transceiver is wired like an IFS unit's (D6/D7, its own EN by unit position); the hub switches the UART to 1.25 Mbaud 8E1 for it. Tie the hub's GND to the BMCU's 24 V supply minus.
| ESP32-C3 | GPIO4 / GPIO5 (UART1) | GPIO6, 7, 10, 3 | GPIO21 / GPIO20 / GPIO1 (UART0) |
| ESP32-S3 | GPIO17 / GPIO18 (UART1) | GPIO4, 5, 6, 7 | GPIO15 / GPIO16 / GPIO8 (UART2) |

Change them in `src/board.h` or with build flags.

## Open questions

- AD5X IFS socket pin positions: known from a diagram only, see
  [IFS socket](#ifs-socket), measure before wiring.
- Whether one AD5X port powers 3 units under load (all motors moving).
