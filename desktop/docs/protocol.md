# Protocol

Zephyr speaks the Growtopia `GEncoding` variant format. This page documents
the wire format as implemented in `src/Protocol/`, not a promise that every
server version behaves identically.

## Frame

```text
uint32  length of everything after this field
uint16  net id
uint8   flags
...     payload (a variant, or raw bytes for byte-only packets)
```

A frame is at most `kMaxPacketSize` (32 MiB). Anything larger is rejected before
a byte is allocated, so a hostile length prefix cannot exhaust memory.

| Flag | Value | Meaning |
| --- | --- | --- |
| `None` | `0x00` | Plain frame |
| `Sync` | `0x01` | Reliable, ordered |
| `Unreliable` | `0x02` | May be dropped |
| `Byte` | `0x04` | Payload is a single byte, not a variant |
| `Extended` | `0x08` | Extended variant serialisation |

`Extended` changes how nested lists are written. A decoder that does not check
the flag will misparse the frame, so `GamePacket::isExtended()` is checked
before the payload is handed to the variant reader.

## Variant

A variant is a one byte type tag followed by the value.

| Tag | Type | Payload |
| --- | --- | --- |
| `0` | `kInt32` | int32 |
| `1` | `kString` | uint32 length, then UTF-8 bytes |
| `2` | `kFloat32` | float32 |
| `3` | `kFloat64` | float64 |
| `4` | `kUInt64` | uint64 |
| `5` | `kInt64` | int64 |
| `6` | `kInt8` | int8 |
| `7` | `kUInt16` | uint16 |
| `8` | `kUInt32` | uint32 |
| `9` | `kInt16` | int16 |
| `11` | `kUInt8` | uint8 |
| `13` | `kList` | uint32 count, then that many variants |

A list is a count followed by its elements; nesting is unbounded in the format
and bounded in practice by the frame limit. A string is capped at
`kMaxStringLength` (64 KiB).

The top level of a structured packet is a list of key/value pairs, where the key
is a string. `VariantList::getInt("netId", 0)` and friends read fields by name
and fall back when a field is absent, so a missing optional field is not an
error.

## Compression

Payloads are deflated. The zlib stream is the frame payload *after* the header;
a packet that fails to inflate is reported as a protocol error rather than
being retried with a different window, because a wrong guess would desynchronise
the stream.

## Deframing

TCP gives a byte stream, not packets. `GamePacket::Deframer` accumulates bytes
and yields complete frames as they arrive.

When the buffer holds bytes that cannot be parsed, it skips **one byte at a
time** rather than discarding the whole buffer, and counts what it dropped in
`dropped()`. One corrupt frame therefore costs one frame, not the rest of the
buffer. This matters on a real connection, where a single misframed packet would
otherwise cost the session.

## Net ids

```text
 0  ServerTimePing            28  CharacterRemoved
 1  ServerHello               29  WillSendTileData
 2  Login                     30  Action
 3  JoinRequest               31  PlayerJoined
 4  JoinResponse              32  PlayerLeft
 5  GameUpdatePacket          33  NewUserProtection
 6  EnterWorld                34  Door
 7  EnterWorldExtended        35  LevelBlock
 8  SendPlayerData            36  LockDoor
 9  ServerPing                37  SpawnScreen
10  SelectItem                38  MapLoadBegin
11  PlayerUpdate              39  MapLoadComplete
12  ItemsNeededForRecipe      43  LoggingOut
13  InventoryItemUpdate       47  SetCharacterData
14  NotifyInventory           48  SetLocalPlayerData
15  SetItem                   49  LoginFailed
16  DataUpdate                50  UpdateNickname
17  WorldEncountered          51  AccessDenied
18  TileUpdate                52  SyncPlayerDataStart
19  ItemUpdate                53  SyncPlayerDataStop
20  Pong                      55  BroadcastMessage
21  AccessGranted             22  UpdateServerPing
22  UpdateServerPing          23  StateData
24  CharacterSwiped           47  SetCharacterData
25  CharacterSwapped          26  WorldData
27  CharacterAdded            30  Action
```

`netIdName(id)` renders an unknown id as `NETID_<n>` so the packet inspector can
still display traffic Zephyr does not model. From Lua, `packetNames()` gives
the same mapping.

## Inventory packets

Three net ids carry inventory state, and all three are handled identically
because a server may use any of them for the same content:

- `ItemUpdate` (19)
- `InventoryItemUpdate` (13)
- `NotifyInventory` (14)

Each list entry is a key/value list with:

| Field | Meaning |
| --- | --- |
| `invType` | Row. `0`–`199` is the bag, `100` is the gear row, `200` is the accessory row, `-1` closes the batch |
| `itemId` | Item id in the slot |
| `count` | Stack size; `0` means the slot was emptied |
| `equippedSlot` | Absolute equipment slot, gear row only |

Rules the handler follows:

- The bag is a flat 200 slot array, so `invType` is the slot index directly.
- A `count` of `0` empties the slot. The empty value is the sentinel `0xFFFF`,
  never `0`, because `0` is a valid item id.
- The gear row writes through `equippedSlot`, and unequipping writes the same
  empty sentinel.
- The accessory row (`200`) and any out of range addressing are ignored rather
  than guessed at, because the model does not carry an accessory row.
- An `invType` of `-1` terminates the batch without changing anything.

Two related net ids are **not** interchangeable:

- `SetItem` (15) carries a **hotbar slot**. The held item becomes whatever sits
  in that slot, so an empty slot empties the hand.
- `SelectItem` (10) carries an **item id** directly.

Telling them apart by numeric range would be wrong, because a legitimate item id
can be smaller than the hotbar size. They are dispatched per net id instead.

## World objects

Two markers matter and are easy to confuse:

- `0xFFFF` — foreground object
- `0xFF` — background object

Both are unsigned. Reading them as signed values produces negative ids, which
then corrupt the checksum. Object checksums are computed on unsigned values for
the same reason.
