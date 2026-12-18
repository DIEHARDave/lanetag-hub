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
| `F13` | nothing: answered from background readings (below) | merged status (below) |
| `F22` | asks every unit | `F22 ok. ffs_channels_insert: <merged mask>` |
| `F15`, `F18`, `F42`, `F43`, `F112` | sends to **every** unit (stop, unlock every lane, reset, current) | the active unit's reply |
| `F37` (bootloader entry) | nothing | no reply |
| any other F command (no `C`) | sends it to the active unit | its reply, unchanged |
| `Z1` | — | `Z1 ok.` |
| `Z2` | — | `Z2 ok. software: "LaneTag Hub" version: "<v>" ifs_count: <n> channel_count: <4n> units_present: <count> units_mask: <bitmask>` (bit u = unit u answered its last command) |
| `Z90` | — | board diagnostics: `Z90 ok. uart_rx_bytes: <n> lines: <n> replies: <n> no_reply: <n> last: <hex>`, the UART/RS-485 printer link's counters and last bytes received |
| `Z91` | — | board diagnostics: the UART link's last 16 exchanges, `[+<ms since previous> <command> <ms until the reply was out> <reply length>]` |
| `Z92` | — | board diagnostics: each BMCU unit, `[unit <n>: online <0/1> role <0/1> version <a.b.c.d> <name> filament 0x<bits> use <flag> distance_mm <n> state <FFS_state>]`, then `bus: sent <n> rx_bytes <n> replies <n> last: <hex>` |
| `Z93` | — | board diagnostics: the last BMCU reply's raw bytes in hex |
| `Z95` | — | board diagnostics: each CFS unit, `[unit <n>: online <0/1> addr <a> uid <hex> slots 0x<bits> merge 0x<bits> buffer <b> wheel_mm <n> temp <t> humidity <h> box_status 0x<s>]`, then the CFS link's counters (docs/cfs.md) |
| `Z94` | `<unit> S <type> <hex..>` or `<unit> L <target> <cmd> <hex..>` | bench tool: sends one Bambu bus packet (short, or long from `0x0300`) to the BMCU at unit position `<unit>`, CRCs filled in; answers `Z94 ok. reply: <hex>` or `no reply; raw: <hex>`. It can start motors: see docs/bmcu.md for the requests |
| other `Z` | — | no reply (`Z3`-`Z6` are kept free for IFS Jacker style peripherals) |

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

### Reply timing and background status

A host may read a reply only until the line goes quiet: Zmod's `zmod_ifs`
waits up to 200 ms for the first byte, then stops 40 ms after the last
one. A reply that comes later is taken as the answer to its *next*
command. A real IFS answers fast enough that such a slip mends itself on
the next exchange; a slow reply does not, and every reply after it is one
behind (seen on an AD5X: `F24` got the previous `F13`'s reply and the
load failed).

So `F13` is mostly not relayed while the host waits. While both host
links are idle the board asks each unit for `F13` in turn: answering units
every 250 ms, missing ones every 3 s (each costs a full reply timeout).
`F13` is then built from those readings at once (about 1 ms); readings
older than 2 s are not used, and without any the units are asked directly.

One exception: the first `F13` after any other command asks the answering
units themselves (a missing unit keeps its pace). A host waits for
"ready" right after a move command (Klipper's `ifs.py`: `F11`, then `F13`
until ready), and a reading from before the command would still say
ready: the host's next move would cut the first one short. A unit answers
that `F13` in a few tens of ms, inside Zmod's 200 ms wait for a first
byte. Other commands
go to the unit while the host waits; a unit answers them within a few ms.

## Differences from the IFS Jacker

- `F15`, `F18`, `F42`, `F43`, `F112` go to every unit, not only the last used
  one: a stop stops everything, an unlock frees every lane, and a current
  change reaches all motors.
- Every per-channel state is shifted, not only some.
- `Z2` names `LaneTag Hub`; no `Z3`-`Z6` peripherals (planned).
- `F37` is not forwarded: flashing a unit through lanetag-hub is not
  supported. Connect the unit straight to the printer to update it.
