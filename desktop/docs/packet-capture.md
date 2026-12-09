# Place / break / collect wire behaviour - live capture 2026-10-18

> **Superseded 2026-11-05c for *place*: the retail 5.61 capture of this server
> era (`GrowTrace captures/trace-20261030-145534`) shows a placement is THREE
> packets — the two below plus a closing standing State with val=0 and
> ix=iy=-1 (flags 0x20/0x30, mirroring the facing). The punch stays two
> packets, which is why break worked while place was ignored. See the
> 2026-11-05c block in AGENTS.md.**

Ground truth captured from the **retail Growtopia client** through GrowTrace
(transparent MITM), one session on an official world. Every hex below is a real
line from that capture. This file exists because several behaviours here are the
opposite of what the bot references model, and one wrong layout desynchronises
the whole tile stream.

Capture: `docs/captures/growtrace-2026-10-18.log` (~225 KB, 731 packet lines).
Actions performed by hand: place dirt block, punch/break, plant seed, harvest,
drop, take item, wear, unwear.

Field offsets are the 56-byte inner `GameUpdatePacket` after the 4-byte outer
message type. GrowTrace prints them as `field_1` = object_type, `field_2` =
jump_count, `field_7` = value, `field_8`/`field_9` = vectors, `field_11` = int_x,
`field_12` = int_y — identical to `src/Protocol/GameUpdatePacket.hpp`.

## 1. A tile action is two packets, and the second one carries the flags

Verified. Zephyr already sends both halves; the capture confirmed the exact
flag word, which the builder was missing one bit of.

**Place** (dirt, id 2, at tile 76,22):

```
C2S type=3 val=2 ix=76 iy=22 flags=0x10
HEX 04000000 03000000 00000000 00000000 10000000 00000000 02000000 00E01645 00803844 ... 4C000000 16000000 00000000 00
C2S type=0 val=2 ix=76 iy=22 flags=0xC20
HEX 04000000 00000000 00000000 00000000 200C0000 00000000 02000000 00E01645 00803844 ... 4C000000 16000000 00000000 00
```

**Punch** (fist, at tile 76,22):

```
C2S type=3 val=18 ix=76 iy=22 flags=0x0
C2S type=0 val=0  ix=76 iy=22 flags=0xA20
```

Facts:

- `type=3` `TILE_CHANGE_REQUEST` carries **no** PUNCH/PLACE flag; its `value` is
  the item that acts, `int_x`/`int_y` the tile, `vector_x`/`vector_y` the acting
  player in world pixels. `flags=0x10` (facing left) appears on some but not
  all — it tracks the player's facing, not the action, so it is optional.
- `type=0` `STATE` performs the action. Flags are
  `kTileChange 0x800 | kPunch 0x200 | kStanding 0x20` = **0xA20** for a punch and
  `kTileChange 0x800 | kPlace 0x400 | kStanding 0x20` = **0xC20** for a place.
- The State packet still carries `int_x`/`int_y` = the tile and `vector_x/y` =
  the player, and its `value` is **the placed item id** (2) on a place and **0**
  on a punch.
- `value == 18` on the request is the **fist's item id**, not the wrench
  (`itemType::kFist` is 0x00, so the 18 is named explicitly in
  `actionId::kFistItemId`). Every one of the 77 punches sent 18 regardless of
  the block being hit.

## 2. The server's only tile-change signal is the `type=3` echo

Packet census for the session:

| Direction | type | count | meaning |
| --- | --- | --- | --- |
| S2C | 3 | 27 | tile change echo (the real update) |
| S2C | 8 | 51 | tile apply damage |
| S2C | 12 | 11 | tile tree state |
| S2C | 14 | 66 | item change object (drops) |
| S2C | 5, 6 | **0** | never sent on this server build |
| S2C | 0 | **0** | |

So `SEND_TILE_UPDATE_DATA` (5) and `..._MULTIPLE` (6) never appear. A tile
changes only through the `type=3` echo:

```
S2C type=3 val=18 ix=79 iy=24 flags=0x10
HEX 04000000 03000000 01000000 00000000 10000000 00000000 12000000 ...
```

The echo has `net_id = 1` (the acting player's net id, not 0 as on the client's
own request) and the same `value`/tile fields. `Zephyr ::applyTileChangeEcho`
now applies a placement from it. A punch echo cannot be turned into a tile state
— the break has no distinct packet, only damage counts — so punches are not.
`kTileApplyDamage` and `kTileTreeState` both arrive with
`extraDataSize == 0`; `applyTileUpdatePayload` returns immediately on an empty
payload, which is the honest result.

Only four packet types carried extra data all session: `1` (CallFunction, 188),
`4` (map data, 2), `9` (inventory, 1), `16` (items.dat, 1).

## 3. Collect — the real client and the bot references disagree

```
C2S type=11 val=1 ix=3106 iy=0 f8=(2372.00,730.00)
HEX 04000000 0B000000 00000000 00000000 00000000 00000000 01000000 00401445 00803644 00000000 00000000 00000000 220C0000 00000000 00000000
```

Decoded: net_id 0, `value` = 1, `vector_x/y` = the dropped item's own world
pixels, **`int_x` = 3106 = the object uid**, `int_y` = 0.

Across the 18 collects the `int_x` values run 3080..3191 (the uid range) while
`value` runs a small non-monotonic sequence 1..28. So on the retail client the
uid is in **`int_x`** and `value` is something else.

Mori (`src/bot/core.rs`) and GrowNest both put the uid in **`value`** and leave
`int_x` clear, and both are working bots. `objectActivate` now sets **both**
`value` and `int_x` to the uid, so either reading is satisfied.

## 4. Drop spawn and delete

```
S2C type=14 obj=4 val=2 ix=0 iy=0 f8=(2376.00,719.00) f6=1.00
HEX 04000000 0E 040000 FFFFFFFF FFFFFFFF 00000000 0000803F 02000000 00801445 00C03344 ...
```

`field_1` (object_type) 4 = spawn a dropped object; `value` = item id; `f6`
(float 1.0) = count; `f8` = position. GrowTrace's own `WorldObjectManager` reads
the delete form as `field_4 == -3` with the uid in `field_5`, and the add form as
`field_4 == -1`. Consistent with `value`/`int_x` being a small/zero on spawn.

## 5. Wear / unwear

```
C2S type=10 val=<item id>     (ITEM_ACTIVATE_REQUEST — the wear itself)
C2S type=18 val=0 ix=2 iy=0   (SET_ICON_STATE — icon broadcast, net_id = own)
```

Four `type=18` and eight `type=10` (two of each are the logger's duplicate
echo). `int_x` on the icon state is the clothing slot, `value` 0 means the slot
is cleared. Zephyr's `itemActivate(id)` (type 10, value = item id) matches the
half that matters; the icon broadcast is cosmetic and not implemented.

## 6. Ping

```
C2S type=21 value=<own elapsed ms>   answer to S2C type=22
```

Three `S2C type=22` and two `C2S type=21` this session. Matches section 5.6.

## 7. What the capture does not settle

- The meaning of `value` (1..28) on collect. Not resolvable from 18 samples;
  filled with the uid to match the references.
- How a *break* is signalled beyond `type=8` damage ticks (`value == 6`, constant
  all 51 times — damage per hit, not remaining hp). A tile that breaks produces
  no distinct packet on this build, so the bot's world cannot be told a tile is
  now empty from the wire alone.
- Tree state: `type=12` arrives with `value == 0` and no extra data for both a
  planting and a harvest, so the two cannot be told apart from the packet.
