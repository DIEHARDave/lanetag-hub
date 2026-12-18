# BMCU support (planned)

A BMCU is an open 4-channel filament unit (CH32V203 MCU, one DC motor and
an AS5600 Hall sensor per channel, presence switches) that normally talks
to a Bambu printer as an AMS lite. LaneTag Hub will drive BMCUs as units
next to IFS units, so channels 1-8 can be two IFS and 9-12 a BMCU, all
behind one IFS-style link.

> **Status:** stock-firmware BMCUs (`UNIT_BMCU_BAMBU`) are written and
> tested against a simulated BMCU that follows the firmware below
> (`test/native/bmcu_test.cpp`), on the XIAO SAMD21 only (the board with a
> free UART for the Bambu bus). Not yet run with a real BMCU.
> BMCU-Klipper units are not written; a build with one stops with a message.

## Build and wire (XIAO SAMD21)

Set the unit types with one build flag per unit, e.g. two IFS units and a
BMCU (channels 9-12), which is the `xiao-samd21-bmcu` environment:

```
-DUNITS=3 -DUNIT_TYPE_3=UNIT_BMCU_BAMBU
```

| BMCU bus | XIAO SAMD21 |
|---|---|
| a 3.3 V MAX3485 module per BMCU: RXD (DI) | **D10** (TX) |
| its TXD (RO) | **D9** (RX) |
| its EN (DE+RE) | the unit's EN pin (D0-D3, by the unit's position) |
| A / B | the BMCU's bus pair (pinout of its 4-pin connector: to be measured) |
| GND | hub GND and the BMCU's GND |

1,250,000 baud 8E1. The BMCU needs its own 24 V; the hub only talks to it.

## Unit types

`UNIT_TYPE_1` to `UNIT_TYPE_4` (build flags, `src/board.h`), one per unit in channel order:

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

### What a stock BMCU needs from its "printer" (hub as bus master)

Read from the BMCU-C 370 firmware (krrr/BMCU370, GPL-2.0, read for facts,
no code taken). The hub stands in for the Bambu printer; the BMCU keeps its
stock firmware ("emulation mode": nothing to flash, it still works with a
Bambu printer afterwards).

- **Packets from the printer:** short ones have `0xC5` as byte 1 and the
  type in byte 4; long ones have `0x05` as byte 1. Replies are short packets
  with byte 1 `0xC0 | (seq << 3)`, seq 0-7 counting up per reply.
- **Role first.** A BMCU starts with no role and ignores motion requests
  until a long packet addressed to it arrives: target `0x0700` makes it an
  AMS, `0x1200` an AMS lite. The hub uses AMS lite and opens with a long
  `0x0103` (version) request to `0x1200`.
- **Heartbeat.** Short type `0x20`, no reply. Without one for 1 s the BMCU
  counts as offline (red light). The hub sends it every ~300 ms.
- **Unit letter.** This firmware always answers as AMS **A** (`AMS_num` 0;
  byte 5 of a motion request must be 0, or it stays silent). Two stock
  BMCUs can't share a bus, so each gets its own transceiver enable line,
  as IFS units do, and only one is switched in at a time.
- **Motion request** (short type `0x04`): byte 5 AMS number, byte 6 status
  flags, byte 7 motion flags, byte 9 channel (0-3, or `0xFF` for none). AMS
  lite meanings:

  | Flags (6, 7) | Channel | BMCU |
  |---|---|---|
  | `03 BF` | c | **feed**: channel c becomes the current one, its motor runs forward until told otherwise |
  | `03 3F` | c | **pull back**: the motor runs backwards (until told otherwise, or the strand leaves the BMCU) |
  | `07 00` | c | in use: slow feed for 1.5 s, then hold with pressure control while the printer pulls |
  | `01 xx` | `0xFF` | **stop**: every channel idle (not while "in use") |

  Only the current channel moves; the others idle.
- **Motion reply:** byte 9 channels with filament (bit c), byte 12 the
  channel asked about, then from byte 17: AMS number, 0, use flag, channel,
  **distance** (float32, meters, negated in the AMS lite role), pressure
  (uint16). The distance comes from each channel's AS5600 wheel: the hub
  measures lengths with it.
- **Speed is fixed** by the BMCU (no speed field); `S` of `F10`/`F11` is
  ignored.
- Bus: 1,250,000 baud 8E1, RS-485 half duplex (the firmware's UART).

### IFS commands on a BMCU (driver design)

| IFS command | BMCU |
|---|---|
| `F13` status | from the hub's own state per channel (feeding, pulling, idle) and the reply's filament bits → `silk_state`; `FFS_state` uses the IFS per-channel load/unload codes |
| `F24 C` select | remembered (each channel has its own motor) |
| `F10 C L S` load | `03 BF` on c, then poll; `stop` once the distance moved L mm (or on `F112`) |
| `F11 C L S` unload | `03 3F` on c, then `stop` after L mm |
| `F39 C` release | `stop` |
| `F112` stop | `stop` |
| `F22` / `F23` | filament bits from the reply |
| `F21` | per-channel distance counters, else zeros |
| `F15`, `F42`, `F43`, F4x/F5x/F6x driver registers | `ok` with neutral values (DC motors, no TMC) |

Polling: while a move runs the hub sends a motion request every ~50 ms
(distance check), otherwise one every ~300 ms with the heartbeat.

### Open questions (need the BMCU on the bench)

1. Which firmware the BMCU runs: the facts above are from krrr/BMCU370;
   other builds (BMCU370x, vendor builds) may differ, e.g. a settable AMS
   number. The version reply (`0x0103`) should say.
2. Reply deadline and turnaround time after the hub drops DE; how far the
   motor runs on after `stop` (so loads can stop early by that much).
3. 4-pin connector pinout (24 V, GND, A, B order) and A/B polarity.
4. Whether the distance counter resets per move or only on a channel
   change (the hub works with differences either way).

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
