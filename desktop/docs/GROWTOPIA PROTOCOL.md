# Growtopia Packet Protocol Reference

**Purpose:** Reference context for an AI coding agent working on Zephyr's `Protocol Layer`
and `Bot Manager` (packet structures, serialization, action helpers, dispatch). This is
**not official Growtopia documentation.** It was compiled by cross-referencing multiple
independent community reverse-engineering projects on GitHub/Scribd (full list in §9).

> **Superseded in places — read `docs/packet-capture.md` first.** A live capture
> from the retail client (2026-10-18, hex evidence in that file, written up in
> `AGENTS.md` §5.5c–§5.5e) contradicts this document on four points, and where the
> two disagree **the capture wins**:
>
> - §5a/§7: the server never sends `PACKET_SEND_TILE_UPDATE_DATA` (5) or
>   `..._MULTIPLE` (6). It signals a tile change by echoing the client's
>   `type=3`. Types 8 and 12 do arrive, but with `extra_data_size == 0`.
> - §7: a tile action is **two** packets on the wire — `type=3`
>   `TILE_CHANGE_REQUEST`, then `type=0` `STATE` with
>   `kTileChange|kPunch|kStanding` (0xA20) or `kTileChange|kPlace|kStanding`
>   (0xC20), whose `value` is the placed item id. A single `type=3` is not a
>   complete action.
> - §9: movement is not the "instant move" pos-resend above; the `State` packet
>   needs the walk **and** standing bits, and the server ignores one without the
>   standing bit.
> - §10 is obsolete for Zephyr: the live login is the four-step web handshake
>   that yields an `ltoken` (`Game/Net/GrowtopiaLogin.cpp`), not the
>   `tankIDName`/`tankIDPass` block, and the "do not guess `fz`/`hash2`/`meta`"
>   warning is already answered there.
>
> §5b's flag bits, in contrast, **agree** with the capture (its `ON_TILE_ACTION`,
> `ON_PUNCHED`, `ON_SOLID` are Zephyr's `kTileChange`, `kPunch`, `kStanding`),
> and §6d's `action|input\n|text|<msg>` chat form is confirmed by two working
> references — it is the form `Bot::say` now sends.

**How to read the confidence labels in this doc:**
- `[HIGH]` — confirmed by 2+ independent, unrelated sources, and/or required for any
  client/proxy to function at all (so it has to be correct or nothing would connect).
- `[MEDIUM]` — confirmed by at least 1 concrete source with a real example, but not
  cross-checked against a second independent implementation.
- `[LOW]` — plausible / architecturally reasonable, but only inferred from naming or a
  single weak source. Do not hardcode behavior around this without verifying via a packet
  capture first.
- `[UNCONFIRMED — DO NOT GUESS]` — explicitly flagged where no reliable source was found.
  Fabricating a value here is worse than leaving it blank, especially where getting it
  wrong risks an account/HWID ban (see §8).

---

## 1. Transport

- UDP via **ENet**. Growtopia layers its own framing on top of raw ENet packets — don't
  assume "ENet packet" == "one Growtopia message" when designing the Networking layer.
- `[LOW]` Channel assignment conventions were not confirmed from sources used here. Verify
  against Zephyr's existing networking layer / a live capture before assuming channel 0.

## 2. Decode Pipeline `[HIGH]`

```
raw ENet packet bytes
  -> read first 4 bytes as little-endian uint32_t  => NetMessageType
  -> branch on NetMessageType:
       SERVER_HELLO              -> handshake payload
       GENERIC_TEXT/GAME_MESSAGE -> remaining bytes = "key|value\n" text block
       GAME_PACKET               -> remaining bytes = GameUpdatePacket struct (+ optional
                                     extended data trailing it, see flags.extended)
  -> if GAME_PACKET and GameUpdatePacket.type == PACKET_CALL_FUNCTION:
       -> deserialize trailing bytes as PacketVariant; variant[0] = event name string
```

## 3. `NetMessageType` — outer envelope `[HIGH]`

```cpp
enum NetMessageType : uint32_t {
    NET_MESSAGE_UNKNOWN              = 0,
    NET_MESSAGE_SERVER_HELLO         = 1,
    NET_MESSAGE_GENERIC_TEXT         = 2,
    NET_MESSAGE_GAME_MESSAGE         = 3,
    NET_MESSAGE_GAME_PACKET          = 4,
    NET_MESSAGE_ERROR                = 5,
    NET_MESSAGE_TRACK                = 6,
    NET_MESSAGE_CLIENT_LOG_REQUEST   = 7,
    NET_MESSAGE_CLIENT_LOG_RESPONSE  = 8,
};
```

`[MEDIUM]` **Open question:** for client -> server text "action" commands (§6), different
community sources use `NET_MESSAGE_GENERIC_TEXT` (2) and `NET_MESSAGE_GAME_MESSAGE` (3)
*interchangeably* for what looks like the same command. GTProxy's own source docs this as
"Direction: Bidirectional" for both. This doc notes which value each example source actually
used, but don't treat that as proof the other value is wrong — verify against a capture of
the specific server Zephyr targets.

## 4. `GameUpdatePacket` struct `[HIGH]`

`#pragma pack(push, 1)` — no compiler padding, this is the literal wire layout.

```cpp
#pragma pack(push, 1)
struct GameUpdatePacket {
    uint8_t type;           // PacketType, see §5
    uint8_t pad[3];

    union { uint32_t net_id; int32_t object_change_type; };
    int32_t item_net_id;

    union {
        uint32_t value;      // raw PacketFlag bitmask, see §5b
        struct {
            uint32_t none : 1;
            uint32_t unk : 1;
            uint32_t reset_visual_state : 1;
            uint32_t extended : 1;          // extra data follows this struct if set
            uint32_t rotate_left : 1;
            uint32_t on_solid : 1;
            // remaining bits correspond to PacketFlag values in §5b
        };
    } flags;

    float float_var;

    union {
        uint32_t decompressed_data_size;
        int32_t  object_id;
        int32_t  int_data;   // commonly: item ID for tile-change requests, see §7
        int32_t  item_id;
    };

    union {
        uint8_t pad_4[28];
        struct {
            float   pos_x;       // pixel position (tile_coord * 32)
            float   pos_y;
            float   pos_x2;
            float   pos_y2;
            uint8_t pad_5[4];
            int32_t int_x;       // tile coordinate (NOT pixels)
            int32_t int_y;
        };
    };

    uint32_t data_size;
};
#pragma pack(pop)
```

`[HIGH]` Tile size is 32 pixels: `pos_x = tile_x * 32.0f`, confirmed from two independent
bot implementations computing it that way for tile-change requests.

## 5a. `PacketType` — `GameUpdatePacket.type` `[HIGH]`

```cpp
enum PacketType : uint8_t {
    PACKET_STATE                            = 0,  // continuous player state/position sync
    PACKET_CALL_FUNCTION                    = 1,  // RPC-style event, see §7
    PACKET_UPDATE_STATUS                    = 2,
    PACKET_TILE_CHANGE_REQUEST              = 3,  // punch AND place both use this, see §7
    PACKET_SEND_MAP_DATA                    = 4,
    PACKET_SEND_TILE_UPDATE_DATA            = 5,
    PACKET_SEND_TILE_UPDATE_DATA_MULTIPLE   = 6,
    PACKET_TILE_ACTIVATE_REQUEST            = 7,  // interact with door/sign/etc.
    PACKET_TILE_APPLY_DAMAGE                = 8,  // [LOW] likely the punch-damage response
    PACKET_SEND_INVENTORY_STATE             = 9,
    PACKET_ITEM_ACTIVATE_REQUEST            = 10, // use item from inventory (e.g. world lock)
    PACKET_ITEM_ACTIVATE_OBJECT_REQUEST     = 11,
    PACKET_SEND_TILE_TREE_STATE             = 12,
    PACKET_MODIFY_ITEM_INVENTORY            = 13,
    PACKET_ITEM_CHANGE_OBJECT               = 14,
    PACKET_SEND_LOCK                        = 15,
    PACKET_SEND_ITEM_DATABASE_DATA          = 16,
    PACKET_SEND_PARTICLE_EFFECT             = 17,
    PACKET_SET_ICON_STATE                   = 18,
    PACKET_ITEM_EFFECT                      = 19,
    PACKET_SET_CHARACTER_STATE              = 20, // [LOW] likely ties into movement, see §11
    PACKET_PING_REPLY                       = 21,
    PACKET_PING_REQUEST                     = 22,
    PACKET_GOT_PUNCHED                      = 23,
    PACKET_APP_CHECK_RESPONSE               = 24, // integrity/handshake, see §8
    PACKET_APP_INTEGRITY_FAIL               = 25,
    PACKET_DISCONNECT                       = 26,
    PACKET_BATTLE_JOIN                      = 27,
    PACKET_BATTLE_EVENT                     = 28,
    PACKET_USE_DOOR                         = 29,
    PACKET_SEND_PARENTAL                    = 30,
    PACKET_GONE_FISHIN                      = 31,
    PACKET_STEAM                            = 32,
    PACKET_PET_BATTLE                       = 33,
    PACKET_NPC                              = 34,
    PACKET_SPECIAL                          = 35,
    PACKET_SEND_PARTICLE_EFFECT_V2          = 36,
    PACKET_ACTIVE_ARROW_TO_ITEM             = 37,
    PACKET_SELECT_TILE_INDEX                = 38,
    PACKET_SEND_PLAYER_TRIBUTE_DATA         = 39,
    PACKET_FTUE_SET_ITEM_TO_QUICK_INVENTORY = 40,
    PACKET_PVE_NPC                          = 41,
    PACKET_PVP_CARD_BATTLE                  = 42,
    PACKET_PVE_APPLY_PLAYER_DAMAGE          = 43,
    PACKET_PVE_NPC_POSITION_DAMAGE          = 44,
    PACKET_SET_EXTRA_MODS                   = 45,
    PACKET_ON_STEP_ON_TILE_MOD              = 46,
};
```

> Goes up to 46 across sources checked; newer clients may add more. Log, don't drop, any
> unrecognized `type` byte so this table can be extended from real traffic.

## 5b. `PacketFlag` — `GameUpdatePacket.flags.value` `[MEDIUM-HIGH]`

```cpp
enum PacketFlag : uint32_t {
    PACKET_FLAG_NONE                  = 0,
    PACKET_FLAG_UNK                   = 1 << 1,
    PACKET_FLAG_RESET_VISUAL_STATE    = 1 << 2,
    PACKET_FLAG_EXTENDED              = 1 << 3,  // trailing data follows the struct
    PACKET_FLAG_ROTATE_LEFT           = 1 << 4,  // facing direction, see §11
    PACKET_FLAG_ON_SOLID              = 1 << 5,
    PACKET_FLAG_ON_FIRE_DAMAGE        = 1 << 6,
    PACKET_FLAG_ON_JUMP               = 1 << 7,  // see §11
    PACKET_FLAG_ON_KILLED             = 1 << 8,
    PACKET_FLAG_ON_PUNCHED            = 1 << 9,
    PACKET_FLAG_ON_PLACED             = 1 << 10,
    PACKET_FLAG_ON_TILE_ACTION        = 1 << 11,
    PACKET_FLAG_ON_GOT_PUNCHED        = 1 << 12,
    PACKET_FLAG_ON_RESPAWNED          = 1 << 13,
    PACKET_FLAG_ON_COLLECT_OBJECT     = 1 << 14,
    PACKET_FLAG_ON_TRAMPOLINE         = 1 << 15,
    PACKET_FLAG_ON_DAMAGE             = 1 << 16,
    PACKET_FLAG_ON_SLIDE              = 1 << 17,
    PACKET_FLAG_ON_WALL_HANG          = 1 << 21,
    PACKET_FLAG_ON_ACID_DAMAGE        = 1 << 26,
};
```

Bits 18-20, 22-25, 27-31 are `[UNCONFIRMED]` — treat as reserved, not "unused".

## 6. Text Action Commands — client -> server `key|value` `[varies, see each]`

Sent as `NET_MESSAGE_GENERIC_TEXT` or `NET_MESSAGE_GAME_MESSAGE` (§3 caveat applies), body
is a `\n`-separated `key|value` block, always starting with `action|<name>`.

### 6a. Join a world `[HIGH]`
Confirmed identically across 3+ independent bot/proxy projects.
```
action|join_request
name|<WORLD_NAME>
invitedWorld|0
```

### 6b. Leave world / disconnect `[MEDIUM]`
```
action|quit            // leave current world, stay connected to server
action|quit_to_exit     // full disconnect
```

### 6c. Respawn `[MEDIUM]`
Confirmed in one source as a bare one-line action, no extra fields:
```
action|respawn
```

### 6d. Chat / send a command as the bot `[MEDIUM]`
```
action|input
text|<message>
```

### 6e. Buy item `[LOW — one example only]`
Only one concrete example was found (`upgrade_backpack`); this is **not** confirmed as the
general store-purchase format for arbitrary items:
```
action|buy
item|upgrade_backpack
```

## 7. Tile Actions — Break & Place `[HIGH]`

Both use `GameUpdatePacket` with `type = PACKET_TILE_CHANGE_REQUEST` (3). They are
distinguished purely by `int_data` (the item being "used" on the tile) — punching is
modeled as "using the Fist item" on a tile.

- **Break (punch):** `int_data = 18` (Fist). `[HIGH]` — confirmed identically across two
  independent bot implementations, including the `pos = tile * 32` math.
- **Place:** `int_data = <item_id of the block/item to place>`.

```cpp
GameUpdatePacket pkt{};
pkt.type     = PACKET_TILE_CHANGE_REQUEST;   // 3
pkt.net_id   = bot_net_id;
pkt.int_data = item_id;      // 18 for punch/break, block item ID for place
pkt.int_x    = tile_x;
pkt.int_y    = tile_y;
pkt.pos_x    = tile_x * 32.0f;
pkt.pos_y    = tile_y * 32.0f;
send_game_packet(pkt);
```

`[MEDIUM]` **Break is not instant.** A single punch packet is one "hit"; the real client
sends these repeatedly while the mouse is held, and the server accumulates tile damage
(plausibly tracked via `PACKET_TILE_APPLY_DAMAGE`) until the tile breaks, signaled by a
follow-up `PACKET_SEND_TILE_UPDATE_DATA` showing the tile now empty. So implement break as
a loop + listen for the update, not a single fire-and-forget call.

```cpp
void break_block(int tile_x, int tile_y, std::chrono::milliseconds punch_interval) {
    while (!tile_is_empty(tile_x, tile_y)) {   // updated by your GAME_PACKET handler
        send_punch(tile_x, tile_y);             // the snippet above with int_data = 18
        std::this_thread::sleep_for(punch_interval);
        // [UNCONFIRMED] real punch_interval/cooldown not verified — capture real client
        // traffic to get this right rather than guessing a value.
    }
}

void place_block(int tile_x, int tile_y, int32_t item_id) {
    // [LOW] should check local inventory state (PACKET_SEND_INVENTORY_STATE) has item_id
    // with count > 0 before sending — unconfirmed whether server rejects invalid requests
    // silently or with an error packet.
    GameUpdatePacket pkt{};
    pkt.type     = PACKET_TILE_CHANGE_REQUEST;
    pkt.net_id   = bot_net_id;
    pkt.int_data = item_id;
    pkt.int_x    = tile_x;
    pkt.int_y    = tile_y;
    pkt.pos_x    = tile_x * 32.0f;
    pkt.pos_y    = tile_y * 32.0f;
    send_game_packet(pkt);
}
```

## 8. Dialog Return Pattern — Drop & Trash Items `[MEDIUM]`

Several Growtopia actions are two-step: an `action|<verb>` text command opens a dialog
client-side, then a second `action|dialog_return` text command submits it with a chosen
quantity. Confirmed in two independent scraped bot scripts for drop/trash specifically.

### 8a. Drop item
```
-- step 1
action|drop
itemID|<item_id>

-- step 2 (submits the quantity dialog)
action|dialog_return
dialog_name|drop_item
itemID|<item_id>|<quantity>|
```

### 8b. Trash item
```
-- step 1
action|trash
itemID|<item_id>

-- step 2
action|dialog_return
dialog_name|trash_item
itemID|<item_id>|<quantity>|
```

```cpp
void drop_item(int32_t item_id, int quantity) {
    send_text_action(NET_MESSAGE_GAME_MESSAGE,
        "action|drop\nitemID|" + std::to_string(item_id));

    // [LOW] unconfirmed whether a real delay is required between step 1 and step 2 for the
    // server to register the dialog as "open" — a real client waits for the round trip
    // naturally; a bot firing both instantly has not been verified to work or fail.
    send_text_action(NET_MESSAGE_GAME_MESSAGE,
        "action|dialog_return\ndialog_name|drop_item\nitemID|" +
        std::to_string(item_id) + "|" + std::to_string(quantity) + "|");
}
```

`[LOW]` This two-step dialog pattern is likely reused for other dialog-driven actions
(store purchases, world settings, etc.) given how Growtopia's UI works, but only drop/trash
were actually confirmed from sources — don't assume the same `dialog_name` / field order
applies elsewhere without checking.

## 9. Movement (left/right/up/down) `[LOW — architecture confirmed, exact fields are not]`

Growtopia is **not** command-based ("send a 'move left' packet"). It's continuous position
sync: the client repeatedly sends its own reported position via `PACKET_STATE` (type 0),
and the server largely trusts and rebroadcasts it (historically why speed/teleport hacks
have been common in this game).

Confirmed:
- Facing left/right → `PACKET_FLAG_ROTATE_LEFT` bit in `flags`.
- "Up" is almost certainly jump → `PACKET_FLAG_ON_JUMP` bit, combined with a `pos_y`
  change.
- "Down" has no dedicated command in anything found — it's gravity (pos_y increases each
  tick when not standing on a solid tile) or, on rope/vine/ladder tiles, a separate climbing
  state that was **not** found in any source checked.

`[UNCONFIRMED]`:
- Full `characterState` bit layout (running, on_ground, climbing) — referenced by name in
  one proxy's Lua API table but never enumerated.
- Whether a `speed` field must be populated consistently or the server only cares about
  `pos_x`/`pos_y` deltas between state packets.
- Exact interval/cadence expected between `PACKET_STATE` packets.

The pattern most public bots seem to use ("instant move") is to set `pos_x`/`pos_y`
directly to the destination and re-send `PACKET_STATE` periodically, rather than simulating
per-tick physics:

```cpp
void move_bot(float target_x, float target_y, bool facing_left) {
    GameUpdatePacket pkt{};
    pkt.type              = PACKET_STATE;           // 0
    pkt.net_id            = bot_net_id;
    pkt.pos_x             = target_x;
    pkt.pos_y             = target_y;
    pkt.flags.rotate_left = facing_left ? 1 : 0;
    send_game_packet(pkt);
    // [UNCONFIRMED] send once, or loop at some interval while "moving"? Both exist in the
    // wild. Verify against a capture before picking one for Zephyr.
}
```

**This section carries the most risk of getting flagged/desynced if wrong.** Before
building bot movement into Zephyr's Protocol Layer, capture real client traffic while
manually walking/jumping (GTProxy's packet logger is already part of this project's research
trail) and diff it against §4's struct field-by-field, rather than trusting this section
as-is.

## 10. Login / Handshake `[UNCONFIRMED — DO NOT GUESS]`

One source shows the shape of the post-handshake login text block:
```
tankIDName|<username>
tankIDPass|<password>
requestedName|<name>
f|1
protocol|<n>
game_version|<version>
fz|<value>
lmode|0
cbits|0
player_age|18
GDPR|1
hash2|<value>
meta|<value>
fhash|<value>
rid|<value>
platformID|0
deviceVersion|0
country|<code>
hash|<value>
mac|<value>
wk|<value>
zf|<value>
```

The **field names** above are corroborated, but the **generation algorithms** for
`fz`, `hash2`, `meta`, `fhash`, `rid`, `hash`, `mac`, `wk`, `zf` were not found in any
source used to build this document. These look like integrity/anti-tamper fingerprint
values. **Do not fabricate or guess these** — sending malformed or inconsistent
fingerprint data is a plausible way to get an account or HWID flagged, which directly
conflicts with this project's own Security section (don't weaken security controls, treat
client-side checks carefully). If Zephyr needs a real login flow, get these values from
observing the actual official client's handshake via capture, not by guessing a formula.

## 11. Confidence Summary

| Area | Confidence | Why |
|---|---|---|
| `NetMessageType` envelope | HIGH | Required for anything to parse at all; agrees across sources |
| `GameUpdatePacket` struct layout | HIGH | Same reasoning; byte-exact or nothing works |
| `PacketType` enum (0-46) | HIGH | Full matching table from a working, documented proxy |
| `PacketFlag` bits | MEDIUM-HIGH | From GTProxy source directly; several bits unconfirmed |
| Join world | HIGH | Identical across 3+ independent projects |
| Respawn | MEDIUM | One concrete source, simple format |
| Quit / quit_to_exit | MEDIUM | One to two sources |
| Chat / `action|input` | MEDIUM | Seen used consistently in one bot's source |
| Break block (item 18 = Fist) | HIGH | Two independent implementations, matching tile math |
| Place block | HIGH | Same source family as break |
| Drop / trash item (2-step dialog) | MEDIUM | Two independent scraped scripts agree |
| Movement architecture (continuous sync) | MEDIUM | Consistent with how the game behaves publicly |
| Movement exact fields/bits | LOW | No confirmed bit-level spec found anywhere |
| Buy item | LOW | One narrow example, not generalized |
| Login/handshake field **names** | MEDIUM | One real bot's working login string |
| Login/handshake **token generation** | UNCONFIRMED | Not found anywhere — do not guess |

## 12. Implementation Notes for Zephyr

- Suggested primitives in the Protocol Layer: `send_game_packet(GameUpdatePacket)` and
  `send_text_action(NetMessageType, std::string body)` — everything in §6-§10 is built on
  top of these two.
- A decode → dispatch table keyed on `PacketType` (and, for `PACKET_CALL_FUNCTION`, a
  second dispatch keyed on the variant's function-name string) is the pattern multiple
  open-source proxies use — reuse that shape over a long `switch`.
- Log any unrecognized `PacketType`, flag bit, or variant function name with raw bytes
  instead of silently discarding, so this document can be extended from real traffic
  observed by Zephyr itself.
- Treat §9 (movement) and §10 (login) as the two areas needing live verification before
  anything in them ships in a way that touches a real account — both intersect with this
  project's own security/anti-ban concerns more than the other sections do.

## 13. Sources

- https://github.com/ZTzTopia/GTProxy — struct layouts, `NetMessageType`, `PacketFlag`,
  `PacketVariant` serialization.
- https://github.com/batutekoz77/GrowtopiaProxy — full `PACKET_*` table, Lua
  `sendPlayerMoving` field list, `NetMessageType` table.
- https://mintlify.wiki/ZTzTopia/GTProxy/concepts/packet-system — generated docs for the
  GTProxy packet pipeline.
- GuckTubeYT/GTBotLinux (`userfunc.h`, login packet shape, `action|respawn` usage).
- Independent scraped Lua bot scripts (drop/trash/join_request dialog patterns, punch/place
  tile math) — multiple separate documents converged on the same `int_data=18`-for-Fist and
  `tile * 32`-for-position conventions, which is why those are rated HIGH despite the
  individual sources being informal.

None of these are official Growtopia/Ubisoft documentation. Revisit this file if Growtopia
ships a protocol-breaking update, and prefer a live packet capture over this document
whenever the two disagree — especially for §9 and §10.
