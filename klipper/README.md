# Klipper setup

LaneTag Hub on a Klipper printer that has no Flashforge firmware: Klipper
talks to the hub's USB port with the IFS module from
[Kiln OS](https://github.com/djvalic/kiln-os) (`ifs.py`), and
[AFC](https://github.com/AFCProject/AFC-Klipper-Add-On)'s IFS unit can sit
on top of it.

> **Status:** tested in simulation only: mainline Klipper with this
> `ifs.py`, the hub simulator and two simulated IFS units
> (`test/klipper/test_hub_klipper.py`, 13 checks). Not yet on a printer.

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

**Known limit:** the module's `head_sensor` option reads an analog sensor
(the AD5X's, through `query_adc`), not a `filament_switch_sensor`. Without
it a load runs the full `load_length` instead of stopping when filament
reaches the toolhead. Supporting switch sensors needs a change in `ifs.py`
(to be offered to Kiln OS).

## With AFC

```ini
[AFC_IFS IFS]
hub: IFS
extruder: extruder
firmware: ifs                  # or auto: picks it when [ifs] exists
head_sensor: filament_switch_sensor toolhead
```

plus one `[AFC_lane laneN]` per channel with `unit: IFS:N`. `firmware: ifs`
needs the AFC_IFS version with that option (pending upstream); `firmware:
kiln` is the same backend under its older name.

## Files and license

`ifs.py` is Kiln OS's `klipper/extras/ifs.py`, branch `ifs-n-channels`
(commit 224e8d1), unchanged, under the GNU GPLv3 (`LICENSE` in this
folder). The rest of LaneTag Hub is also GPLv3.
