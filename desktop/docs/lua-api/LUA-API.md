# Zephyr Scripting API — Lua

Scripting reference for Zephyr bots. Scripts are plain Lua files with full
access to the bot fleet, the world model, automation, and the item catalogue.

---

## Getting started

- Scripts are `.lua` files placed in the **`scripts/` folder beside `Zephyr.exe`**.
- Open the **Executor** page to browse, run, stop, and edit scripts. Hot reload picks up saved changes while a script runs.
- A script is bound to a bot (the one selected when it starts, or the bot you pass). `getBots()` reaches the whole fleet.
- A script error is printed to the console and the script stops.

```lua
-- scripts/hello.lua
print("Zephyr " .. zephyrVersion())

local bot = getBot()
print(bot.name, bot.status)
```

## Script model

- One cooperative body per script: `sleep(ms)` **yields** the script, so the window keeps drawing. Never busy-wait.
- Timers: `after(ms, fn)` fires once; `every(ms, fn)` repeats. Both return a handle for `stopTimer(handle)`.
- Long walks yield too: `bot:findPath(x, y)` suspends the script until the bot arrives.
- Event handlers run serialized with the script body.

```lua
every(5000, function()
    if bot.status == BotStatus.online then
        bot:say("heartbeat")
    end
end)
```

---

## Getting bots

| Call | Result |
| --- | --- |
| `getBot([nameOrId])` | A bot object. No argument = the script's own bot |
| `getBots()` | Array of every bot |
| `getBotId()` | Id of the bound bot, or `0` |
| `addBot{ name=, ltoken= }` | Create a bot from a token. `ltoken` may be spelled `token` or `secret`. Returns the bot object, or `nil, error` |
| `addBot{ name=, password= }` | Create a bot that signs in with GrowID + password |
| `addBot("name", "password")` | Positional GrowID and password form. Returns the bot object, or `nil, error`. |
| `removeBot([name])` | Remove a bot (the bound one when unnamed). Returns boolean |
| `getUsername()` | Bound bot's name, or `""` |

`addBot` accepts full token lines (`token|mac|rid|wk|platform` shapes and a
leading `@name` segment are understood). A created bot is **not** logged in —
call `bot:connect()` or press Start.

```lua
local bot = addBot{ name = "worker1", secret = "token|mac|rid|wk" }
if bot then
    bot:connect()
end
```

---

## Events

Subscribe with `listen(name, fn)`, or define a global handler
(`function onChat(player, message)`) — no subscription needed.

```lua
listen("chat", function(e)
    print(e.name .. ": " .. e.text)
end)

unlisten("chat")     -- drop one event's listeners
unlisten()           -- drop all of this script's listeners
```

| Event | Aliases | Global handler | Payload |
| --- | --- | --- | --- |
| `packet` | — | `onPacket` | `direction`, `net_id`, `type_name`, `size`, `summary` |
| `world_enter` | `onWorldJoin`, `world_join` | `onWorldJoin` | `name`, `width`, `height` |
| `world_leave` | `onWorldLeave` | `onWorldLeave` | `name` |
| `bot_connect` | `onConnect`, `connect` | `onConnect` | `bot`, `server` |
| `bot_disconnect` | `onDisconnect`, `disconnect` | `onDisconnect` | `bot`, `reason`, `detail` |
| `console` | `onConsole` | `onConsole` | `severity`, `message` |
| `player_join` | `onPlayerJoin` | `onPlayerJoin` | `name`, `netId`, `x`, `y` |
| `player_leave` | `onPlayerLeave` | `onPlayerLeave` | `name`, `netId` |
| `chat` | `game_message` | `onChat(player, message)` | `name`, `text` |
| `tile_change` | `onTileChange` | `onTileChange` | `x`, `y`, `foreground`, `background` |
| `dialog` | `onDialog` | `onDialog` | `name`, `text`, `buttons` (`id:label, ...`) |
| `tick` | — | none | `now` (uptime ms) |

Registry verbs: `listeners()`, `addEvent(name)`, `removeEvent(name)`,
`removeEvents()` (clear all), `listenEvents(secs)` (returns the interval in
milliseconds), `unlistenEvents()`.

`onLogin` is not an event — there is nothing to fire it from, and subscribing
to it is rejected loudly.

---

## Utility globals

| Call | Result |
| --- | --- |
| `log(level, message)` | Log at `info` / `warn` / `error`, … into the console |
| `print(...)` | Tab-joined arguments at `info` |
| `sleep(ms)` | Yield the script body |
| `zephyrVersion()` | Version string |
| `now()` | Monotonic milliseconds (not Unix time) |
| `removeColor(text)` | Strip Growtopia colour codes |
| `runThread(fn, ...)` | Runs `fn(...)` inline, in this script |
| `getProxyManager()` | `{ mode = "socks5" \| "none", label = <connection path> }` |
| `clearConsole()` | Empty the bound bot's log ring |

Enum tables (name → string): `Platform`, `BotStatus`, `Proxy`, `VariantType`,
`Event`, `StorageType` (`seed = 1`, `pack = 2`).

---

# The bot object

A bot answers **methods** (`bot:say(...)`) and **properties** (`bot.name`).
Method names win over fields. You may store your own fields on the object.

## Properties

| Property | Meaning |
| --- | --- |
| `name`, `growid` / `username` | Labels and the account's GrowID |
| `status` | `offline` \| `connecting` \| `online` \| `error` \| `suspended` (compare with `BotStatus.online`) |
| `world` | Current world name, `""` when none |
| `netid` / `netId` | Local player net id |
| `x`, `y` | Tile position |
| `ping` | Milliseconds (0 = not measured) |
| `gem_count` | Gem balance as reported by the server |
| `auto_farm` | Read: is the farm task queued? |
| `auto_collect` | Read/write: the farm's AutoCollect filter |
| `collect_range` | Read/write: collect radius, `1..5` |
| `auto_reconnect` | Read/write: automatic reconnect |
| `pnb_punch_ms`, `pnb_place_ms` | Read/write: PnB pacing, clamped `10..60000` |
| `level` | Always `nil` (not tracked) |

`bot:state()` returns the exact engine state (`connected`, `in world`,
`entering world`, …) when the five-word `status` is not enough.

## Session

| Method | Result |
| --- | --- |
| `bot:connect()` | Start / log in (respects the login gate) |
| `bot:disconnect()` | Stop the session |

## Movement & pathfinding

| Method | Result |
| --- | --- |
| `bot:move(dx, dy)` | One tile by offset |
| `bot:moveTile(x, y)` | One tile, absolute |
| `bot:moveTo(x, y)` | One tile by offset (alias) |
| `bot:moveLeft()` / `moveRight()` / `moveUp()` / `moveDown()` | One tile in that direction |
| `bot:walkTo(x, y)` | Pathfind (8-direction search) |
| `bot:findPath(x, y)` | Pathfind **and walk**; yields until arrival. Returns `true`, or `false, message` |
| `bot:getPath(x, y)` | Read-only: the route as `{x, y}` steps, or `nil` |
| `bot:setDirection(dir)` / `bot:face(dir)` | Facing |
| `bot:isInTile(x, y)` / `bot:isInWorld(name)` | Position checks |

`findPath` **walks**; `getPath` only computes. They are not aliases.

## Worlds

| Method | Result |
| --- | --- |
| `bot:warp("WORLD")` | Enter a world (paced, cancels automation) |
| `bot:join("WORLD")` | Raw join request |
| `bot:leaveWorld()` | Exit to the world-select menu |
| `bot:respawn()` | Respawn |
| `bot:getWorld()` | The world object, or `nil` |

## Actions

| Method | Result |
| --- | --- |
| `bot:punch(x, y)` / `bot:hit(x, y)` | Fist / held item |
| `bot:place(x, y, itemId)` | Place a block |
| `bot:wrench(x, y)` | Wrench a tile |
| `bot:wrenchPlayer(netId)` | Wrench a player |
| `bot:drop(itemId[, count])` / `bot:fastDrop(itemId[, count])` | Drop the specified quantity in the current world. Omitting the count or passing 0 selects the current bag count. |
| `bot:trash(itemId[, count])` / `bot:fastTrash(itemId[, count])` | Permanently delete the specified quantity. Omitting the count or passing 0 selects the current bag count. |
| `bot:wear(itemId[, slot])` / `bot:use(itemId)` | Wear clothing |
| `bot:unwear(itemId)` | Remove a worn item |
| `bot:buy("item_pack")` | Buy from a store pack |
| `bot:collectObject(x, y, uid)` / `bot:collect(x, y, uid)` | Pick up a dropped item |
| `bot:activate(...)` / `bot:active(...)` | Object activation spellings |
| `bot:say("text")` | Chat (max 200 chars, paced) |
| `bot:dialogReturn(name[, fields])` | Answer an `OnDialogRequest` |

Drop and Trash send a request and wait for the matching server dialog before
sending the confirmation. A successful call means the request was sent. Wait for
the bag to update before requesting another item action.

Dialog example:

```lua
function onDialog(e)
    if e.name == "popup" and string.find(e.buttons, "acceptlock", 1, true) then
        bot:dialogReturn("popup", "netID|12|\nbuttonClicked|acceptlock")
    end
end
```

Use `dialogReturn` for custom dialogs. Dialog names may only contain printable
characters other than `|`.

## Automation settings

| Call | Result |
| --- | --- |
| `bot:autofarm(true)` | **Start** the farm task (requires the bot in a world) |
| `bot:autofarm(false)` | Stop it (success even if nothing ran) |
| `bot:autocollect(bool)` / `bot.auto_collect = b` | The farm's AutoCollect filter; a running farm re-reads it |
| `bot.collect_range = n` | Collect radius, `1..5`, refused outside |
| `bot.auto_reconnect = b` | Automatic reconnect |
| `bot.pnb_punch_ms = n` / `bot.pnb_place_ms = n` | PnB pacing floors, `10..60000`, persisted |

```lua
bot.auto_collect = true
bot.collect_range = 3
bot:autofarm(true)
```

## Per-bot pacing

| Method | Range |
| --- | --- |
| `bot:walkms(ms)` | 0..3000 |
| `bot:tilems(ms)` | 0..2000 |
| `bot:chatms(ms)` | 0..5000 |
| `bot:dropms(ms)` | 0..2000 (drop/wear clock) |
| `bot:warpms(ms)` | 0..30000 |
| `bot:jitterms(ms)` | 0..2000 |
| `bot:pacing()` | Read back: `{ walk_ms=, tile_ms=, chat_ms=, inventory_ms=, warp_ms=, jitter_ms= }` |

Out-of-range values return `false, message` (refused, not clamped). All
settings persist with the bot.

## Raw packets

| Method | Result |
| --- | --- |
| `bot:sendPacket(type, text)` | Generic text frame on a net id |
| `bot:sendPacketText(netId, text)` | Same, explicit net id |
| `bot:sendRaw(packetTable)` | A `GameUpdatePacket.new()` table |

## Information methods

`getInventory()`, `getLog()`, `getConsole()`, `getLogin()`, `getProxy()`,
`getPlaytime()`, `getAge()`, `getActiveTime()`, `getSignal()`, `getCaptcha()`,
`getPing()`, `getX()`, `getY()`, `isWearing(itemId)`, `setSkin(1..6)`,
`setCountry()`, `setMac()`, `setRid()`, `updateBot()`, `runScript()`,
`stopScript()`.

| Call | Behaviour |
| --- | --- |
| `bot:getSignal()` | Local Geiger reading `{ x, y, type, timestamp_ms }`, or `nil` before a reading in the current world. Coordinates are tiles, and the timestamp is monotonic. |
| `bot:getCaptcha()` | Returns `nil` |
| `bot:runScript(content)` | Returns `false` — one body per script; use a separate script file |
| `bot:stopScript()` | Does nothing; a script stops by returning |
| `bot:getLogin()` | Reports empty `mac`/`rid` |
| `bot:setMac()` / `setRid()` / `setCountry()` / `updateBot()` | Accepted, change nothing |
| `bot:setSkin(1..6)` | Validated and applied on the next reconnect |

---

## World & tiles

| Call | Result |
| --- | --- |
| `getWorld()` | The bound bot's world object, or `nil` |
| `getTile(x, y)` | Tile table, or `nil` |
| `getTiles()` / `getTilesSafe()` | Every loaded tile |
| `getObjects()` / `getObject(uid)` | Dropped items |
| `getPlayers()` | Players in the world |
| `getNPCs()` / `getNPC(id)` | NPCs |
| `isWalkable(x, y)` | Boolean |
| `findItem(name)` | Item id, or `nil` |
| `findPath(sx, sy, tx, ty)` | Route as steps, or `nil` |

**World object** — fields `name`, `x`/`width`, `y`/`height`, `tile_count`,
`version`, `objects`, `players`, `npcs`, `tiles`, `public`; methods `getTile`,
`getTiles`, `getTilesSafe`, `getObject`, `getObjects`, `getPlayer(key)`,
`getPlayers`, `getNPC(key)`, `getNPCs`, `getLocal`, `getTileParent`,
`isValidPosition`, `hasAccess`, `hasAdventure()` (always `false`),
`getAdventures()` (empty).

**Tile** — fields `fg`/`foreground`, `bg`/`background`, `flags`, `parent`
(a tile index), `object` (extra-data kind), `foreground_name`; methods
`hasExtra()`, `getExtra()`, `canHarvest()` (true for seed data), `hasFlag(f)`,
`getParent()`.

**Dropped object** — `id`, `count`, `flags`, `oid`, `x`, `y` (world pixels).
**NPC** — `type`, `id`, `x`, `y`, `destx`, `desty`, `var`, `unk`.

## Players

| Call | Result |
| --- | --- |
| `getLocal()` | The local player table |
| `getPlayer(idOrName)` | A player, or `nil` |
| `getPlayers()` | Every player in the world |
| `getPlayerCount()` | How many |
| `findPlayer(name)` | A player, or `nil` |
| `itemName(id)` | Item name, or `item#<id>` |

Player fields: `id`, `netid`, `name`, `country`, `userid`, `x`, `y`, `posx`,
`posy`, `direction`, `isLocalPlayer`, `state`, `local`.

## Inventory & items

| Call | Result |
| --- | --- |
| `getInventory()` | Inventory handle, or `nil` |
| `getItem(id)` | `{ id, name, category, slot, count }`, or `nil` |
| `getItemCount(id)` | Total stack count across slots |
| `getItems()` | Array of `{ slot, id, name }` |
| `selectItem(id)` | Put an item in the active slot |
| `searchItems(query)` | Up to 64 matching item ids |
| `getInfo(idOrName)` | An item record, or `nil` |
| `getInfos()` | Every known item record |

Item ids are **numbers**. `getInfo("242")` and `getInfo(242)` agree — a numeric
string is an id, not a name. `getInfo`/`getInfos` work even without a bound bot.

Inventory handle: `used()`, `free()`, `getItem(id)`, `getItems()`,
`getItemCount(id)`, `findItem(id)`, `canCollect(id)`; fields `itemcount`,
`slotcount`, `version`, `items`.

## Packets (global)

| Call | Result |
| --- | --- |
| `sendPacket(netId, fields)` | Send a key→value table as a variant list |
| `sendAction(kind, x, y[, itemId])` | `kind` = `punch` \| `place` \| `walk` \| `drop` |
| `packetStats()` | `(sent, received)` |
| `packetNames()` | Array of `{ id, name }` — read net ids from here, never guess |

## Protocol classes

| Class | Usage |
| --- | --- |
| `Vector2.new(x, y)` / `Vector3.new(x, y, z)` | Vector values |
| `variant(...)` | `set`, `reset`, `getType`, `getString`, `getInt`, `getFloat`, `getVector2`, `getVector3`, `print`, `toString` |
| `variantlist(...)` | `get`, `append`, `print` |
| `GameUpdatePacket.new()` | Mutable packet table for `bot:sendRaw` |
| `RTVAR.new([str])` | `params`, `append`, `contains`, `size`, `get`, `getInt`, `getLong`, `erase`, `dump`, `parse` |

---

## Rotation world manager

```lua
local wm = getWorldManager()
wm.addFarm("FARM1")
wm.addFarm("FARM2", 2)
wm.removeFarm("FARM1")
wm.addStorage("STORAGE", StorageType.seed, 3)
wm.removeStorage("STORAGE", StorageType.seed)
wm.selectAll()
wm.apply()
```

| Method | Result |
| --- | --- |
| `wm.addFarm(world[, blockId])` | Add a farm world to the rotation |
| `wm.removeFarm(world)` | Remove it |
| `wm.addStorage(world, StorageType.seed[, seedId])` | Set the seed-storage world |
| `wm.removeStorage(world, type)` | Clear it |
| `wm.selectAll()` | Select every world in the rotation |
| `wm.apply()` | Apply the plan |

`wm.worlds` lists the rotation. Farm entries carry the world and block id; the
storage entry is the seed-storage world.

## Webhooks

```lua
local hook = Webhook.new("https://discord.com/api/webhooks/...")
hook.username = "Zephyr"
hook.avatar_url = "https://example.com/avatar.png"
hook.content = "farm finished"
hook:send()
```

`Webhook.new(url)` returns a sender with `username`, `avatar_url` and
`content` fields; `send()` posts them as JSON in the background — the script
never blocks. Embeds, files and threads are ignored.

---

## HTTP & files

| Call | Result |
| --- | --- |
| `http.get(url)` | Background request; returns `true` when dispatched |
| `http.post(url, body)` | Background request; `body` is sent as JSON |
| `file.read(path)` | File contents, or `nil, reason` |
| `file.write(path, content)` | `true`, or `false, reason` |
| `read(path)` / `write(path, content)` | Same doors, shorter names |

```lua
file.write("out/log.txt", "session ok\n")
local notes = file.read("data/notes.txt")
```

File access is confined to the **scripts folder**: a path that escapes it
(`../`) is refused, not trimmed. Requests run in the background — the script
continues while the network works.

## Timers

```lua
local h = after(10000, function()
    print("ten seconds")
end)

local r = every(1000, function()
    print("tick")
end)

stopTimer(r)
sleep(500)
```

## Errors

A script error is reported to the console and log, and the script stops. Codes:
`LUA_RUNTIME_ERROR`, `LUA_SCRIPT_NOT_FOUND`, `LUA_SCRIPT_EXISTS`,
`LUA_SYNTAX_ERROR`, `LUA_TIMEOUT`, `LUA_SANDBOX_VIOLATION`, `LUA_MODULE_ERROR`,
`LUA_SCRIPT_NOT_RUNNING`.

## Full bot method index

`connect`, `disconnect`, `move`, `moveTile`, `moveTo`, `moveLeft`,
`moveRight`, `moveUp`, `moveDown`, `isInWorld`, `walkTo`, `punch`, `hit`,
`wrench`, `wrenchPlayer`, `place`, `drop`, `fastDrop`, `trash`, `fastTrash`,
`wear`, `use`, `unwear`, `buy`, `activate`, `active`, `enter`, `retrieve`,
`respawn`, `setDirection`, `face`, `isInTile`, `getPath`, `findPath`,
`findWorldPath`, `getWorld`, `getInventory`, `getLog`, `getConsole`,
`getLogin`, `getProxy`, `getPlaytime`, `getAge`, `getActiveTime`, `getSignal`,
`getCaptcha`, `setSkin`, `setCountry`, `setMac`, `setRid`, `updateBot`,
`runScript`, `stopScript`, `getPing`, `isWearing`, `collectObject`, `collect`,
`clearConsole`, `sendPacket`, `sendPacketText`, `sendRaw`, `say`, `join`,
`warp`, `leaveWorld`, `state`, `x`, `y`, `name`, `ping`, `getX`, `getY`,
`walkms`, `tilems`, `chatms`, `dropms`, `warpms`, `jitterms`, `pacing`,
`autofarm`, `autocollect`, `dialogReturn`.
