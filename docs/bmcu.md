# BMCU support

A BMCU is an open 4-channel filament unit (CH32V203 MCU, one DC motor and
an AS5600 Hall sensor per channel, presence switches) that normally talks
to a Bambu printer as an AMS. LaneTag Hub drives BMCUs as units next to IFS
units, so channels 1-4 can be an IFS and 5-8 a BMCU, all behind one
IFS-style link. The BMCU keeps its own firmware: nothing is flashed, and it
still works with a Bambu printer afterwards.

> **Status:** BMCUs on Bambu bus firmware (`UNIT_BMCU_BAMBU`) run on the
> XIAO SAMD21. Bench-tested 2026-12-17 with a **BMCU370C** on
> jarczakpawel's firmware **V10.5** (`AMS08`, version `10.50.0.0`): online,
> filament bits, feed, pull-back to a set length, confirmed stops. Not yet
> run behind a printer. BMCU-Klipper units are not written; a build with
> one stops with a message.

## Build and wire (XIAO SAMD21)

A BMCU takes any unit position, like an IFS: one MAX3485 module per unit,
all modules on the same two UART lines, each with its own EN pin. The hub
switches the UART to the BMCU's framing for each exchange with it.

Set the unit types with one build flag per unit. The `xiao-samd21-bmcu`
environment is one IFS and a BMCU as unit 2 (channels 5-8):

```
-DUNITS=2 -DUNIT_TYPE_2=UNIT_BMCU_BAMBU
```

| BMCU's MAX3485 module | XIAO SAMD21 |
|---|---|
| RXD (DI) | **D6** (TX), shared with the IFS modules |
| TXD (RO) | **D7** (RX), shared |
| EN (DE+RE) | the unit's EN pin (D0-D3 by position: unit 2 = D1) |
| A / B | the BMCU's bus pair |
| GND | hub GND, tied to the BMCU's GND (the 24 V supply's minus) |

**Never hot-plug the BMCU.** Power off the hub and the BMCU before you plug
or unplug its bus cable: a live plug can break the transceivers on both
ends (see [wiring.md](wiring.md#never-hot-plug-a-unit)).

**Tie the grounds.** With the hub on USB power and the BMCU on its own
24 V, nothing else ties the two grounds, and RS-485 needs them within a
few volts of each other. IFS units at 115200 baud can work without it by
luck; the BMCU at 1.25 Mbaud did not.

The BMCU needs its own 24 V; the hub only talks to it. Leave the BMCU's
USB port unplugged: its USB adapter takes over the bus UART when its DTR is
set.

## Unit types

`UNIT_TYPE_1` to `UNIT_TYPE_4` (build flags, `src/board.h`), one per unit in channel order:

| Type | Unit | Link |
|---|---|---|
| `UNIT_IFS` | Flashforge IFS | unit bus, 115200 8N1 ASCII |
| `UNIT_BMCU_BAMBU` | BMCU on Bambu bus firmware | unit bus, 1,250,000 8E1 binary |
| `UNIT_BMCU_KLIPPER` | BMCU on [BMCU-Klipper](https://github.com/jarczakpawel/BMCU-Klipper) firmware | TTL UART / CH340, 115200, COBS + CRC32 (later) |

Each non-IFS unit gets a driver (`UnitDriver` in `src/units.h`) that
answers the IFS commands the core sends, so the core and the host's IFS
driver stay unchanged.

## Bambu bus (UNIT_BMCU_BAMBU)

The hub is the bus master (the printer's role); BMCUs only reply. Every
BMCU answers as AMS **A** (AMS number 0), so two can't share one RS-485
pair: each has its own transceiver and EN pin, and only one is switched in
at a time (the same scheme as the IFS units).

Framing (`src/bambu_bus.h`): start byte `0x3D`; short packets (byte 1 ≥
`0x80`) with a type byte, long packets with 16-bit little-endian
sequence, length, target, source and command id. Length counts the whole
packet. CRC8 (poly `0x39`, init `0x66`) over the header bytes before it;
CRC16 (poly `0x1021`, init `0x913D`, not reflected) over everything
before it, low byte first. Packets from the printer: short ones flagged
`0xC5`, long ones `0x05`. Replies: short, byte 1 `0xC0 | (seq << 3)`.

### What the hub sends (bench-confirmed on the BMCU370C)

- **Role:** a long `0x0103` (version) request to target **`0x0700`**
  makes the BMCU an **AMS**; it answers with its version and name
  (`AMS08`). The AMS lite target `0x1200` leaves this firmware without a
  role: it answers status requests but ignores every motion request, stop
  included. A status reply confirms the role (the version reply is kept
  when it comes).
- **Heartbeat:** short type `0x20`, no reply, every ~300 ms. Without one
  for 1 s the BMCU counts as offline (red light).
- **Motion requests**, short type `0x04`, bytes 5-9: AMS number, status,
  motion, 0, channel:

  | Status, motion | Channel | BMCU |
  |---|---|---|
  | `00 00` | c | status only (no change) |
  | `03 00` | c | **feed**: the motor runs forward until stopped |
  | `07 7F` | c | **in use** (no motion from idle) |
  | `09 3F` | c | **pre-pull**: ready to pull back (a ~1.5 mm retract) |
  | `00 00` | `FF` | **stop**: every channel idle (not a channel in use); also ends a pull-back |

  `01 00 FF` (the AMS lite stop) does **not** stop this firmware's motors.
- **Pull-back:** after in use and pre-pull, a short type **`0x03`**
  request, bytes AMS number, `03`, `FF`, `00`, `00` (this type puts the
  channel before the motion byte). The BMCU pulls back by its own length
  (`AMS_RETRACT_LEN`, a firmware build option from 95 to 500 mm; 95 mm on
  the bench unit) unless stopped sooner, so the hub repeats the cycle for
  longer unloads (610 mm = 7 cycles, ~0.4 s pause each). `03 00 FF` in type
  `0x04` is never answered. The three requests go a poll apart: the BMCU
  drops a request that arrives while it is still sending a reply.
- **Status reply** (type `0x04`, 60 bytes): byte 9 channels with filament
  (bit c); from byte 17 the distance block: AMS number, 0, **use flag**
  (0 idle, 2 feeding or pulling back, 4 in use), the **channel** the
  distance belongs to (`0xFF` when idle), **distance** (float32, meters,
  counting up while feeding), pressure. Byte 12 echoes the request's
  channel; use byte 20, not 12, for whose distance it is.
- **Busy gaps:** the BMCU skips replies around the end of a pull-back. The
  hub calls a BMCU offline after 1 s without a reply, and fails a move
  after 1.5 s.
- **Speed is fixed** by the BMCU; `S` of `F10`/`F11` is ignored.

### IFS commands on a BMCU (driver)

| IFS command | BMCU |
|---|---|
| `F13` status | the hub's own state per channel (feeding, pulling, idle) and the reply's filament bits → `silk_state`; `FFS_state` uses the IFS per-channel load/unload codes |
| `F24 C` select | remembered (each channel has its own motor) |
| `F10 C L` load | feed on c, poll every ~50 ms, stop once the distance moved L mm; a feed that stops short on pressure (no progress for 1.5 s) has met something: it ends ready and the channel goes into the load assist |
| `F11 C L` unload | in use, pre-pull, pull (a poll apart), repeated until L mm, then stop; ends early if a cycle moves under 10 mm (strand out of the BMCU) |
| `F39 C` release | the channel whose feed met something: print assist; else stop |
| `F18` release all | the same, for the held channel |
| `F112` stop | stop; an assisting channel goes to "stop in use" (holds) |
| `F22` / `F23` | filament bits from the reply |
| `F21` | mm moved per channel |
| `F15`, `F42`, `F43`, F4x/F5x/F6x driver registers | `ok` with neutral values (DC motors, no TMC) |

Safety: a stop counts only when the reply's use flag is idle; otherwise the
hub asks for the role again and stops once more, else the channel faults.
A motor running that the hub did not start is stopped at the next status
poll. A pull with no distance progress for 3 s is a stall (fault). A feed
with no progress has met something (see the modes below), not a stall.

Bench diagnostics over USB: `Z92` (state, use flag, bus counters), `Z93`
(the last raw reply), `Z94` (send one raw packet; see `docs/protocol.md`).

### How a BMCU channel moves (firmware modes)

Read from jarczakpawel's V10.5 source and seen on the T1 (2026-12-18). The
BMCU drives each channel from the outlet's pressure sensor (a slider, 0-100 %;
high = the strand pushed against something, low = pulled):

| Request | Firmware mode | What the motor does | Light |
|---|---|---|---|
| `03 00 c` | send_out | feeds at 60 mm/s until the pressure reaches 75-88 % (build), then holds that pressure; cuts out at 90-97 %; at most 10 m | green |
| `09 7F c` | before use | holds the strand pressed in (75-95 %) and pushes as the extruder pulls: **the load** | yellow |
| `07 7F c` | in use | keeps the pressure neutral (52-54 %), feeding when pulled, backing off when pushed: **printing**. A pull that drops the pressure under 40 % latches a jam (motor off, red) until the next feed | blue |
| `07 00 c` | stop in use | motor off | red |
| `09 3F c`, then type-03 pull | before pull-back, pull back | pull back the firmware's own length (95-500 mm, a build option) | purple |
| `00 00 FF` | idle | ignored while a channel is before/in/stop in use | |

The gearbox does not back-drive: a channel that is not assisting locks the
strand, and an extruder can't pull it. So the order matters, as on a Bambu
printer:

1. **Feed** until the strand meets the extruder's gears (pressure stop).
2. **Before use** while the extruder pulls the strand in (on the T1 the
   switch sits past the gears).
3. **In use** once loaded, while printing. Never during the load: from
   "before use" it relaxes the pressure and backed the strand ~3 mm off the
   gears on the T1, before they had bitten; the load then failed.
4. **Pull back** to unload (from in use, through use and pre-pull).

"In use" straight from a feed takes the firmware 15 s; "before use" first
avoids that. Both assists feed with nothing holding the strand, so the hub
only assists a channel whose feed stopped against something.

### Bench results (BMCU370C, V10.5)

- Online, role, version and filament bits right after wiring the grounds.
- `F11 C5 L50`: pulled 51 mm, stopped, ready, `F21` counted 51.
- `F11 C5 L300`: four cycles, 301 mm in 10 s, ready.
- During the protocol hunt a feed ran on for 1.4 m because the stop did not
  take (wrong role, wrong stop packet). Both are fixed and the stop is
  now confirmed from the reply.

### Open questions

1. A full load and unload on the T1 with the load assist (the first try
   used "in use" on arrival and failed, see above). How far the motor runs
   on after a stop.
2. Other firmware builds (krrr/BMCU370 stock, BMCU370x): krrr's firmware
   reads as taking the same AMS role requests; not tested.
3. Behind a printer: the host's IFS driver loading through a BMCU channel.

Sources: [Bambu-Research-Group/Bambu-Bus](https://github.com/Bambu-Research-Group/Bambu-Bus)
(protocol notes); krrr/BMCU370 and
[jarczakpawel/BMCU-C-PJARCZAK](https://github.com/jarczakpawel/BMCU-C-PJARCZAK)
firmware (behavior read for facts, no code taken); the bench.

## BMCU-Klipper firmware (UNIT_BMCU_KLIPPER)

For BMCUs reflashed with BMCU-Klipper (GPL-3.0; flash with
[BMCU-Flasher](https://github.com/jarczakpawel/BMCU-Flasher), not while
connected to a printer). Host protocol: COBS-framed binary with CRC32,
115200 baud, message ids such as `GET_STATUS`, `SET_MOTION`,
`FEED_DISTANCE`. One serial link per BMCU, so each needs a UART (or one
UART switched by transceiver EN, as for IFS units, if it runs over RS-485).
A clean client of the documented messages, no code copied. After the
Bambu bus driver.
