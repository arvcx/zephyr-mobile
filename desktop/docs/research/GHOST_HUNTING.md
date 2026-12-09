# Auto Ghost Hunt research — 2026-12-01

## Evidence and scope

The operator requested live ghost hunting using a Neutron Gun, Neutron Pack and
Ghost Jars, and reported that ghosts move through blocks. The requested wiki
pages were read on December 1, 2026. They are community documentation, not
an official network specification. Their item descriptions reproduce in-game
text, which is stronger evidence for item behavior than surrounding editorial
guidance, but was not independently captured in a live client in this work.
No live capture or successful hunt is claimed here.

## Equipment and capture mechanics

| Item | Finding and provenance |
|---|---|
| Neutron Gun | The reproduced item description says its beam attracts spirits. The wiki's Function section says punching with both gun and pack equipped creates the beam, and crossing players' beams kills the shooters. [Neutron Gun](https://growtopiawiki.com/w/Neutron_Gun) |
| Neutron Pack | Its reproduced description specifies that it must be worn to power the gun; this is equipment, not ammunition. [Neutron Pack](https://growtopiawiki.com/w/Neutron_Pack) |
| Spectral Goggles | Its reproduced description supports seeing paranormal activity; the Function section explicitly identifies ghost visibility and lists Synthetic Oculum as an alternative. This does not establish whether the server sends NPC positions without either item. [Spectral Goggles](https://growtopiawiki.com/w/Spectral_Goggles) |
| Ghost Jar | Its reproduced item description establishes an **activation delay of 2 seconds**, followed by **5 seconds collecting spirits** above it. Editorial guidance describes pulling the ghost over the jar with gun and pack and recommends Rubber Boots against slime. [Ghost Jar](https://growtopiawiki.com/w/Ghost_Jar) |

The described starter pack contains one gun, one pack, one pair of goggles and
ten empty jars; the wiki reproduces a 10,000-gem store price. Automatic purchase
is outside this request. [B.O.O. Training Pack](https://growtopiawiki.com/w/B.O.O._Training_Pack)

The user's proposed position directly above an active jar is a capture strategy,
not a verified required player coordinate. The sources give no pixel-accurate
capture rectangle, beam range, firing interval, attraction velocity or required
player-to-jar offset. Do not turn a strategy into fabricated protocol constants.

## Ghosts and rewards

The wiki describes flying NPCs attracted toward a suitably equipped player's
beam. Contact with a placed jar's collection rings removes both ghost and jar
and awards an item to the backpack. Its documented variants are:

| Variant | Contact effect / result |
|---|---|
| Regular Ghost | Six-second slowing; Ghost-In-A-Jar reward. |
| Mind Ghost | Faster movement and six-second inverted controls; Mind-Ghost-In-A-Jar reward. |
| Ghost Shark | Halloween replacement; contact kills; Ghost-In-A-Jar reward. |
| Ghost of Winterfest Past | Winterfest replacement; two-second freezing; Ghost-In-A-Jar or Last Christmas Cut. |
| Ancestor Ghost | Harvest Festival tree spawning; slowing; Ancestor Mooncake reward. |
| Boss Ghost | Separate encounter; participation rewards Boss Goo. Do not treat it as an ordinary jar target. |

Rubber Boots protect against regular/ancestor slime. A Foil Hat or Alien Mind
Protector protects against mind inversion; Ghostking's Glory covers the listed
contact effects. The wiki reports a 25-ghost world limit and Ghost Charms
preventing new natural spawns, while existing ghosts remain.
[Ghost](https://growtopiawiki.com/w/Ghost)

Keep empty Ghost Jar and filled Ghost-In-A-Jar distinct. Consuming the latter
releases a ghost instead of placing a collection jar; its reproduced description
also explains dropping it at a Spirit Storage Unit. The wiki currently reports a
30-second Haunting cooldown on releases, introduced September 17, 2026.
[Ghost-In-A-Jar](https://growtopiawiki.com/w/Ghost-In-A-Jar)
Mind-Ghost-In-A-Jar is the separate mind-ghost reward and release item.
[Mind-Ghost-In-A-Jar](https://growtopiawiki.com/w/Mind-Ghost-In-A-Jar)

## Implementation decisions and unresolved evidence

- Resolve equipment, empty jar and reward items through Zephyr's loaded item
  database by exact name. Do not infer IDs from adjacent entries or external
  numeric lists. Check confirmed equipment state and quantities separately.
- Treat a ghost's movement and the bot's movement differently. The operator's
  observation that a ghost crosses blocks does not authorize the bot to do so;
  use the existing bot pathfinder and world collision/access rules.
- Select and retain a target using an observed server identity; recompute the
  capture approach after position updates. A UI sprite or a floating world drop
  is not sufficient evidence of an NPC identity.
- Placement acknowledgment starts the jar timing estimate. Count a catch from
  server-confirmed reward/inventory evidence, not merely a missing NPC, elapsed
  timer, local punch or consumed jar. An expired/failed jar is not a catch.
- Stop or wait with an explicit reason on missing equipment/jars, unavailable
  inventory capacity, inaccessible placement, stale target, disconnect or
  unsupported NPC type. Bound retries and abandoned-target time.
- No NPC type identifiers, spawn/movement/removal layouts, special gun packet,
  active-jar state bits, targeting fields or capture messages are established by
  these wiki pages. A literal search of `docs/captures/*.log` found no ghost or
  neutron mentions; that is not proof about other capture directories.

For reliable live qualification, record an authorized session from world entry
with goggles equipped through a moving regular ghost, equipment confirmation,
one empty-jar placement, its activation and expiry, a successful beam-assisted
capture and the inventory reward. Also record a second moving ghost and a failed
jar attempt to distinguish target identity, motion, disappearance and reward.
Retain directions, timestamps, raw packet/variant values and decoded item
inventory deltas. Credentials and login tokens are unnecessary. Seasonal and
boss behavior needs separate evidence before enabling those targets.

The parent implementation must document which of these gaps current source or
captures actually resolves. Do not describe wiki-derived timing and unverified
wire mapping as a completed live-game validation.

## Current implementation evidence

`AutoGhostTask` integrates with the existing automation queue, bot movement,
inventory, item database and live NPC model. The Automation page exposes Ghost
Hunt settings and the bot's actual task snapshot. The feature has no offline
simulation UI. Equipment and consumables are resolved by their catalogue names;
production code does not add guessed item IDs.

Two local source trees agree on NPC type mappings: regular Ghost is 1 and
Ghost Jar is 2 (`../Mori/src/world/mod_impl.rs`, `NpcType`, and
`../Growtopia-Multibot-master/multi_bot/Bot/World/WorldNPC.h`, `eWorldNPCType`).
These are source corroboration, not an authorized packet trace of a successful
live hunt. Zephyr already decodes NPC add/move/remove packets; the new
`observedAtMs` field is a local monotonic receipt timestamp, not a new wire
field. Regular ghosts are eligible; seasonal, mind, boss and unknown NPC types
are excluded by the current handler.

The selected strategy places the jar in the tile below the observed ghost and
keeps the player one tile above the jar. A stand tile must be walkable and the
jar's foreground tile empty. Pathfinding and the bot's normal action pacers are
used; NPC movement through terrain does not enable movement through terrain
for the bot. Equipment activation is followed by waiting for the server's
clothing state rather than treating a local equip request as confirmation.

A jar placement is sent once, then waits for a matching jar NPC or tile
acknowledgment before estimating the two-second activation and five-second
capture window. Ghost removal or elapsed time alone does not increase the
success count. The task looks for the filled-jar inventory increase and can
collect newly observed hunting-reward UIDs close to its jar. Misses, target
search, equipment acknowledgment and world travel have bounded waits. Stopping,
disconnecting or changing world ends the current hunt instead of reusing its
target in another world. State is per bot.

The current target position uses the server-observed NPC coordinates and a
freshness limit. It does not fabricate an attraction velocity or claim
pixel-accurate interpolated motion between packets. Live qualification still
needs to establish position-update cadence, gun aim/beam behavior, jar NPC
coordinates and practical capture reliability. The above-jar player offset is
the operator's requested strategy, not a protocol requirement established by
the wiki. The gun's documented crossed-beam interaction is not modeled as a
multiplayer beam-avoidance planner. No live hunt or successful seasonal/boss
capture is claimed by this documentation.

## Local validation — December 1

The existing Debug catalogue (items.dat v26, 16,304 items, 5,670,997 bytes;
SHA256 `8b06b050f9c36621b68225a2044b07e01e54adaede800be2a0dd8112ee49edb6`)
resolves all required names. Observed entries: Neutron Gun 3716 (clothing slot
5), Neutron Pack 3714 (slot 6), Spectral Goggles 3710 (slot 4), Synthetic Oculum
4552 (slot 4), Ghost Jar 3720, Ghost-In-A-Jar 3722, Ghost Jar Seed 3721.
These are observations of this catalogue; the controller resolves names at
runtime rather than hardcoding these item IDs.

Debug x64 application build passed. All six rebuilt Debug test suites passed:
GameTests 438, UITests 74, SmokeTests 69, ProtocolTests 39, CoreTests 50 and
LicenseTests 26: **696 passed, 0 failed**. Eleven AutoGhost cases cover target
validation, inaccessible terrain, missing equipment/jars, equipment ACK and
timeout, one placement, two-second arming, shots, local loopback reward pickup,
miss limits, no reward on disappearance alone, cancellation, disconnect,
world changes, automation-safe travel, NPC receipt timestamps and per-bot
settings. The UI test renders/selects Ghost Hunt at wide and compact sizes and
checks disabled offline start. Synthetic item IDs occur only in test fixtures.
The loopback exercises the live adapter without contacting game accounts.

## December 2: live equipment-confirmation failure

The owner's run logged Preparing at 01:08:32 and failed at 01:08:40 with
"The server did not confirm the equipped hunting item." It never reached
ghost selection. The shared OnSetClothing handler only read a pipe-map netID
and clothing0..9, whereas the retail event uses a target net ID in the update
header and vectors at variant indices 1,2,3, an unsigned skin colour at4, and
an extra vector at5. This shape is present in
`../GrowTrace/captures/trace-20261030-145534.log:300` and corroborated by
`../gtanjayproxy/src/packet/game/client_messages.hpp`; the component-to-slot
mapping, including the ancestral slot at extra.x, is in
`../gtools/gtools/core/growtopia/player.py`, Clothing.from_variant.

The handler now validates the complete vector snapshot before updating the
correct player's clothing/skin/equipment. Local inventory equipment is synced
only for the local player's confirmed event. Named pipe-map updates remain
supported. Malformed vectors, invalid item numbers and missing targets do not
erase known state. Ghost Hunt reads a locked clothing snapshot and retains its
server-confirmation requirement; optimistic inventory wear state is not an ACK.
Status text names the equipment being awaited and distinguishes missing ghost
NPC data from a ghost without a fresh/reachable capture position.

Earlier fixtures assigned appearance directly, so they missed this wire decode
gap. Four new ClothingGhost regressions dispatch the actual variant/header
shape, cover remote/local isolation and malformed packets, and drive gun→pack→
goggles ACKs through the decoder before asserting ghost pursuit and one jar
placement. These are local ENet tests, not a successful live ghost capture.

Final Debug x64 build succeeded. Rebuilt suites: GameTests459/0, UITests74/0,
SmokeTests69/0, ProtocolTests39/0, CoreTests50/0, LicenseTests26/0 — **717 passed,
0 failed**. Changed tracked files pass git diff --check. Artifact:
`build-vs/x64/Debug/Zephyr.exe`, 36,427,264 bytes, built December2 01:21 (UTC+8).

## December 2: simplify required supplies

The owner's revised requirement is **Neutron Gun + Neutron Pack + Ghost Jar
only**. The controller equips/confirms only the gun and pack. Spectral Goggles
and Synthetic Oculum are optional, are not auto-equipped, and do not block
starting. The mandatory two-free-backpack-slots gate was removed. Reward/seed
definitions are optional accounting metadata, not start prerequisites; an
unknown reward is never fabricated or counted as a confirmed capture. The
inventory panel lists only the three required supplies. Equipment ACK and
live NPC handling are retained.

Debug x64 build passed. Focused verification: **17 Ghost tests and1 Ghost UI
render test passed, 0 failed**, including missing goggles/reward definitions,
no free-slot threshold and gun/pack ACKs proceeding without a goggles request.
The other suites were not repeated for this supply-policy-only change.

## December 2: live capture failure and moving NPC state

The local log at 01:37–01:39 (UTC+8) confirms jar activation and unconfirmed
rewards. Its phase text did not prove that shots were sent. Source inspection
found a 5-second NPC receipt-age cutoff silently suppressing shots during an
otherwise active jar, an incorrect single-NPC speed field, and MOVE handling
that replaced the NPC's identity/origin with target-update header values.

The movement model now takes param3 from `particleRotation()` (offset 40),
not `floatVariable()` (offset 16). Bulk param1/param2 are signed integers.
`Npc::positionAt` computes a bounded linear position snapshot in pixels/second;
MOVE anchors the previous interpolated position, preserves type, updates the
target and retains the known speed when the update speed is zero. Unknown MOVE
IDs are ignored. AutoGhost uses this snapshot for pursuit, jar positioning and
aim. Presence ends on an explicit removal or world replacement rather than an
arbitrary 5-second age limit. Invalid coordinates/timestamps remain unusable.
Each attempt logs sent shots, out-of-range skips and invalid aim skips.

Primary local implementation evidence: `../gtools/gtools/proxy/state.py`
271–305 and 791–803; `../gtools/gtools/core/growtopia/world.py` 2867–2889 and
3327–3340; `../gtools/gtools/gui/app.py` 103–115. Offset 40 and speed units
are corroborated by `../Growtopia-Multibot-master/multi_bot/Packet/PacketTypes.h`
204–206 and `Bot/World/WorldInfo.cpp` 121–147. Multibot replaces MOVE origins,
whereas gtools explicitly treats MOVE as a target update; this implementation
uses gtools's preserving behavior. These sources are evidence, not a live
capture validating every NPC movement variant.

The ordinary punch transport is retained, supported by the authorized
`../GrowTrace/captures/trace-20261030-145534.log` 386–392 and gtools
`extension/auto_break.py` 658–698. A separate Neutron packet, continuous beam
rules, and same-tile aim semantics have not been verified. No successful live
ghost capture or live success rate is claimed. If capture still fails, an
authorized manual gun-shot/jar capture is needed to resolve those remaining
transport/geometry questions without inventing packet fields.

Validation for this change: Debug x64 application build EXIT 0; the rebuilt
GameTests suite reports **466 passed, 0 failed**, including **22 Ghost tests**.
The five new regressions cover movement interpolation/clamping, zero-speed
MOVE preservation, the offset-40 speed field, bulk signed parameters, and an
actual outgoing punch after a ghost anchor is more than five seconds old.
`git diff --check` passed. Executable: `build-vs/x64/Debug/Zephyr.exe`,
36,434,432 bytes, December 2 01:57:40 (UTC+8). Other suites and live gameplay
were not repeated for this change.

## December 2: operator-corrected lure and supported-jar strategy

The operator clarified that successful hunting requires shooting while pursuing
and pulling a ghost close **before** using a jar. The requested vertical order
is ghost, player, empty jar, solid block. The previous implementation placed an
unsupported jar immediately on reaching the ghost tile; its tests did not
represent that geometry.

The controller now searches supported jar sites, keeps shooting while moving
and luring, and only places after a successful outgoing shot and a close ghost
above the player's stance. The local close threshold is 48 pixels, with no more
than 16 pixels below the stance anchor; it is an implementation threshold, not
a verified game protocol constant. Placement rechecks the support. Pending jar
confirmation, arming and capture continue aimed shots with an independent shot
clock. Once a jar is placed the bot stays above it; a far escaped ghost is aimed
at within the ordinary reported punch reach until that jar expires. There is
never an extra jar retry from the same stale placement state.

Optional `pickupWorld` and `storageWorld` settings use `WORLD` or `WORLD|DOOR`
and persist per bot under `auto_ghost.pickup_world` / `storage_world`. Pickup
uses the shared `pickupMaterials` pathfinder/exact-UID selector for only the
missing gun, pack or empty jars; overlapping junk and already-owned gear are
excluded. The user need not specify a door if ordinary world access is enough.
Storage uses the existing protected drop/dialog flow for reward/seed deltas
observed during this hunt, preserving pre-existing inventory quantities. A
drop must be acknowledged by the inventory decrement before moving on. Trips,
restocking and deposits have bounded timeouts and cancellation; an unexpected
world change stops a transfer. Automatic trips use `warpForAutomation` so they
do not cancel their own task. No new transport/protocol fields are introduced.

This is the user's strategy implemented and checked locally. Live gun attraction,
beam geometry and a successful real capture still require live validation.

Final validation for the lure/supply change: Debug x64 application build EXIT0.
Rebuilt GameTests: **481 passed, 0 failed**, including **37 Ghost tests**.
Rebuilt UITests: **74 passed, 0 failed**, including wide/compact Ghost rendering.
Regressions include unsupported/lost support, lure-before-placement, moving aim,
pending-placement shooting, escaped ghosts, exact required-item UID selection,
restock timeout/cancellation, only-new-reward deposits with inventory ACK,
unconfirmed-drop suppression, WORLD|DOOR travel and return, unexpected worlds,
and two independent hunts with separate cancellation. The door travel test uses
the existing transport's uppercase join canonicalization. No real login or live
capture was performed. Other four test suites were not rerun for this change.
`git diff --check` passed for the changed tracked files. Artifact:
`build-vs/x64/Debug/Zephyr.exe`, 36,455,424 bytes, December2 12:19:35 (UTC+8).

## December 2: fractional NPC rendering and frame/receipt ordering

The operator reported that ghost movement in World View jumped while the real
client was smooth. `WorldCanvas::drawEntities` was still rendering raw NPC x/y
and truncating to whole tiles, despite hunting already using `Npc::positionAt`.
The renderer now takes an NPC snapshot, samples the monotonic clock after the
copy, and renders the same interpolated pixel position without integer tile
rounding. It creates no secondary animation cache or smoothing lag that would
put the displayed ghost behind the aim model.

A related ordering gap existed in the controller: a network receipt can be
newer than the application frame timestamp passed to `update`. Passing the
older timestamp to the strict `positionAt` function discarded that NPC for the
current update. Motion evaluation now samples the clock after the NPC snapshot
and uses the later of that time and the caller's timestamp. Action/deadline
clocks retain their existing semantics. The pure interpolation function still
rejects future anchors when called directly with an earlier timestamp.

The log at 12:31:56–12:31:59 records a jar request followed by no placement ACK,
16 sent shots and one out-of-range skip. Therefore the visual defect alone does
not establish why the real capture failed. Placement/miss logs now include the
player/jar/support coordinates and item, raw NPC anchor, destination, speed,
age and predicted position, without credentials or raw session packets. This
will let a subsequent authorized hunt distinguish model/geometry errors from
an unacknowledged placement. No successful live capture is claimed.

Validation: Debug x64 application build EXIT0. Rebuilt focused tests:
**38 Ghost tests and14 WorldCanvas renderer tests passed, 0 failed**. The new
renderer regression inspects actual ImGui NPC-circle vertices at fractional
positions, movement at different elapsed times, and destination clamping with
no sleeps. The new controller regression delivers an NPC receipt newer than
the caller's frame timestamp and verifies that targeting/shooting still starts.
Changed tracked files pass `git diff --check`. Artifact:
`build-vs/x64/Debug/Zephyr.exe`, 36,455,424 bytes, December2 12:41:29 (UTC+8).
The full suites were not repeated for this scoped rendering/timing change;
there was no live gameplay run.
