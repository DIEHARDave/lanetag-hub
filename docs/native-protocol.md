# Native hub protocol and the Klipper unit (design)

> **Status: stage 1 built** (`src/native.*`, `test/native/native_test.cpp`,
> on the hub 2026-12-17): framing with seq and CRC, `HELLO` (watchdog,
> push/poll events), `INFO`, `STATUS`, `SUB`, `EVENTS`, `PING`, `BYE`,
> `MOVE` (lane, d; `v` accepted, speed fixed), `STOP`, `SELECT`, `RESET`,
> `RELEASE` (IFS: `F39` then `F18` to the unit; BMCU: a stop);
> events `@MOVE`, `@LANE`, `@FAULT`, `@LOST`. Moves go to IFS and BMCU units
> as `F10`/`F11`; a move ends when the unit's status leaves feed/pull, on a
> unit fault, a stop or its timeout. Not built yet (answer `err code=cap`):
> `until=`, `LED`, `ASSIST`, `CLAMP`, devices (`DEV`, `SET`,
> `READ`, `RULE`, `ESTOP`, `LANE`, `SAVE`). Live `pos` on `@LANE`: BMCU
> lanes only (its distance counter, for the channel it is moving or
> holding; it follows the strand while the extruder pulls it in a load
> assist), not on the change events. The Klipper side: lanetag_hub.py.

## Why a second language

The IFS command set is a narrow pipe. The hub already drives units that
can do more than it can carry, and will drive more kinds:

| Gap in IFS terms | What a unit can actually do |
|---|---|
| fixed-speed feed/pull, length only | BMCU: fixed speed; a stepper feeder: any speed and acceleration |
| `F13` polling, 4 channels per answer | events the moment a sensor changes, any lane count |
| one presence bit per channel | several sensors per lane (inlet, outlet, buffer, encoder) |
| no distance feedback beyond `F21` totals | BMCU: live distance per lane from its AS5600 wheel |
| no unit identity | IFS, BMCU, CANVAS, or a DIY feeder on the hub's own pins |
| no outputs | LEDs, relays (dryer, cutter, fan), heaters, servos |

The native protocol carries all of that, and goes one step further: the
hub can drive **motors, relays and sensors on its own pins**, so a
home-built feeder needs nothing but a hub and a config.

**IFS mode stays.** The AD5X IFS socket, Z-Mod and Kiln only know the IFS
commands. Both languages run on the same link at the same time: a line
starting with `F` or `Z` is IFS/diagnostic, a line starting with `!` is
native. An IFS-only host never sends `!`, so nothing changes for it.

## Layers

```
host (Klipper: lanetag_hub.py → AFC unit / Happy Hare / plain G-code)
   │  native protocol (this document)        IFS commands (docs/protocol.md)
   ▼                                          ▼
hub core ── lanes ── unit drivers (IFS, BMCU, CANVAS, direct)
         └─ devices ── hub pins / expanders (motors, steppers, relays, sensors, LEDs)
```

- A **lane** is one filament path: feed, pull, stop, sensors, LED. Lanes
  are numbered 1-N across all units, as channels are today.
- A **unit** is a box that owns lanes: an IFS, a BMCU, a CANVAS, or a
  **direct** unit built from the hub's own devices.
- A **device** is one piece of hardware the hub drives itself: a DC motor,
  a stepper, a relay, a sensor input, an LED strip. Direct units are made of
  devices; devices can also be used on their own (a dryer relay, a cutter
  servo).

The host can work at either level: "load lane 7 to the toolhead sensor",
or "run stepper `s2` 300 mm at 40 mm/s, stop on input `in5`".

## Framing

Text lines, so a terminal, Klipper's Python and the MCU all handle them
without a codec.

```
host → hub    !<seq> <VERB> [key=value ...][*<crc>]\n
hub → host    !<seq> ok [key=value ...][*<crc>]\n
              !<seq> err code=<name> [msg="..."][*<crc>]\n
hub → host    @<EVENT> [key=value ...][*<crc>]\n          (unsolicited)
```

- `seq` is 0-65535, chosen by the host; the reply carries it back, so
  replies can't be mixed up (the IFS link's "reply slipped one behind"
  problem cannot happen).
- Values: integers, decimals (`12.5`), words, `"quoted strings"`, lists as
  `a,b,c`. Lengths in mm, speeds in mm/s, times in ms, temperatures in °C.
- `*<crc>` is optional: CRC-8 (poly 0x07) in two hex digits over everything
  before the `*`. The hub adds it to its replies once the host sends one,
  and rejects a line whose CRC is wrong (`err code=crc`). The host should
  use it on RS-485 and may skip it on USB.
- Lines are at most 240 bytes. A reply that needs more (a full status)
  comes as several `@` events followed by the `ok`.
- Events are rate-limited per kind (default 20/s), and the host chooses
  which kinds it wants (`SUB`).

## Session

| Verb | Purpose |
|---|---|
| `HELLO proto=1` | open a native session; reply `proto=1 fw=0.2.0 board=xiao-samd21 units=2 lanes=8 devices=0 maxline=240` |
| `INFO` | per-unit `@UNIT` events, then per-lane `@LANE`, per-device `@DEV` (see Discovery) |
| `SUB events=lane,sensor,move,dev,fault` | event kinds to send; `SUB events=` stops them |
| `PING` | keepalive (see Safety); `ok t=<hub ms>` |
| `BYE` | end the session: everything the session started is stopped |

The hub answers IFS lines as before, during a native session too, so a
Klipper host can use `!` while a screen or tool still sends `F13`.

## Discovery: units, lanes, capabilities

```
@UNIT n=2 type=bmcu fw="AMS08 10.50" lanes=5-8 caps=feed,pull,stop,dist,present,use
@LANE n=5 unit=2 local=1 caps=feed,pull,stop,dist speed=fixed sensors=present
@DEV  id=s1 type=stepper steps_mm=140 vmax=120 enabled=0
@DEV  id=in3 type=input kind=switch pullup=1 value=0
@DEV  id=r1 type=relay value=0 max_on=600000
```

Capability words (a unit or lane lists those it has):

| Cap | Meaning |
|---|---|
| `feed`, `pull`, `stop` | moves |
| `speed` | `v=` honored (else `speed=fixed`) |
| `dist` | live distance feedback (encoder, AS5600) |
| `present`, `inlet`, `outlet`, `buffer` | sensors per lane |
| `clamp` | IFS-style clamp/release |
| `assist` | follow mode: push with the extruder (buffer or pressure) |
| `led` | lane LED |
| `temp`, `humidity` | readings (dryer units) |

The host builds its lanes from this; nothing about a unit type is
hard-coded on the Klipper side.

## Lane commands

| Verb | Arguments | Notes |
|---|---|---|
| `MOVE` | `lane= d= [v=] [a=] [until=<sensor>:<0/1>] [timeout=]` | `d` signed: + feed, − pull. Stops at `d`, or earlier when `until` trips (stop-on-sensor runs in the hub, not over the link). Reply at once; `@MOVE` events follow |
| `STOP` | `[lane=]` | one lane, or every lane and device motion |
| `SELECT` | `lane=` | for units with one shared motor/selector |
| `CLAMP` / `RELEASE` | `lane=` | IFS clamps; no-op `ok` where there's none |
| `ASSIST` | `lane= mode=off\|follow\|pressure [v=]` | keep pushing while the printer pulls (BMCU in use, buffer-driven feeders) |
| `LED` | `lane= color=RRGGBB [blink=ms]` | |
| `STATUS` | `[lane=]` | one `@LANE` per lane, then `ok` |
| `RESET` | `[lane=]` | clear faults (IFS: F15/F112) |

Events:

```
@MOVE lane=5 id=12 state=run pos=48.2 v=30
@MOVE lane=5 id=12 state=done pos=300.1 why=dist|sensor|stop|stall|timeout|fault
@SENSOR lane=5 name=present value=0
@LANE n=5 state=idle|feed|pull|assist|fault present=1 pos=2902 fault=none
@FAULT lane=5 code=stall msg="no progress for 3000 ms"
```

How each unit type maps a `MOVE`:

| Unit | `MOVE` |
|---|---|
| IFS | `F10`/`F11` with `L`; speed fixed; `until=` checked by polling (100-200 ms) |
| BMCU | feed / pull cycles (docs/bmcu.md); distance from its wheel; stop at `d` |
| CANVAS | TBD (needs its protocol) |
| direct | the hub runs the stepper or motor itself; `until=` checked every loop |

## Devices (direct drive)

Devices are declared by the host at session start, so the hub firmware
never hard-codes a machine:

```
!3 DEV id=s1 type=stepper step=D2 dir=D3 en=D8 steps_mm=140 vmax=120 amax=800
!4 DEV id=m1 type=dc pwm=D9 dir=D10 brake=-
!5 DEV id=in3 type=input pin=D1 pullup=1 debounce=5
!6 DEV id=r1 type=relay pin=x0.3 max_on=600000 safe=0
!7 DEV id=led type=neopixel pin=D6 count=8
!8 DEV id=t1 type=temp pin=A0 sensor=ntc100k
!9 LANE n=9 drive=s1 sensors=present:in3 led=led:0     (a direct lane)
```

- **Device types:** `stepper` (step/dir/en), `dc` (PWM + direction,
  optional brake), `servo`, `relay` / `out` (on/off), `pwm` (fan, heater),
  `input` (switch, optical), `encoder` (quadrature or AS5600 over I²C),
  `analog`, `temp` (NTC/thermocouple), `neopixel`.
- **Pins:** board names (`D2`), or expander pins (`x0.3` = I²C expander 0,
  pin 3: MCP23017 for I/O, PCA9685 for PWM/servos, TCA9548 for several
  AS5600s). A board without enough pins refuses the `DEV` line (`err
  code=pin`). The XIAO has few free pins; RP2350/ESP32-S3 boards and
  expanders are the direct-drive targets.
- **Device verbs:** `SET id= value=` (outputs: 0/1, 0-1.0 duty,
  degrees), `MOVE dev= d= v= [until=]` (stepper, dc with encoder),
  `READ id=`, `STOP dev=`.
- Steps are generated in the hub with an acceleration ramp. This is not
  Klipper's step timing: it's for feeders, where a few hundred µs of jitter
  don't matter. Klipper keeps the extruder.
- **Persistence:** none by default. The host sends the `DEV`/`LANE` lines
  every session (as Klipper sends its MCU config), so `printer.cfg` stays
  the one source. `SAVE` may store them later for hubs that run without a
  host.

## Safety

Driving motors, relays and heaters from a serial link needs the hub to
fail safe without the host:

- **Watchdog.** In a native session the host sends anything (`PING` if
  idle) at least every `wd` ms (default 1000, set in `HELLO wd=`). If the
  hub hears nothing for that long it stops every motion, sets every output
  to its `safe=` value (default off) and sends `@FAULT code=watchdog`.
  The IFS link keeps its own behavior.
- **Per-output limits.** `max_on=` ms for relays and heaters (auto-off),
  `max_duty=` for PWM, `vmax`/`amax` for motors, `timeout=` on every move
  (default from the lane's length × 2 at its speed).
- **Interlocks.** `RULE` lines such as `!10 RULE r1 requires t1<70` (dryer
  relay only below 70 °C) or `!11 RULE s1 stop_if in4=1` (jam switch). The
  hub checks them every loop.
- **Emergency stop.** `!x ESTOP` (or a dedicated input) stops everything
  and latches until `RESET all=1`. The Klipper module sends it on
  `klippy:shutdown`.
- **Stops are confirmed.** A unit driver reports a stop done only when the
  unit says it stopped (the BMCU lesson: a stop that silently did not take
  ran 1.4 m of filament out).
- **Boot state.** Outputs come up at `safe` before the session; nothing
  moves until the host asks.

## Errors

`err code=` words: `syntax`, `crc`, `unknown_verb`, `bad_arg`,
`no_lane`, `no_dev`, `busy` (lane already moving), `empty` (no filament
in the lane), `cap` (the lane can't
do it), `pin`, `unit_offline`, `interlock`, `estop`, `watchdog`.
Faults (`@FAULT`): `stall`, `timeout`, `sensor` (an `until` sensor never
tripped), `unit_offline`, `jam` (a jam rule), `watchdog`, `overtemp`.

## Klipper side (lanetag-hub-klipper)

One extra, `lanetag_hub.py`, owns the serial port (reactor-driven, like
Klipper's own serial handling), runs `HELLO`/`INFO`, sends the `DEV`/`LANE`
config from `printer.cfg`, keeps the watchdog fed and turns events into
Klipper state.

```ini
[lanetag_hub]
serial: /dev/serial/by-id/usb-Seeed_...-if00
watchdog_ms: 1000

[lanetag_hub_device s1]        # only for direct units
type: stepper
step_pin: D2
dir_pin: D3
enable_pin: D8
steps_per_mm: 140

[lanetag_hub_lane 9]           # a direct lane built from devices
drive: s1
present_sensor: in3
```

What it gives the rest of Klipper:

- **Sensors as Klipper objects:** each hub sensor shows up as a
  `filament_switch_sensor`-compatible object, so AFC, Happy Hare,
  runout macros and screens see them like local pins.
- **Outputs as Klipper objects:** relays and PWM devices behave like
  `output_pin` (`SET_PIN`) so existing macros work.
- **G-code commands for any setup:** `HUB_MOVE LANE= D= V= [UNTIL=]`,
  `HUB_STOP`, `HUB_STATUS`, `HUB_SET ID= VALUE=`, `HUB_LED`, `HUB_RESET`.
- **Status:** `printer.lanetag_hub` with per-lane state, position, sensors
  and faults for Moonraker, Mainsail/Fluidd and HelixScreen.

### AFC unit

`AFC_LaneTagHub.py`: an AFC unit type next to Box Turtle and IFS. Today's
`AFC_IFS.py` already splits printer-specific work into backends
(`IFSBackend`: `status`, `load`, `eject`, `fold_unload`,
`follow_runout`...); the hub unit follows the same shape with a backend
that talks native.

- Lanes come from `INFO`, with their capabilities. A lane with `dist`
  reports position to AFC; one with `speed` takes AFC's speeds; one with
  `assist` gets AFC's buffer-driven assist.
- Load: `MOVE lane d=<bowden> until=<toolhead sensor>:1` when the toolhead
  sensor is wired to the hub, otherwise AFC watches its own sensor and
  sends `STOP`.
- Unload: `MOVE lane d=-<length> until=<lane sensor>:0`, so a far
  splitter (the T1's 1.6 m) is one command, not a retract_length guess.
- AFC's lane LEDs map to `LED`.
- Falls back to the IFS commands when `HELLO` fails (older hub firmware).

### Happy Hare (later)

Happy Hare's MMU model (gate, selector, gear) maps to lanes with
`SELECT` and `MOVE`; a direct unit can be a Happy Hare gear stepper. A
separate adapter, after the AFC unit works.

## What changes in the firmware

- `UnitDriver` grows a native interface (`move(lane, d, v, until)`,
  `stop`, `caps()`, events); the IFS command handling becomes one client
  of it instead of the only one.
- New `DirectUnit` + device layer (pins, expanders, stepper ramp,
  watchdog, rules).
- `Mux` keeps the IFS view (F13 merge, channel numbering) on top of the
  same lanes.
- Board RAM: the XIAO SAMD21 (32 KB) fits the protocol and IFS/BMCU
  units; direct drive with several steppers targets RP2350 / ESP32-S3.

## Order of work

1. Framing, `HELLO`/`INFO`/`STATUS`/`STOP`/`PING`, the watchdog; IFS and
   BMCU lanes exposed natively (`MOVE` without `until`).
2. `lanetag_hub.py` with G-code commands and sensors as Klipper objects.
3. `until=` sensors, events, `@MOVE` progress.
4. `AFC_LaneTagHub.py`.
5. Devices and direct units (stepper first, then dc, relay, inputs,
   neopixel), rules, expanders.
6. CANVAS unit driver (needs its protocol), Happy Hare adapter, `SAVE`.

## Open questions

1. Event transport on RS-485: the hub can't send unsolicited `@` lines on
   a half-duplex bus while the host may talk. Options: events only on USB;
   on RS-485 the host polls `!n EVENTS` and gets the queued ones.
2. Whether `MOVE until=` with a sensor on the printer's MCU (not the hub)
   is good enough via AFC's own stop, or the toolhead sensor should be
   wired to the hub for fast stops.
3. Step generation limits per board (how many steppers at what speed).
4. CANVAS: protocol, power, lane count.
