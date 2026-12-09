# The tutorial capture — 2026-10-30

A real retail client (5.61, protocol 227) signed in with a **fresh Google
account that had no Growtopia account behind it**, and ran the whole
"Welcome to Growtopia" tutorial through the GrowTrace MITM. This file is the
redacted analysis; the raw trace is `captures/trace-20261030-181823.log` and
holds live credentials, so it stays local (or is deleted) — never commit it.

- Session timeline (safe to read, hex dumps and credentials removed):
  `node Tools/redact-trace.mjs captures/trace-20261030-181823.log`, which writes
  `captures/session-20261030-181823.log`.
- The account name in the capture (`AnandaKhan`) was auto-derived from the
  Google account; the client was never asked to type a GrowID beyond that.

## Where a fresh account lands, and why

`action|enter_game` alone is enough. No `join_request` is sent by the client at
any point in the whole session, and `SendMapData` arrives anyway: the server
drops the account into **its own tutorial world, named after the account**
(`ANANDAKHAN`), with `FTUESetBeginingState` just before the map and a
`ShowStartFTUEPopup` "Welcome to Growtopia!" (Crazy Jim) just after. The server
also grants, unprompted:

| Packet | Item | Count |
| --- | --- | --- |
| `MODIFY_INVENTORY(13)` jc=1 | 9640 My First World Lock | 1 |
| `MODIFY_INVENTORY(13)` jc=1 | 15 Cave Background Seed | 2 |

A session that joins a normal world before finishing is kicked with "You must
complete the tutorial first!" (already handled since 2026-10-30). At the very
end of the tutorial the server sends `OnRequestWorldSelectMenu` and the console
line "Where would you like to go? (N online)" — the normal world-select menu.

## The questline, in the server's own words

Every task is confirmed by an `OnConsoleMessage` line:
`Congratulations, You have completed the task: `o<Title>``.` The titles, in
order, and what the captured client actually did:

| # | Title | What the client sent |
| --- | --- | --- |
| 0 | Lock the World | `TILE_CHANGE_REQ` item **9640** @43,22 + `STATE` 0xC30 value 9640 (place). The world then prints "`[ANANDAKHAN has been World Locked by <name>]`". |
| 1 | Punch Dirt Trees | fist (item **18**) on the dirt-tree tiles (foreground **3**); `STATE` 0xA20 follow-up. |
| 2 | Collect Dirt Block | walks over the drop (dirt **2**); "Collected 10 Dirt". |
| 3 | Build Dirt Blocks | places dirt **2** on empty tiles; `STATE` 0xC20 value 2. |
| 4 | Punch Dirt Blocks | fist on the placed dirt. |
| 5 | Collect Dirt Seeds | walks over drops (dirt seed **3**). |
| 6 | Plant Dirt Seeds | places seed **3** on empty tiles (`STATE` 0xC20 value 3). |
| 7 | Dig Down and Break Rock Blocks | digs **down** with the fist (~y22..y27) through dirt into rock (**10**). |
| 8 | Break Rocks to Collect Rock Seeds | keeps punching rock, walks over rock seed (**11**) drops. |
| 9 | Open Seed Diary | `action|wrench \|netid\|1` → WrenchMenu dialog → `dialog_return` `buttonClicked|seed_diary_customization` → server pushes `OnDialogRequestRML "show_seed_diary_ui"` → client sends `action|complete_seeddiary_tutorial`. |
| 10 | Break Cave Background to Collect Cave Background Seeds | punches cave background (**14**, a BACKGROUND item, foreground 0) and collects seed **15**. |
| 11 | Splice Rock and Cave Background Seeds | plants rock seed **11**, then cave seed **15** on the same tile once the Rock Tree is placed. The server confirms the task and records Sign. The capture shows another pair planted after this confirmation. |
| 12 | Dig Down and Break Lava Blocks | continues down to the lava band and punches lava (**4**); "New Item Discovered: Lava", collects lava seed (**5**). Dying in lava is how the client reached the door step below. |
| 13 | Discover 5 items! | the five discoveries above (Dirt, Rock, Cave Background, Lava, Sign) complete it. Auto Tutorial treats this as optional and does not wait for it before Set Home. |
| 14 | Set your World Lock as a Home | `action|on_use_door_tutorial` → the server starts the **Set Home** questline and freezes/respawns; `action|respawn`; wrench-click the lock tile (item **32** via `TILE_CHANGE_REQ`) → `LockEdit` dialog (`add_label_with_icon … 9640`) → `dialog_return` with `buttonClicked|set_as_home_world`. |

Then: `You have completed Welcome to Growtopia questline!` (after task 8),
`You have completed Set Home questline!` (after 14), and the world-select menu.
`action|quit_to_exit` occurs after the world-select menu in this capture.

`OnFtueButtonDataSet` also carries the active task name and its current/goal
counters. The capture shows **Build Dirt Blocks** with a goal of **10** and
**Punch Dirt Blocks** with a goal of **5**. A packet naming **Collect Dirt
Seeds** follows the completion of **Punch Dirt Blocks**.

## Wire forms worth pinning

`action|wrench` and both `dialog_return`s travel as `GENERIC_TEXT` (outer type
2, NUL-terminated); `complete_seeddiary_tutorial` and `on_use_door_tutorial`
too. Exact bodies:

```
action|wrench
|netid|1

action|dialog_return
dialog_name|popup
netID|1|
netID|1|
buttonClicked|seed_diary_customization
                                  <- blank line

action|complete_seeddiary_tutorial

action|dialog_return
dialog_name|lock_edit
tilex|43|
tiley|22|
buttonClicked|set_as_home_world
                                  <- blank line
checkbox_public|0
checkbox_disable_music|0
tempo|100
checkbox_disable_music_render|0
minimum_entry_level|1
```

A wrench click on a tile is `TILE_CHANGE_REQ` with **item 32** (the wrench),
which is how the LockEdit dialog opens — not an `action|wrench` text frame.

## Item ids (verified against `gtools/items.db`, v27)

| Id | Name | Id | Name |
| --- | --- | --- | --- |
| 2 | Dirt | 10 | Rock |
| 3 | Dirt Seed (also the dirt tree's foreground) | 11 | Rock Seed |
| 4 | Lava | 14 | Cave Background (background layer) |
| 5 | Lava Seed | 15 | Cave Background Seed |
| 18 | Fist | 20 | Sign (the splice result) |
| 32 | Wrench | 9640 | My First World Lock |

## What is NOT established

- **Whether every questline is required** before the server lets the account
  into normal worlds. This capture ran all of them (through Set Home) and then
  got the menu; no attempt was made to join a world mid-tutorial.
- **Whether the door use must be a real lava death.** The client sent
  `on_use_door_tutorial` when it respawned after dying; whether the server
  accepts that verb on its own is unverified.
- The track frames (`305_ftueworld step|N`, `301_LOCK_WORLD`,
  `af_tutorial_completion`) are client analytics. Nothing requires a bot to
  send them, and Zephyr does not.

The implementation built from this capture is `Bot/Automation/TutorialTask`,
behind the per-bot **Auto Tutorial** switch; see the `AGENTS.md` block "Finished
as of 2026-10-30g".
