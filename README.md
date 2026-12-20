<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/logo/lanetag-hub-logo-dark.svg">
  <img alt="LaneTag Hub" src="docs/logo/lanetag-hub-logo.svg" width="540">
</picture>

# LaneTag Hub (lanetag-hub)

> **Parts:** the printers, boards, readers and other gear that go with this project are listed at [projects.die-hard.net/gear](https://projects.die-hard.net/gear) (Amazon affiliate links).

> **Part of the LaneTag family:** see how the readers, plugins, hub and OrcaSlicer plugin work together at [projects.die-hard.net/lanetag](https://projects.die-hard.net/lanetag).

One board for filament accessories on any Klipper printer. Runs on
RP2040, RP2350, SAMD21 and ESP32 boards.

- **IFS** (now): two to four IFS units on one link, seen by the printer as
  one IFS with 8, 12 or 16 channels.
- **VDS dryer** (planned): the dryer on the same board as one more unit on
  the RS-485 bus, routed by its `M10`-`M22` commands. The VDS link is known
  now: RS-485, 115200 8N1, three wires (A, B, GND), the same as the IFS.
  Just one IFS and one VDS on an AD5X? A USB to RS-485 adapter is simpler,
  see ff-vds's [AD5X: IFS and VDS
  together](https://github.com/DIEHARDave/ff-vds#ad5x-ifs-and-vds-together).
- **Creality CFS** (status only, XIAO SAMD21): a CFS box as a unit, wired
  like an IFS unit; the hub addresses it and reads its slots, buffer,
  measuring wheel, temperature and humidity. Moves are not built yet and
  it has never run against a real box; see [docs/cfs.md](docs/cfs.md).
- **BMCU** (experimental, XIAO SAMD21): a BMCU as a unit next to IFS
  units, on its own Bambu-bus firmware (nothing flashed), wired like an
  IFS unit. Bench-tested with a BMCU370C (pull-back to length, confirmed
  stops); not yet behind a printer. BMCU-Klipper firmware later. See
  [docs/bmcu.md](docs/bmcu.md).

> **Status: early release.** The multiplexer core passes its native tests
> and runs end to end against simulated IFS units. On hardware it has been
> tried on a FLSun T1 with a hub on USB and two IFS units (8 lanes in AFC
> and HelixScreen, with
> [LaneTag Hub for Klipper](https://github.com/DIEHARDave/lanetag-hub-klipper)).
> No print through it yet.

Part of the LaneTag family:
[LaneTag Station Wi-Fi](https://github.com/DIEHARDave/LaneTag) (Wi-Fi NFC reader),
[LaneTag Bridge](https://github.com/DIEHARDave/lanetag-bridge) (USB NFC reader),
[LaneTag for Klipper](https://github.com/DIEHARDave/lanetag-klipper) (printer plugin),
LaneTag App (planned).

## How it works

Each IFS unit gets its own RS-485 transceiver; all of them share one UART
on the board, and the firmware picks the unit it talks to with each
transceiver's enable pin.

The same firmware serves two printer links and answers on the one that
asks, so you only choose how to wire it:

| Printer | Link | Needs |
|---|---|---|
| AD5X | the printer's own **IFS port** (RS-485), like an IFS Jacker; the port also powers the hub and the IFS units | one more RS-485 module |
| Any other Klipper printer (or an AD5X) | the board's **USB** port | a 24 V supply for the IFS units |

Connect only one of them to a running printer: the units can't take orders
from two.

To the host it is one IFS: channel 6 is unit 2's channel 2, `F13` reports
the merged status plus `channel_count: 8`, and `Z2` identifies the board.
See [docs/protocol.md](docs/protocol.md).

Host support:

- **Kiln OS**: `[ifs] channels: auto` in the
  [ifs-n-channels](https://github.com/DIEHARDave/kiln-os/tree/ifs-n-channels)
  branch reads `channel_count`.
- **Z-Mod (AD5X)**: requires
  [zmod_afc_full](https://github.com/DIEHARDave/zmod_afc_full). Its
  `ifs_port` option says where the hub is and gives AFC a lane for every
  channel: `/dev/ttyS4` for the IFS port, or the hub's
  `/dev/serial/by-id/...` name for USB. See its README, section "LaneTag
  Hub".
- **Other Klipper printers**:
  [lanetag-hub-klipper](https://github.com/DIEHARDave/lanetag-hub-klipper),
  the IFS driver (Kiln OS's IFS module) and AFC's IFS unit with an
  installer that finds the hub on USB. Run on Zmod or Kiln OS, it sets up
  their own plugin instead.

**USB name.** The RP2040-Zero, XIAO RP2350, XIAO SAMD21 and ESP32-S3
builds report the USB product **LaneTag Hub**, so the installer finds the
hub without sending anything to other USB devices, and LaneTag for Klipper
never takes it for a tag reader. The ESP32-C3's USB name can't be changed:
give its port to the installer (`tools/find_hub.py /dev/ttyACM0`) or write
it in `serial:` yourself. The S3 build runs its USB port through TinyUSB
for this: a board that shows no port is flashed with BOOT held while
plugging it in.

## Build

Each [release](https://github.com/DIEHARDave/lanetag-hub/releases) has ready-built firmware files for the RP2040-Zero, XIAO RP2350, XIAO SAMD21, ESP32-C3 and ESP32-S3, with checksums; its notes say what was tested. To build it yourself, with your own settings, use
[PlatformIO](https://platformio.org/):

```sh
pio run -e rp2040-zero -t upload     # or xiao-rp2350, xiao-samd21, esp32-c3, esp32-s3
```

Settings are build flags for now (see `src/board.h`): `UNITS` (1-4,
default 2), `UNIT_TYPE_1`-`UNIT_TYPE_4` (`UNIT_IFS`, or `UNIT_BMCU_BAMBU` for a BMCU on stock firmware: docs/bmcu.md), `HOST_LINK` (default: USB and IFS port both), pins.

Wiring and parts: [docs/wiring.md](docs/wiring.md).

## Tests

Linux or WSL, g++:

```sh
cd test/native
make test                                  # the core against simulated units
make sim && ./e2e.sh                       # end to end with fake_ifs.py
```

Mainline Klipper with lanetag-hub-klipper's `ifs.py` against the
simulator (needs a Klipper checkout with a linux-process
`out/klipper.dict`, a Python with Klipper's requirements, and
[lanetag-hub-klipper](https://github.com/DIEHARDave/lanetag-hub-klipper)
cloned next to this repo):

```sh
cd test/klipper
python3 test_hub_klipper.py --klipper ~/klipper --python ~/klippy-env/bin/python \
    --ifs-py ../../../lanetag-hub-klipper/ifs.py
```

## Credits

The idea of several IFS units behind one splitter comes from
[IFS Jacker](https://github.com/ninjamida/ifs-jacker) by ninjamida.
lanetag-hub is a separate implementation written from the IFS protocol
and observed behavior; it contains no IFS Jacker code.

## License

GNU GPLv3; see `LICENSE`.
