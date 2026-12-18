# Creality CFS support

A CFS (Creality Color Filament System) box is a closed 4-slot unit: it
moves filament itself, has a measuring wheel, a buffer, a merge inside the
box, RFID, temperature and humidity, and reports it all over RS-485.
LaneTag Hub drives it as a unit next to IFS units and BMCUs.

> **Status: link and state built, moves not.** `UNIT_CFS` addresses the
> box, keeps it online and reads its state (`src/cfs.*`,
> `test/native/cfs_test.cpp`, 23 checks against a simulated box). The IFS
> view answers `F13` from the box's slots and refuses moves; the native
> protocol lists the CFS lanes (`caps=present,dist,buffer`) and refuses
> `MOVE` with `err code=cap`. **Never run against a real box.** XIAO
> SAMD21 only (the board that switches the unit UART per exchange).

## Build and wire

A CFS box is wired like any unit: a 3.3 V MAX3485 module on the shared
unit lines (XIAO SAMD21: D6/D7) with its own EN pin, A/B to the box's bus
pair, GND tied. One box per hub position; the box gets address 1 on its
own transceiver. Build flag, e.g. one IFS and a CFS:

```
-DUNITS=2 -DUNIT_TYPE_2=UNIT_CFS
```

The box needs its own 24 V. **Its connector pinout is not checked yet**:
measure before wiring (a 24 V line on A/B destroys the transceiver).

Diagnostics over USB: `Z95` shows each CFS unit (online, address, uid,
slot bits, merge bits, buffer, wheel mm, temperature, humidity, box
status) and the link's counters.

## Protocol (as the hub uses it)

Collected from the community's reverse engineering as gathered in AFC's
`AFC_CFS.py` (GPL-3.0, facts only; its sources: tomaspakosta/k1c-cfs-klipper,
ityshchenko/klipper-cfs, gitstonelabs/creality-cfs-klipper, FrederickAlt's
K1 CFS docs, fake-name/cfs-reverse-engineering, Jacob10383/k2-plus-custom-firmware).

- **Link:** RS-485, 230400 8N1. The hub switches the shared unit UART to it
  for each CFS exchange (IFS 115200 8N1, BMCU 1.25 Mbaud 8E1).
- **Frame:** `F7 addr len status fn data.. crc8`; `len` counts status + fn
  + data + crc; CRC-8 poly 0x07, init 0, over `len`..data. Requests carry
  status `FF`, the addressing family (`A0`-`A3`) status `00`.
- **Addressing:** after power-on a box has no address and answers only the
  broadcast `A1` GET_SLAVE_INFO (to `FE`, data `FE FE`): its reply's data
  bytes 2-13 are the box's 12-byte uid. `A0` SET_SLAVE_ADDR (broadcast,
  data `addr + uid`) gives it an address; it keeps it while powered. A
  lost SET shows as the same box answering discovery again: resend.
- **Heartbeat:** `A2` ONLINE_CHECK (status `00`) every ~1.5 s, as the stock
  host sends (the box's connection light).
- **State:** `08` GET_FILAMENT_SENSOR_STATE bank `00` = slots with filament
  (bits A-D = slots 1-4), bank `01` = slot past the merge; `05` buffer (0
  middle, 1 full, 2 empty); `0E` measuring wheel (data `01`; big-endian
  float, mm); `0A` GET_BOX_STATE (reply status = latched box status, data
  temperature, humidity).
- **Not used yet:** `02` RFID, `03` remaining length, `04` box mode, `07`
  connection (merge) motor, `0D` pre-loading, `0F` tighten, `10`/`11`
  extrude/retrude process, `31` move distance, `14` version/serial.

## Why moves aren't built: two open design points

1. **A load and an unload are a dialogue with the printer's extruder.**
   AFC's CFS unit (validated on K1 hardware) loads with: connection motor
   on, tighten, `EXTRUDE_PROCESS` stages 0 and 4, stage 5 polled until the
   toolhead sensor trips, *extruder prime*, stage 6, *second prime*, stage 7,
   then print mode for the slot. Unload: cut, `RETRUDE_PROCESS` start
   *while the gears still hold the filament*, *extruder retract steps*, then
   retrude finish reels the slot back. The hub can't move the extruder, so
   the hub alone can't run either sequence; and the AFC unit's generic
   order (extruder first, then lane) is wrong for the CFS unload.

   Options: (a) native verbs for the phases (`LOAD lane phase=feed|handoff`,
   `UNLOAD lane phase=start|finish`) that every unit type implements in its
   own way (an IFS would treat the phases simply), and the AFC unit runs the
   extruder moves between them; or (b) CFS-specific steps in the AFC unit
   with a raw passthrough. (a) keeps the hub the one place that knows the
   CFS.

2. **Motor commands are answered when their motion ends** (stages 0, 4,
   6, 7, retrude finish: up to ~30 s). On the hub's shared bus, holding the
   line open that long stops every other unit. Options: send the command
   and don't wait for its answer (track the box with status polls in
   between), or give a CFS its own UART. Needs bench time with a box: does
   it answer status requests while a motor stage runs, and does an answer
   that comes while another unit's transceiver is switched in get lost
   harmlessly?

Also open: one module for a chain of up to four boxes (they share a bus
by address; the hub maps one position to one 4-lane unit today), RFID and
remaining length into the native protocol.
