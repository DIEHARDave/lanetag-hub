# Klipper setup

LaneTag Hub on a Klipper printer that has no Flashforge firmware: Klipper
talks to the hub's USB port with the IFS module from
[Kiln OS](https://github.com/djvalic/kiln-os) (`ifs.py`), and
[AFC](https://github.com/AFCProject/AFC-Klipper-Add-On)'s IFS unit can sit
on top of it.

> **Status:** in simulation, mainline Klipper with this `ifs.py`, the hub
> simulator and two simulated IFS units (`test/klipper/test_hub_klipper.py`,
> 13 checks). On a printer, status only so far: a FLSun T1 (upstream
> Klipper, Python 3.13) with the hub on USB and two real IFS units, with
> AFC on top: 8 lanes, PREP and HelixScreen's lane view right. No filament
> moved: that T1 has no path from the IFS units.

On Kiln OS this folder is not needed: Kiln ships `ifs.py` (a Kiln build
with more-than-4-channel support is needed for 8-16 channels).

## Install

```sh
cd ~ && git clone https://github.com/DIEHARDave/lanetag-hub
~/lanetag-hub/klipper/install.sh            # or: install.sh /path/to/klipper
```

## printer.cfg

```ini
[ifs]
serial: /dev/serial/by-id/usb-...       # the hub's USB port
channels: auto                          # from the hub: 4 x units
head_sensor: filament_switch_sensor toolhead   # your toolhead sensor
# The machine's own moves around a change (examples; see ifs.py for all
# options and the parameters each template gets):
cut_gcode:
  # move to the cutter and cut, e.g. CUT_FILAMENT
purge_gcode:
  M83
  G1 E{params.FLUSH} F{params.FLUSH_SPEED}

[save_variables]
filename: ~/printer_data/config/variables.cfg
```

`T0`-`T3` are macros (Kiln defines them in its `ifs.cfg`); the module
registers `T4` and up itself:

```ini
[gcode_macro T0]
gcode: IFS_SWAP CHANNEL={printer.ifs.tool_map["0"]}
# ... T1, T2, T3 the same way
```

Check it: `IFS_STATUS`, then `T0`.

**Toolhead sensor:** set `head_sensor` to your toolhead (or runout) filament
sensor by its full name, e.g. `head_sensor: filament_switch_sensor
toolhead`. Loads stop when it sees filament, unloads end when it clears, and
`IFS_TUNE` needs it. Without it a load runs the full `load_length`. (On the
AD5X it is the analog sensor's `query_adc` name instead.) The sensor must sit
after the point where the lanes merge.

## Calibration

**Merge point near the toolhead** (a 4-to-1 or 8-to-1 just above the
extruder, as on the AD5X): the tuning commands measure everything.
`IFS_TUNE_LOAD` measures each slot's distance to `head_sensor`, and
`IFS_TUNE TUBE=1` (two slots with filament) finds the shortest pull-back
that lets another lane past the merge.

**Merge point far from the toolhead** (a splitter or union somewhere along
a long tube): measure the path once with a tape and enter it. The tube test
only shortens the pull-back from its current value, it never finds a
longer one, and with no sensor at the splitter an automatic search would
take a full reload per try.

```ini
[ifs]
# after the head sensor clears, pull the strand back past the splitter:
# switch-to-splitter distance plus a margin (default 70)
retract_length: 1700
# the IFS feeds/pulls at most this far (default 1000): longer than the
# longest lane path from the IFS to the head sensor
load_length: 2000
eject_length: 2000
# a pull-back of 1.7 m at 1200 mm/min takes ~85 s (default 60 s)
unload_timeout: 180
```

Then run `IFS_TUNE_LOAD`: each slot's load distance is measured from where
that pull-back parks it. The pull-back is one value for every lane; with
lanes merging at different points, enter the longest. Every swap moves the
strand that far both ways, so a splitter near the toolhead makes swaps much
faster.

## With AFC

AFC has no IFS unit of its own yet, so this folder brings one:
`AFC_IFS.py`, the same file as in
[zmod_afc_full](https://github.com/DIEHARDave/zmod_afc_full) and
[KILN_AFC](https://github.com/DIEHARDave/afc-kiln). `install.sh` links it
when AFC is installed (run it again after installing AFC), and leaves an
`AFC_IFS.py` alone that it did not put there.

HelixScreen shows more than 4 IFS lanes only through AFC: without AFC it
reads `[ifs]` as a single 4-slot IFS.

A whole unit, as on the T1 (in its own file under `AFC/`, so it sorts
after `AFC.cfg`):

```ini
[AFC]
load_to_hub: False              # the IFS keeps its own filament ready
enable_multiple_mapping: True   # AFC_IFS follows the tool map

[AFC_hub IFS]
switch_pin: virtual
afc_bowden_length: 1000

[AFC_IFS IFS]
hub: IFS
extruder: extruder
firmware: kiln                  # the [ifs] module's commands
head_sensor: filament_switch_sensor filament_sensor   # your toolhead sensor

[AFC_lane lane1]
unit: IFS:1
map: T0
# ... one [AFC_lane laneN] per channel: unit IFS:N, map T(N-1)
```

`firmware: ifs` (same backend, newer name) needs the AFC_IFS version with
that option, pending upstream.

## Files and license

`ifs.py` is Kiln OS's `klipper/extras/ifs.py` from the fork
DIEHARDave/kiln-os, branch `ifs-switch-sensor`: Kiln OS v1.2.1's module
with more than four channels (`ifs-n-channels-v1.2`) and `head_sensor`
taking a Klipper filament sensor (to be offered to Kiln OS). `AFC_IFS.py` is AFC's IFS unit as in
zmod_afc_full and KILN_AFC (it follows AFC v1.3.0); keep the three copies
identical. Both are under the GNU GPLv3 (`LICENSE` in this folder). The
rest of LaneTag Hub is also GPLv3.
