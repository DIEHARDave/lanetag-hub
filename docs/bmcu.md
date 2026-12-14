# BMCU support (planned)

A BMCU is an open 4-channel filament unit (CH32V203 MCU, one DC motor and
an AS5600 Hall sensor per channel, presence switches) that normally talks
to a Bambu printer as an AMS lite. LaneTag Hub will drive BMCUs as units
next to IFS units, so channels 1-8 can be two IFS and 9-12 a BMCU, all
behind one IFS-style link.

> **Status:** framing only. `src/bambu_bus.*` builds and parses Bambu bus
> packets (CRCs checked against packets from BMCU firmware). The BMCU
> drivers are not written; a build with a BMCU unit type stops with a
> message. No BMCU has been tested.

## Unit types

`UNIT_TYPES` in `src/board.h`, one per unit in channel order:

| Type | Unit | Link |
|---|---|---|
| `UNIT_IFS` | Flashforge IFS | shared IFS RS-485 bus, 115200 8N1 ASCII |
| `UNIT_BMCU_BAMBU` | BMCU on stock firmware | Bambu bus: RS-485, ~1.25 Mbit/s 8E1, binary (first) |
| `UNIT_BMCU_KLIPPER` | BMCU on [BMCU-Klipper](https://github.com/jarczakpawel/BMCU-Klipper) firmware | TTL UART / CH340, 115200, COBS + CRC32 (later) |

Each non-IFS unit gets a driver (`UnitDriver` in `src/units.h`) that
answers the IFS commands the core sends, so the core and the host's IFS
driver stay unchanged.

## Bambu bus (UNIT_BMCU_BAMBU)

The hub is the bus master (the printer's role); BMCUs only reply.
Several BMCUs share one bus by AMS number (A-D), so no per-unit EN pin:
one RS-485 transceiver with DE driven by the hub.

Link: RS-485 half duplex. Baud: the protocol notes say 1228800, BMCU
firmware sets 1250000 (within UART tolerance of each other); 8 data bits,
even parity, 1 stop bit. It needs its own UART: the IFS bus runs at a
different speed and framing.

| Board | UART for the Bambu bus |
|---|---|
| ESP32-S3 | third UART |
| ESP32-C3 | UART0, only with the USB printer link |
| RP2040 / RP2350 | PIO UART (both hardware UARTs are taken) |
| XIAO SAMD21 | SERCOM0: D10 (TX) / D9 (RX) |

Framing (`src/bambu_bus.h`): start byte `0x3D`; short packets (byte 1 ≥
`0x80`) with a type byte, long packets with 16-bit little-endian
sequence, length, target, source and command id. Length counts the whole
packet. CRC8 (poly `0x39`, init `0x66`) over the header bytes before it;
CRC16 (poly `0x1021`, init `0x913D`, not reflected) over everything
before it, low byte first.

AMS lite short packet types: `0x03` filament movement, `0x04` motion
status (read/set; the main status reply), `0x05` online check, `0x07` NFC,
`0x08` set filament info, `0x20` printer heartbeat (no reply; a BMCU drops
offline after about 1 s without one). Long commands seen: `0x0103`
version, `0x0211` read filament info, `0x0218` set filament info, `0x021A`
online, `0x0402` serial number.

### IFS commands on a BMCU (driver design)

| IFS command | BMCU |
|---|---|
| `F13` status | `0x04` motion status: online channels mask → `silk_state`, motion state → `FFS_state` (channel moves map onto the IFS load/unload states) |
| `F24 C` select | remembered (each channel has its own motor) |
| `F10 C L S` load | motion set "send out" on the channel, for L mm |
| `F11 C L S` unload | motion set "pull back" |
| `F39 C` release | short pull back |
| `F112` stop | motion set idle |
| `F22` / `F23` | inserted-channel flags from presence switches |
| `F21` | silk counters from the status reply where they exist, else zeros |
| `F42`, `F43`, F4x/F5x/F6x driver registers | `ok` with neutral values (DC motors, no TMC) |

Plus a heartbeat (`0x20`) about every 500 ms on the bus.

### Open questions (need a BMCU, or a capture from a Bambu printer)

1. Payloads the **printer** sends for `0x03`/`0x04` (only BMCU replies
   are known in detail), and how a move length is given.
2. Poll interval and reply deadline; turnaround time after DE drops.
3. 4-pin connector pinout (24 V, GND, A, B order) and A/B polarity.
4. Whether a BMCU needs the long `0x021A` online exchange before it
   answers short packets, and how AMS numbers are assigned on a shared bus.

Sources: [Bambu-Research-Group/Bambu-Bus](https://github.com/Bambu-Research-Group/Bambu-Bus)
(protocol notes), BMCU370t / BMCU370x firmware (behavior read for facts;
no code taken; BMCU370x carries a no-commercial-use note).

## BMCU-Klipper firmware (UNIT_BMCU_KLIPPER)

For BMCUs reflashed with BMCU-Klipper (GPL-3.0; flash with
[BMCU-Flasher](https://github.com/jarczakpawel/BMCU-Flasher), not while
connected to a printer). Host protocol: COBS-framed binary with CRC32,
115200 baud, message ids such as `GET_STATUS`, `SET_MOTION`,
`FEED_DISTANCE`. One serial link per BMCU, so each needs a UART (or one
UART switched by transceiver EN, as for IFS units, if it runs over RS-485).
A clean client of the documented messages, no code copied. After the
Bambu bus driver.
