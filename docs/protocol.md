# lanetag-hub wire protocol

lanetag-hub speaks the Flashforge IFS protocol on both sides: to the host
it is one IFS with `4 × n` channels, to each unit it is the host. The IFS
command set itself (F10-F112, replies, `FFS_state` values) is described in
Kiln OS [`docs/ifs-protocol.md`](https://github.com/djvalic/kiln-os/blob/main/docs/ifs-protocol.md);
this file covers only what the multiplexer changes.

It follows the same conventions as the IFS Jacker (channel numbering,
`channel_count` in F13, 44-per-unit state shift), so Klipper code that
handles one handles the other. Written from observed behavior only.

## Link

- 115200 baud, 8N1, ASCII, both sides.
- A host command ends at `\n` or after a 3 ms pause (the IFS itself
  frames by idle line). Replies to the host end with `\r\n`.
- Each unit gets the command with `\r\n`. Its reply is the bytes until
  3 ms of silence; a unit that sends nothing within 80 ms is absent.

## Channels

Channel `c` (1-based, 1 … `4 × units`) is unit `(c − 1) / 4` (0-based),
local channel `(c − 1) % 4 + 1`.

## Commands

| Host sends | lanetag-hub does | Host gets |
|---|---|---|
| any F command with `C<c>` | sends it to the unit of `c` with `C` set to the local channel; that unit becomes the **active unit** | the unit's reply, `channel <local>` / `chan <local>` made global |
| `C<c>` beyond the channel count | sends it unchanged to the active unit | that unit's own refusal |
| `C<c>` on a unit that does not answer | — | `F<n> ok. FFS channel not exist.` (F23/F24: `F<n> ok. no chan.`) |
| `F13` | asks every unit | merged status (below) |
| `F22` | asks every unit | `F22 ok. ffs_channels_insert: <merged mask>` |
| `F15`, `F42`, `F43`, `F112` | sends to **every** unit (stop, reset, current) | the active unit's reply |
| `F37` (bootloader entry) | nothing | no reply |
| any other F command (no `C`) | sends it to the active unit | its reply, unchanged |
| `Z1` | — | `Z1 ok.` |
| `Z2` | — | `Z2 ok. software: "LaneTag Hub" version: "<v>" ifs_count: <n> channel_count: <4n> units_present: <bitmask>` |
| other `Z` | — | no reply |

`Z` commands never reach a unit (a stock IFS ignores them anyway).

### Merged F13

```
F13 ok. FFS_state: <s> silk_state: <m> chan: <c> ffs_channels_insert: <m>
        stall_state: <a> jinsi_GCONF: <a> qiehuan_GCONF: <a> channel_count: <4n>
```

- `silk_state`, `ffs_channels_insert`: each unit's 4-bit mask at bits
  `4u … 4u+3`. A unit that does not answer contributes zeros.
- `chan`: the active unit's selected channel, global (0 = none).
- `FFS_state`: from a unit in fault (`0x7f`) if any; else from the active
  unit, unless it is ready (5) while another unit is busy, then from that
  one. A per-channel state (`base + 11·(ch−1)`, bases 7, 10, 11, 12, 14,
  15) is raised by `44 · unit`, so the host decodes the global channel
  with the same formula: unit 2 loading its channel 2 (21) reads 65,
  "channel 6 loading". Whole-board states (1, 3, 5, `0x7f`, `0x80`) pass
  unchanged.
- `stall_state` and the GCONF values: the active unit's.
- `channel_count`: always `4 × units configured`, also when a unit is
  missing, so slot numbers never move.

No unit answering = no reply (the host sees the IFS gone).

## Differences from the IFS Jacker

- `F15`, `F42`, `F43`, `F112` go to every unit, not only the last used
  one: a stop stops everything, and a current change reaches all motors.
- Every per-channel state is shifted, not only some.
- `Z2` names `LaneTag Hub`; no `Z3`-`Z6` peripherals (planned).
- `F37` is not forwarded: flashing a unit through lanetag-hub is not
  supported. Connect the unit straight to the printer to update it.
