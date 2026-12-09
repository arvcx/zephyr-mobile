# Scripting

## Farm rotation

Each bot has a native **Automation → Rotation** page. Enter farm worlds in order
(optionally `WORLD:DOOR`), a seed item ID, and optional home and seed-storage
worlds. Start runs the built-in rotation task; Stop cancels it. The task warps
between farms, harvests and replants, can collect nearby drops, stores seeds
above the configured reserve, and runs place-and-break at home when a block ID
and home world are set. The configuration is saved per bot. The bot must be
online to start from the UI or Zephyr API.

Zephyr's Lua API uses an explicit plan and returns a status from each call:

```lua
local bot = getBot()
local ok, err = zephyr.rotation.configure(bot, {
    farms = { "FARMONE:DOOR", "FARMTWO" },
    seedId = 4585,
    home = "MYHOME",
    blockId = 4584,
    seedStorage = "SEEDSTORE",
    farmSeconds = 180,
    homeSeconds = 60,
    seedDropAmount = 150,
})
if ok then ok, err = zephyr.rotation.start(bot) end
if not ok then log("error", tostring(err)) end
-- zephyr.rotation.stop(bot)
```

`bot:rotate(true|false)` is a short form for start and stop. The Lucifer
adapter accepts `getWorldManager():addFarm(...)`, seed `addStorage(...)`,
`selectAll()`, `apply()` and `bot.rotation.enabled/status` used by the core of
the referenced rotation script. It maps these to the same per-bot plan. This
is a compatibility subset, not a complete Lucifer runtime: pack storage,
auto-buy, wearables, webhook notifications and all Lucifer rotation settings
are not implemented. Lucifer scripts that use those features need changes.
The script's `pnb_in_home` setting needs a home world configured in Zephyr.

References: [Lucifer rotation script](https://github.com/shizukadev/rotation-script-shizukadev),
[Lucifer API docs](https://github.com/Seoul-Hub/Lucifer-Docs),
[Growtopia client dump](https://github.com/SeraphimTeam/growtopia-1).

Zephyr embeds Lua 5.4. Each script gets its own `lua_State`, its own cooperative
coroutine and its own copy of the API, so two scripts cannot corrupt each other's
globals.

## Where scripts live

`<exe dir>/scripts`. The folder is created on start. It is next to the executable
rather than under `%LOCALAPPDATA%\Zephyr`, so dropping Zephyr in a folder gives
you a `scripts/` folder beside it. If the executable directory cannot be
resolved, the storage root is the fallback.

The old `%LOCALAPPDATA%\Zephyr\scripts` folder is **not** migrated
automatically. Move the `.lua` files yourself.

## Running a script

The command line is gone. There is no `--headless` and no `--exec`; start the
GUI and use the **Scripts** page, or type into the Console page:

```
script list
script run <name>
script stop <name>
script reload <name>
```

A script runs when the page or the command says so. There is no "run every
script at startup" key: the scheduler is a button and a command, so a script
never starts behind the user's back.

A script **stops by itself when it is finished**: once its chunk returns and it
has nothing left waiting — no `sleep()` it is suspended in, no `listen()` or
`onXxx` handler, no live `after()`/`every()` timer — the Executor shows `stopped`
and the button goes back to *Run*. The example below loops forever, so it stays
`running` until you press Stop.

```lua
local bot = getBot()          -- no argument: the bot this script is attached to
if not bot then
    log("error", "this script has no bot")
    return
end

bot:say("hello")

while true do
    sleep(200)
    if bot.status ~= "online" then
        bot:connect()
    end
end
```

## Scheduler

Scripts do not own a thread. The script body runs as a coroutine and is resumed in
slices:

- `while true do ... end` yields instead of hanging the process.
- `sleep(ms)` yields for the requested duration. It only works in the script
  body: inside a `listen()` callback or a global handler there is no coroutine to
  yield, so the delay is **skipped** and a warning is logged. Do not sleep in a
  callback.
- With the instruction hook enabled, the script body can yield between frame
  slices. Calls to `sleep` and the wait APIs reset the instruction budget for
  the next run of Lua code. A tight loop still fails when it exhausts
  `scripts.instruction_budget` (default `2000000`; `0` disables the hook).
- Event and timer callbacks have their own instruction budgets. Keep them short
  and let the script body handle work that waits. Stop clears pending timers,
  event listeners, and any suspended body.
- Executor **Run** executes the text currently in the editor. **Save** writes
  it to disk. When hot reload is active, a file edit with a syntax error leaves
  the current version running and reports the error in Executor.

`after()`/`every()` timers fire from the same frame loop, so they are also not a
second thread.

## Sandboxing

Every state is built by removing the parts of the standard library a bot script
has no business touching:

```
io  os  package  loadfile  dofile  load  loadstring  require  collectgarbage
debug  rawequal  rawget  rawset  rawlen  setmetatable  getmetatable  module
string.dump  next
```

`coroutine` stays. `print` and `log` are always present. There is no `console`
table — `console.log` does not exist, use the global `log`/`print`.

Memory is bounded by a custom allocator: the default limit is 64 MB, set in
`LuaRuntime.hpp` (`memoryLimitKb`) and **not** a config key. Lua turns a refusal
into its own out-of-memory error.

Two boundaries are honest about what they cover:

| Thing | Boundary | Where |
| --- | --- | --- |
| `file.read` / `file.write` | Path must stay under the script root; anything that escapes it is refused | `HttpAPI.cpp` |
| `http.get` / `http.post` | Nothing runs while the script is suspended: the request is handed to the task pool and only the *submission* result is returned | `HttpAPI.cpp` |

## Events

An event reaches a script in one of two ways: a `listen()` subscription, or a
global function the script defines with the reference name — `function
onChat(player, message)` — which needs no subscription at all, and is how a
GTBot-JS script is written.

```lua
local live = true
listen("chat", function(event)
    log("info", event.name .. ": " .. event.text)
end)

unlisten("chat")        -- drop the listeners for one event
unlisten()              -- drop every listener this script registered

-- The same event as a global handler:
function onChat(player, message)
    log("info", player.name .. ": " .. message)
end
```

`listen(name, fn)` returns nothing. `listeners()` returns a table of event name to
listener **count**, not handles — there is no per-listener cancel handle; cancel
by event name.

Every payload value is a string, including numbers. The event name also rides in
the table as `type`.

| Event | Aliases | Global handler | Payload |
| --- | --- | --- | --- |
| `packet` | `onPacket` | `onPacket` | `direction`, `net_id`, `type_name`, `size`, `summary` |
| `world_enter` | `onWorldJoin`, `world_join` | `onWorldJoin` | `name`, `width`, `height` (width/height on enter only) |
| `world_leave` | `onWorldLeave` | `onWorldLeave` | `name` |
| `bot_connect` | `onConnect`, `connect` | `onConnect` | `bot`, `server` |
| `bot_disconnect` | `onDisconnect`, `disconnect` | `onDisconnect` | `bot`, `reason` (machine token, e.g. `ServerClosed`), `detail` (may be absent) |
| `console` | `onConsole` | `onConsole` | `severity`, `message` |
| `player_join` | `onPlayerJoin` | `onPlayerJoin` | `name`, `netId`, `x`, `y` |
| `player_leave` | `onPlayerLeave` | `onPlayerLeave` | `name`, `netId` |
| `chat` | `onChat`, `game_message` | `onChat(player, message)` | `name`, `text`; the text is also the second argument |
| `tile_change` | `onTileChange` | `onTileChange` | `x`, `y`, `foreground`, `background` |
| `dialog` | `onDialog` | `onDialog` | `name`, `text`, `buttons` (`id:label`, comma separated) |
| `tick` | — | none | `now` (uptime ms) |

Event handlers run on whichever thread published the event, serialised against
the script's own scheduler by a per-script execution lock. They are called
through `pcall`: a `listen()` callback that throws is reported and then
**disabled**, while a global handler that throws is reported and left in place,
because the script defined it.

`onLogin` is not an event. There is no authenticated event to fire it from, so
`listen("onLogin")` is rejected rather than subscribing to something that never
runs. `tick` has no global handler — a per-frame callback would have to be cheap
enough to be worth it, and no reference dispatches one.

## API

### Utility globals

| Function | Result |
| --- | --- |
| `log(level, message)` | Log at an explicit level (`info`, `warn`, `error`, …) and publish to the console buffer |
| `print(...)` | Tab-joined arguments, logged at `info` |
| `sleep(ms)` | Yield the script body; ignored with a warning elsewhere |
| `zephyrVersion()` | The running Zephyr version string |
| `now()` | A monotonic millisecond clock, **not** Unix seconds |
| `getBotId()` | Id of the bot this script is attached to, or `0` |
| `addBot{ name=, ltoken=\|token=\|secret= }` | Create a bot from an ltoken. Returns the new bot object (`bot.id` is its id), or `nil, error` |
| `addBot{ name=, password= }` | Create a bot that signs in with a Grow ID and password. Same return |
| `addBot("name")`, `addBot("name", "token")` | The string spellings, forwarded to the same code path |
| `removeBot([name])` | Remove a bot (the script's own when no name is given). Returns a boolean |
| `read(path)` / `write(path, content)` | `file.read` / `file.write` under their Lucifer names. Same sandbox: a path outside the script directory is refused |
| `getUsername()` | The name of the bot this script is attached to, or `""` |
| `removeColor(text)` | Strip Growtopia colour codes |
| `runThread(fn, ...)` | Inline `fn(...)`; there is no second thread to run it on |
| `getProxyManager()` | `{ mode = "socks5"\|"none", label = <real connection path> }` |
| `after(ms, fn)` / `every(ms, fn)` | One-shot / repeating timer. Returns a handle |
| `stopTimer(handle)` | Cancel a timer |
| `clearConsole()` | Empty the bound bot's log ring |

`addBot` takes a table. The ltoken may be spelled `ltoken`, `token` or `secret`
— the token lists in circulation use all three for the same field. `details.token`
may also be a full SylphieJS/Tempo token line
(`public_key|token|mac|rid|hash|platform`), and a leading `@name` segment is
skipped. `name` keys the stored token; when it is blank the token's own segment
is used.

The bot is added to the fleet immediately, so it appears in the Bots page and is
saved with the rest on exit; it is **not** logged in by `addBot`. Call
`bot:connect()` on the returned object (or press Start) to spend the login. A
token importer therefore looks like:

```lua
local bot = addBot({ name = "worker1", secret = "token|mac|rid" })
if bot then bot:connect() end
```

Enum tables are plain name → string, so `Platform.macos == "macos"` holds:
`Platform`, `BotStatus`, `Proxy`, `VariantType`, `Event`.

### Bots

`getBot([nameOrId])` returns a bot — with no argument it returns the script's own
bot, and any argument other than a known name falls back to that same bot.
`getBots()` returns every bot the manager owns.

The global **`bot`** is the same object `getBot()` hands out, for the scripts
that use it directly. It is a proxy, not a copy: the bot a script is bound to
can change while the script runs, and the proxy resolves the current one on
every read. A script with no bot bound reads `nil` from it rather than dying.

A bot object answers both methods (`bot:say(...)`) and properties (`bot.name`).

**A property wins over a method of the same name.** `bot.x` is the tile the bot
stands on — a number you can do arithmetic on — not the function that answers
it; `bot:getX()` is the method spelling and still works. The same goes for
`bot.y` / `bot:getY()`, `bot.name` and `bot.ping` / `bot:getPing()`. This is
what the reference clients do: they push these as plain fields. Reading them
the other way round was a live bug (`bot.x + 1` died with "attempt to perform
arithmetic on a function value").

A script may set its own fields on the bot object; they are stored in a side
table and do not error.

**Properties:** `name`, `growid`/`username`, `status`, `world`, `netid`/`netId`,
`x`, `y`, `ping`, `gem_count`, `auto_collect`, `collect_range`, `auto_farm`,
`auto_reconnect`, `pnb_punch_ms`, `pnb_place_ms`, and `level` (always `nil` — not tracked).

`bot.status` answers the SylphieJS/Lucifer vocabulary — `offline`, `connecting`,
`online`, `error`, `suspended` — so `bot.status == BotStatus.online` is the test
those scripts write. `bot:state()` keeps the engine's exact state name
(`created`, `in world`, `entering world`, …) for anything that needs it.

`bot:findPath(x, y)` walks the bot to that tile and returns `true` only once it
has arrived (or already stood there), `false, message` otherwise. The call
yields the script while the walk runs, so the window keeps drawing. It is
Lucifer's movement primitive; `bot:getPath(x, y)` is the read-only form and
returns the route as an array of `{x, y}` steps, or `nil`.

`bot:snapshot()` returns `id`, `state`, `online`, `world`, `x`, `y`, and
`inventory_ready`, or `nil, message` if the bot is gone. The state uses the
same names as `bot:state()`. World is empty when no map is loaded.

`bot:waitForWorld(name, timeoutMs)` and `bot:waitForInventory(timeoutMs)`
return `true` when ready or `false, message` on timeout or missing bot.
Use an empty world name to accept any world. The timeout defaults to 10000 ms,
accepts 0–30000 ms, and 0 checks immediately. Call waits from the script body
so Executor can resume them across frames.

```lua
local bot = getBot()
if not bot then return end

listen("world_leave", function(event)
    print("Left world:", event.name)
end)

local ready, why = bot:waitForWorld("", 10000)
if not ready then print(why); return end
local before = bot:snapshot()
ready, why = bot:waitForInventory()
if not ready then print(why); return end

local current = bot:snapshot()
if not current or current.world ~= before.world then return end
print("Dirt in inventory:", getItemCount(2))
local x, y = current.x, current.y
if isWalkable(x + 1, y) then
    local arrived, errorMessage = bot:findPath(x + 1, y)
    if not arrived then print(errorMessage) end
end
```

`bot.auto_reconnect = true|false` writes the bot's own reconnect flag and the
live connection's copy, and persists in `bots.json` like the other settings.

`bot.pnb_punch_ms` / `bot.pnb_place_ms` (writable, clamped 10..60000) are the
place-and-break loop's pacing floors, in milliseconds between two punches and
between two placements. They persist in `bots.json` and are read when the
`place-break` preset is built, like the PnB card's sliders.

**Per-bot settings from Lua.** `bot:walkms(500)` (also `tilems`, `chatms`,
`dropms` — the drop/wear clock, `warpms`, `jitterms`) is the same per-bot pacing
the Automation tab's sliders edit: it changes the bot's live pacer and persists
in `bots.json` like the sliders do. The ranges are the sliders' own (walk 0..3000,
tile 0..2000, chat 0..5000, drop 0..2000, warp 0..30000, jitter 0..2000 ms); a
value outside is refused (returns `false, message`) rather than clamped.
`bot:pacing()` reads the settings back as a table with the config's own keys
(`walk_ms`, `tile_ms`, `chat_ms`, `inventory_ms`, `warp_ms`, `jitter_ms`).

`bot:autofarm(true|false)` is the AutoFarm card's **Enabled** switch — a real
task toggle: on it queues the composite `auto-farm` task (needs a world; the
refusal names that), off it cancels the one that runs. `bot.auto_farm` reads
whether the task is in the queue, exactly what the card's switch reads. Disabling
when nothing runs reports success, because that was the state the call asked
for. `bot:autocollect(bool)` and `bot.auto_collect` write the farm's AutoCollect
filter (the running farm re-reads it every tick), and `bot.collect_range = n`
(1..5, refused outside) and `bot.collect_range` take the collect radius. Both
writes persist like the sliders.

**Methods:** `connect`, `disconnect`, `move`, `moveTile`, `moveTo`,
`moveLeft`/`moveRight`/`moveUp`/`moveDown`, `isInWorld`, `walkTo`, `punch`,
`hit`, `wrench`, `wrenchPlayer`, `place`, `drop`, `fastDrop`, `trash`,
`fastTrash`, `wear`, `use`, `unwear`, `buy`, `activate`, `active`, `enter`,
`retrieve`, `respawn`, `setDirection`, `face`, `isInTile`, `getPath`,
`findPath`, `findWorldPath`, `getWorld`, `getInventory`, `getLog`, `getConsole`,
`getLogin`, `getProxy`, `getPlaytime`, `getAge`, `getActiveTime`, `getSignal`,
`getCaptcha`, `setSkin`, `setCountry`, `setMac`, `setRid`, `updateBot`,
`runScript`, `stopScript`, `getPing`, `isWearing`, `collectObject`, `collect`,
`clearConsole`, `sendPacket`, `sendPacketText`, `sendRaw`, `say`, `join`,
`warp`, `leaveWorld`, `state`, `x`, `y`, `name`, `ping`, `getX`, `getY`,
`walkms`, `tilems`, `chatms`, `dropms`, `warpms`, `jitterms`, `pacing`,
`autofarm`, `autocollect`.

`bot:dialogReturn(name[, fields])` answers an `OnDialogRequest`, which is the
only way the server asks a question (a door's passcode, a lock's access grant, a
vending machine's price). `fields` is the dialog's own `key|value` lines, one per
line, and the `onDialog` payload's `buttons` says which label to name:

```lua
function onDialog(event)
    if event.name == "popup" and string.find(event.buttons, "acceptlock", 1, true) then
        bot:dialogReturn("popup", "netID|12|\nbuttonClicked|acceptlock")
    end
end
```

Nothing answers a dialog automatically: a bot never asked for one, so a reply it
did not choose would be a guess (and `acceptlock` grants whoever asked access to
the world). A name containing `|` or a control character is refused rather than
trimmed, because the frame is newline-delimited and a newline in a name would
arrive as a second action line.

### World

| Function | Result |
| --- | --- |
| `getWorld()` | The bound bot's world object, or `nil` |
| `getTile(x, y)` | Tile table, or `nil` |
| `getTiles()` / `getTilesSafe()` | Array of every loaded tile |
| `getObjects()` / `getObject(uid)` | Dropped items |
| `getPlayers()` | Players in the world |
| `getNPCs()` / `getNPC(id)` | NPCs |
| `isWalkable(x, y)` | Boolean |
| `findItem(name)` | Item id, or `nil` |
| `findPath(sx, sy, tx, ty)` | Array of steps, or `nil` |

World object: fields `name`, `x`/`width`, `y`/`height`, `tile_count`, `version`,
`objects`, `players`, `npcs`, `tiles`, `public`; methods `getTile`, `getTiles`,
`getTilesSafe`, `getObject`, `getObjects`, `getPlayer(key)`, `getPlayers`,
`getNPC(key)`, `getNPCs`, `getLocal`, `getTileParent`, `isValidPosition`,
`hasAccess`, `hasAdventure` (always false — adventure items are not modelled),
`getAdventures` (empty), and the aliases `.name()`, `.width()`, `.height()`,
`.version()`, `.tileCount()`.

**Tile fields:** `fg`/`foreground`, `bg`/`background`, `flags`, `parent` (a tile
*index*), `object` (the extra-data kind), `foreground_name`, `seed_age` (the
seed extra's decoded growth age in seconds; zero when no seed extra exists).
**Tile methods:** `hasExtra()`, `getExtra()` (`{ kind = n }` or `nil`),
`canHarvest()` (true when the extra kind is seed data), `hasFlag(flag)`,
`getParent()` (the raw index), `isReadyToHarvest()` (true only for a seed tile
with seed extra data whose seedling flag is clear, or whose decoded age reaches
its positive `grow_time` from `items.dat`). A clear seedling flag is sufficient
even when `grow_time` is unknown; a still-flagged seed needs a known grow time
and sufficient age. Age comes from the current world snapshot, not a live server
countdown.

```lua
local world = getWorld()
local tile = world and world:getTile(10, 20)
if tile and tile:isReadyToHarvest() then
    print("Tree at (10, 20) is ready to harvest")
end
```

**Dropped object fields:** `id`, `count`, `flags`, `oid` (uid), `x`, `y` — world
pixels, not tiles.

**NPC fields:** `type`, `id`, `x`, `y`, `destx`, `desty`, `var`, `unk`.

### Players

| Function | Result |
| --- | --- |
| `getLocal()` | The local player table |
| `getPlayer(idOrName)` | A player table, or `nil` |
| `getPlayers()` | Every player in the world |
| `getPlayerCount()` | How many |
| `findPlayer(name)` | A player table, or `nil` |
| `itemName(id)` | An item's name, or `item#<id>` |

**Player fields:** `id`, `netid`, `name`, `country`, `userid`, `x`, `y`,
`posx`, `posy` (same as `x`/`y` — the model stores tiles), `direction`,
`isLocalPlayer`. `altName` is always an empty string (not carried on the wire).
`state` and `local` are present on players from `getLocal`/`getPlayer`/
`getPlayers`/`findPlayer`.

### Inventory

| Function | Result |
| --- | --- |
| `getInventory()` | Inventory handle, or `nil` |
| `getItem(id)` | `{ id, name, category, slot, count }`, or `nil` |
| `getItemCount(id)` | Total stack count for an item id |
| `getItems()` | Array of `{ slot, id, name }` for occupied slots |
| `selectItem(id)` | Put an item in the active slot |
| `searchItems(query)` | Up to 64 item ids matching a name |
| `getInfo(idOrName)` | An item record, or `nil` |
| `getInfos()` | Every known item record |

Item ids are **numbers**, not names. `getItem` and `getItemCount` take an id.

Inventory handle: `used()`, `free()`, `getItem(id)`, `getItems()`,
`getItemCount(id)`, `findItem(id)`, `canCollect(id)`; fields `itemcount`,
`slotcount`, `version`, `items`. `getItemCount` sums across slots, so an item
split in two reports the combined total.

### Packets

| Function | Result |
| --- | --- |
| `sendPacket(netId, fields)` | Send `fields` (a key → value table) as a variant list on the `netId` frame. `(ok)` or `(false, error)` |
| `sendAction(kind, x, y [, itemId])` | `kind` is `punch`, `place`, `walk` or `drop`; `itemId` is optional (default `0`) |
| `packetStats()` | `(packetsSent, packetsReceived)` |
| `packetNames()` | Array of `{ id, name }` for every known net id |

The argument meaning depends on `kind`: for `walk` the `x`/`y` are the target
tile; for `drop` the `itemId` is the item and `x`/`y` are unused; for
`punch`/`place` the `x`/`y` are the target tile.

The same verbs exist on the bot object: `bot:sendPacket(type, text)` and
`bot:sendRaw(packet)`. Net ids and CallFunction names are part of the wire
protocol; do not guess one, read the list out of `packetNames()`.

### Protocol classes

`Vector2.new(x, y)`, `Vector3.new(x, y, z)`,
`variant(...)` with `set`/`reset`/`getType`/`getString`/`getInt`/`getFloat`/
`getVector2`/`getVector3`/`print`/`toString`,
`variantlist(...)` with `get`/`append`/`print`,
`GameUpdatePacket.new()` (a mutable packet table accepted by `bot:sendRaw`),
and `RTVAR` (`new([str])`, `params`, `append`, `contains`, `size`, `get`,
`getInt`/`getLong`, `erase`, `dump`, `parse`).

## Compatibility and honest no-ops

The Lucifer/SylphieJS spellings are aliases, not a second implementation:
`addEvent`/`removeEvent`/`removeEvents`/`listenEvents`/`unlistenEvents` for the
listener registry (`listenEvents(secs)` is a no-op that returns ms, because
listeners already dispatch every frame), `hit` for `punch`, `use` for `wear`,
`active` for `activate`, `face` for `setDirection`, `collect` for
`collectObject`, `Webhook.new(url)` for a Discord webhook sender (the object's
`username`, `avatar_url` and `content` are posted as JSON through the async HTTP
client by `send()`), and `Event`, `BotStatus`, `Platform`, `Proxy`.

`findPath` is **not** an alias of `getPath`: the former walks and reports
arrival, the latter only returns the route.

Those aliases are installed by `Scripting/Bindings/LuciferCompat.cpp`, which
runs **after** every native binding and installs a name only when the Lua global
is still `nil`. A native binding therefore always wins: adding a real
implementation of a name that used to be an alias changes nothing about how it
is registered, and a compatibility alias can never shadow the engine as it
grows.

`getInfo`/`getInfos` are an example. They are the engine's own binding, not an
alias, and they now answer from the item catalogue even when the script has no
bot attached — a Lucifer script asks for item data for its own sake, not for
anything about the bot it happens to be bound to. `getInfo("242")` and
`getInfo(242)` agree; a numeric string is an id, not a name.

`read`/`write` are aliases of `file.read`/`file.write` rather than a second file
layer, so the sandbox check (nothing outside the script directory) has exactly
one definition.

Verbs the engine cannot back report honestly rather than pretending:

- `bot:getSignal()` and `bot:getCaptcha()` return `nil`.
- `bot:runScript(content)` returns `false` plus a reason: one cooperative body
  per script, so use a separate script.
- `bot:stopScript()` does nothing; a script stops itself by returning.
- `bot:getLogin()` reports an empty `mac`/`rid`.
- `bot:setMac`, `bot:setRid`, `bot:updateBot`, `bot:setCountry` and
  `bot:setSkin(1..6)` return `false, message` with `NOT_IMPLEMENTED` because the
  engine does not apply those changes. Earlier versions silently returned true;
  scripts must check the result. Invalid skin numbers remain argument failures.
- `runThread` invokes the callback inline; there is no second thread.
- `world.hasAdventure()` is always false and `world:getAdventures()` is empty.
- `bot.level` is always `nil`.

## Config keys

| Key | Default | Effect |
| --- | --- | --- |
| `scripts.instruction_budget` | `2000000` | Instructions per resume; `0` disables the hook |
| `scripts.script_root` | `scripts` | The root `file.read`/`file.write` are confined to, under the storage root |
| `scripts.allow_file_io` | `true` | Whether `file.read` / `file.write` are allowed at all |
| `scripts.allow_http` | `true` | Whether `http.get` / `http.post` are allowed at all |

Turning a permission off makes the call refuse with a message rather than
removing the module, so a script that asks for something it may not have gets
an answer it can report.

## Errors

A script error is reported to the console and the log, and the script is stopped
rather than left in a broken state. The error codes are `LUA_RUNTIME_ERROR`,
`LUA_SCRIPT_NOT_FOUND`, `LUA_SCRIPT_EXISTS`, `LUA_SYNTAX_ERROR`, `LUA_TIMEOUT`,
`LUA_SANDBOX_VIOLATION`, `LUA_MODULE_ERROR` and `LUA_SCRIPT_NOT_RUNNING`.


### December 2 release hardening

The runtime's per-script memory cap now accounts live Lua allocations separately
from the configured limit, credits frees and updates only after a successful
reallocation. Raising the cap with `setRuntimeConfig` affects the existing
runtime; zero remains unlimited. A cap too small for standard-library setup
reports an unavailable runtime rather than invoking an unprotected Lua panic.
Runtime configuration changes share the script execution lock.

Repeated chunk execution now restores the caller's Lua stack on success and
failure. Both execution modes load text source and report syntax errors using
Lua's loader status. Starting a new run after an interrupt restores the normal
instruction hook, so a stopped-and-restarted script keeps its instruction limit.
These guarantees are covered by local regression tests; live account actions
and remote HTTP behavior require separate integration validation.


Tile-returning APIs (`getTile`, `getTiles`, `getTilesSafe`, including world method
forms) copy tiles while holding the world read lock, then release it before
creating Lua tables. Player-returning Bot/World APIs use owning PlayerManager
snapshots. Returned tables are snapshots; fetch again for a new world/player
state. No owning lock is held across Lua allocation/error paths.
