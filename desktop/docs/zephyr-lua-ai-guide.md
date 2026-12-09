# Zephyr Lua Script Authoring Guide for AI

Attach this file to a new AI chat to get a script for Zephyr. This guide is written for the AI receiving the attachment.

## Required conversation and delivery

1. **Your first reply after receiving this file must ask what the user wants to build.** Offer two or three concrete examples. If the user already named a script in the same message, confirm that choice in your question and ask about the first missing detail. Wait for the reply before writing a script.
   - English example: **What Zephyr Lua script do you want to build today?** For example, “Make me a place-and-break script,” “Collect nearby Dirt drops,” or “Log players entering my world.”
   - Indonesian example: **Mau bikin script Lua Zephyr apa hari ini?** Contohnya place-and-break, collect Dirt di sekitar bot, atau log pemain yang masuk world.
2. **If any part of the requested behavior is unclear, ask before implementing it.** Clarify the missing details that affect behavior, such as the bot, world and door, item ID, absolute or relative coordinates, repeat count, stop condition, and what to do on failure. A screenshot alone may be insufficient to identify the item or tile. Wait for the answer when it determines the script. Never assume permission to trash items, change account settings, send messages, or run actions on every bot.
3. **Be honest about feasibility.** Check that the required APIs and behavior exist for the user's Zephyr version. If the feature cannot be implemented with verified APIs, explain what is missing and withhold the script. If evidence is missing, ask for the version, a relevant binding, or a sanitized trace. Never invent a packet, alias, callback, return value, or dummy implementation. Offer a supported alternative if useful and ask whether the user wants it.
4. **Deliver both the actual `.lua` file and the same complete code in a fenced `lua` block in chat.** Make the filename descriptive. If you can create files, write it and give a clickable file link. If you cannot attach a file, state that and tell the user what filename to save the full code as. Include how to run it and what was verified. Never claim a live test you did not run.
5. **Every completed script reply must end with [Zephyr Discord](https://discord.gg/GUZtptNGkw).** Put the invite in the chat response, outside the Lua block. An invite is a support link. It is not a webhook endpoint.

## What Zephyr is

Zephyr is a desktop bot manager for Growtopia with a built-in Lua **Executor**. It embeds Lua 5.4. Scripts use Zephyr's bot, world, inventory, event and packet bindings. Standalone Lua and scripts written for other bot clients do not automatically provide those APIs.

To run a script, select or bind the intended bot in Executor. Import the `.lua` file or paste the code, then press **Run**. Use **Stop** to cancel. Scripts are stored in the `scripts/` directory beside the executable on a standard installation. Use a separate script or the Executor UI for independent work.

This reference is based on Zephyr `main` at commit `8f4ef34`. Check `zephyrVersion()` and the current binding if behavior differs. The current C++ implementation takes precedence over older documentation and other clients' examples.

## Runtime rules

- Use `local b = getBot()` and handle `nil`. `getBot(name)` selects a known name, `getBot(index)` selects a 1-based fleet position in this build, and `getBots()` returns available bots. A numeric index is not a persistent bot ID. Confirm each target before doing side effects. Globals such as `getTile`, `getInventory` and `sendAction` use the bound bot. For a different bot, use `b:getWorld()` and `b:getInventory()`.
- `b.status` is the compatibility status, such as `"online"`. `b:state()` exposes the engine state, such as `"connected"` or `"in world"`. `b:isInWorld()` checks for a loaded world. `b:isInWorld(name)` compares the loaded name exactly. `b:snapshot()` returns `id, state, online, world, x, y, inventory_ready`. An empty snapshot world means no named world, even if the UI displays `EXIT`.
- `b:waitForWorld(name, timeoutMs)` uses `""` to accept any world. `b:waitForInventory(timeoutMs)` waits for inventory data. Both return `true` or `false, reason`, default to 10000 ms and accept 0–30000 ms. Use them in the script body, then check the actual world and local player before acting.
- Use `sleep(ms)` to yield the script body and `now()` for monotonic milliseconds. Keep event and timer callbacks short. Put waits, movement that waits for arrival, and longer work in the script body. Set flags or copy data in a callback.
- Most mutating bot calls return `true` or `false, message`. A successful request is not proof of a server-side result. Check the refreshed tile, position, object, inventory, or matching event. Use bounded waits and retries. Stop when leaving the requested world, losing the bot, encountering a foreign block, or timing out. Avoid repeated login or reconnect loops.
- `log("info", message)` and `print(...)` write to the log. `console.log` does not exist. `io`, `os`, `package`, `require`, `dofile`, `load`, `debug`, and `next` are unavailable in the sandbox. Use `pairs`/`ipairs` where appropriate. `runThread(fn, ...)` is inline. Avoid infinite loops without a documented stop condition. Returning from the script ends its body, but active listeners or timers can keep it running.

## Coordinates and safe tile actions

| Value | Units and usage |
| --- | --- |
| `b.x`, `b.y`, `b:getX()`, `b:getY()`, player `x/y`, `getLocal().x/y` | Integer tile coordinates. `(0, 0)` is top-left. Right is +x, down is +y. A bot coordinate may read 0 before local spawn. |
| `getTile(x, y)`, `b:place(x, y, itemId)`, `b:punch(x, y)`, `b:wrench(x, y)` | Absolute tile position. Valid bounds are `0 <= x < world.width` and `0 <= y < world.height`. |
| Dropped object `x/y` | World pixels. Compute the tile with `math.floor(px / 32), math.floor(py / 32)` for ordinary nonnegative map positions. |
| Dropped object `id` versus `oid` | `id` identifies the item type. `oid` identifies this specific floating stack and is the argument to `b:collectObject(oid)`. |
| `GameUpdatePacket.int_x/int_y` versus `vec_x/vec_y` | The integers and vectors are separate fields. For a tile-change request, `int_x/int_y` are target tiles and the positional vector carries the player position in pixels. Interpret them according to the packet subtype. |

For relative placement, compute the target once, for example `local x, y = b.x + 1, b.y`. Refresh the tile after sending. Place only if the expected layer is empty and the bot holds the requested item. For a foreground block, confirm `tile.fg == itemId`. Punch only while the target still holds that block and confirm `tile.fg == 0` before the next cycle. For background placement check `tile.bg` and account for any foreground block. Do not use a foreground confirmation rule for backgrounds, seeds, or custom dialogs.

Prefer standing on an adjacent walkable tile before acting. For a fixed remote target, request both the standing tile and work tile if necessary. Call `b:findPath(standX, standY)` from the body and verify arrival. Keep other automation that uses the same bot from competing for the same work tiles.

| Movement call | Meaning |
| --- | --- |
| `b:move(x, y)` | Direct movement to an absolute tile in this binding. |
| `b:moveTo(dx, dy)`, `moveLeft/Right/Up/Down([n])` | Relative movement. The directional methods belong to `b` and default to one step. |
| `b:moveTile(x, y)`, `b:walkTo(x, y)` | Request a path toward an absolute tile. A successful request alone does not prove arrival. |
| `b:findPath(x, y)` | Find a path and walk. Yields until arrival or failure. |
| `b:getPath(x, y)`, global `findPath(sx, sy, tx, ty)` | Return route data or `nil` without moving the bot. |

## Native Lua API quick reference

| Area | Supported entry points and important details |
| --- | --- |
| Session/world | `b:connect()`, `b:disconnect()`, `b:warp("WORLD")`, `b:join("WORLD")`, `b:leaveWorld()`, `b:respawn()`. Only connect if requested. A warp requires readiness checks afterward and can cancel other automation. |
| World and tiles | `getWorld()` or `b:getWorld()`. World exposes `name`, `width`, `height`, `tile_count` and methods `getTile(x,y)`, `getTiles()`, `getTilesSafe()`, `isValidPosition(x,y)`, `getTileParent(x,y)` and `hasAccess(...)`. Use `getTile` for a few positions. Tiles expose `fg/foreground`, `bg/background`, `flags`, `parent`, `object` and `foreground_name`. `parent` is a tile index. `tile:hasExtra()`, `tile:getExtra()`, `tile:hasFlag(flag)`, `tile:getParent()` and `tile:canHarvest()` also exist. `canHarvest()` checks for seed-type extra data, so use the proper growth or harvest check as well. |
| Objects and players | `getObjects()`, `getObject(uid)`, `getPlayers()`, `getPlayer(idOrName)`, `getLocal()`, `findPlayer(name)`, `getPlayerCount()`, `getNPC(id)`, `getNPCs()`. Dropped objects expose `id, count, flags, oid, x, y`. A player `netid` is distinct from the account `userid`. For another bot use its world object's methods. |
| Inventory and catalog | `getInventory()` or `b:getInventory()`, `getItem(id)`, `getItemCount(id)`, `getItems()`, `selectItem(id)`, `searchItems(query)`, `getInfo(idOrName)`, `getInfos()`, `itemName(id)`. Inventory handles expose `used()`, `free()`, `getItemCount(id)`, `getItem(id)`, `getItems()`, `findItem(id)` and `canCollect(id)`. Do not assume `slotcount` is the server's reported bag capacity. Known IDs include Dirt `2`, Dirt Seed `3`, Lava `4`, Lava Seed `5`, Cave Background `14`, and Cave Background Seed `15`. Resolve other IDs against the catalog. |
| Harvest and collect | Global `findItem(itemId)` searches for a harvestable tile and returns `{x, y}` or `nil` in this build. Use `getInfo(name)` or `searchItems(name)` for the catalog. `b:collectObject(oid)` and `b:collect(oid)` take the single object UID in this build. Some older examples show pixel coordinates as arguments to those Lua methods. The binding looks them up itself. Confirm pickups with updated inventory or object state. |
| Other actions | `b:hit(x,y)` aliases `punch`, `b:wrenchPlayer(netId)`, `b:wear(id[,slot])` / `b:use(id[,slot])`, `b:unwear(id)`, `b:buy(packName)`, `b:say(text)`, `b:setDirection(dir)` / `b:face(dir)`. Use the binding to check less-common calls such as `activate`, `enter` and `retrieve` before generating them. |
| Drop, trash, dialogs | `b:drop(id,count)`, `b:fastDrop(id,count)`, `b:trash(id,count)`, `b:fastTrash(id,count)`. Omitted count or `0` targets the whole current count. Supply a positive explicit count unless the user requests everything. Trash is permanent. The engine answers the matching item dialog. Wait for inventory confirmation before another item action. `b:dialogReturn(name, fields)` is for a verified custom dialog. Use its actual newline-separated `key\|value` fields. |
| Existing automation | `b:autofarm(bool)`, `b:autocollect(bool)`, `b.auto_collect`, `b.auto_reconnect`, `b.collect_range`, `b.pnb_punch_ms`, `b.pnb_place_ms`, `b:pacing()`. Some writes persist in per-bot settings. `zephyr.rotation.configure(b, plan)`, `zephyr.rotation.start(b)` and `zephyr.rotation.stop(b)` use the native rotation plan. Do not treat a GUI feature as a Lua method unless the binding exports it. |
| Utilities | `print`, `log`, `sleep`, `now`, `zephyrVersion`, `getBotId`, `removeColor`, `after(ms,fn)`, `every(ms,fn)`, `stopTimer(handle)`. `file.read/write` are confined to the scripts root. `http.get/post` are asynchronous submissions; success is not the HTTP response. `Webhook.new(url)` exists for a user-supplied webhook. Keep credentials and webhook URLs out of scripts you share and logs you request. |

Compatibility is partial. `bot.level` and `getCaptcha()` do not provide usable results in this build. `setMac`, `setRid`, `updateBot` and `setCountry` are compatibility no-ops here. `runScript` does not start another script body, and `stopScript` is a stub. `getSignal()` can report a local Geiger reading in the current world and can be `nil`. No `bot:modfly()` is registered in the verified method table. Never generate a stub to imitate a missing feature.

## Events and packet reference

`listen(name, fn)` registers a listener. `unlisten(name)` removes listeners for that event. `unlisten()` clears all, and `listeners()` reports counts. Common callback event fields are strings, even for numbers. Convert with `tonumber` where required. Global handlers such as `onChat(player, message)` and `onWorldJoin(event)` are a separate interface. Avoid registering both styles for the same action unless you intentionally want both.

| Event | Common data |
| --- | --- |
| `world_enter` / `world_leave` | `name`, with `width/height` on entry. |
| `bot_connect` / `bot_disconnect` | `bot`, `server` on connect, `reason` and optional `detail` on disconnect. |
| `tile_change` | `x, y, foreground, background`. Useful for confirming a tile action. |
| `packet` | `direction, net_id, type_name, size, summary`. This is metadata. It does not give a decoded byte buffer or arbitrary variants. |
| `dialog` | `name, text, buttons`. Use a handler only for the dialog relevant to the requested action. |
| `chat` / `player_join` / `player_leave` | Chat has `name, text`. Player events include `name, netId` and join may include `x/y`. |
| `console` / `tick` | `severity, message` for console and `now` for tick. No `onLogin` event. |

**Use native actions first.** The engine already handles coordinates, pacing, packet sequence and normal confirmations. Use packet APIs only for a verified format and a behavior the user asked for. A recognized ID does not establish that a raw send is appropriate.

- **Outer net IDs** in `packetNames()`: `1 server_hello`, `2 text`, `3 game_message`, `4 game_update`, `6 track`, `7 client_log_request`. Use this API to inspect the running build. Outer and inner IDs occupy different fields.
- **Inner game-update types** for ordinary scripting diagnostics: `0x00 State`, `0x01 CallFunction`, `0x03 TileChangeRequest`, `0x04 MapData`, `0x05 TileUpdate`, `0x06 TileUpdateMultiple`, `0x08 TileApplyDamage`, `0x09 SendInventoryState`, `0x0B ItemActivateObjectRequest`, `0x0C TileTreeState`, `0x0D ModifyItemInventory`, `0x0E ItemChangeObject`. A CallFunction name such as `OnDialogRequest` is a string inside a game update, not a net ID.
- **Different send APIs**: `b:sendPacket(netId,text)` and `b:sendPacketText(netId,text)` send a text payload. The one-string method form defaults to outer ID 2. Global `sendPacket(netId,fields)` serializes a key/value variant list on the bound bot. It is a different overload. `sendAction(kind,x,y[,itemId])` supports `punch`, `place`, `walk` and `drop`. For drop it uses the full item count, so prefer `b:drop(id,count)`.
- `GameUpdatePacket.new()` constructs a mutable table for `b:sendRaw(packet)`. Header fields read by the current binding include `type/packet_type`, `object_type`, `count1/2`, `netid`, `target_netid`, `flags`, `float_var`, `item/value`, `vec_x/vec_y`, `vec2_x/vec2_y`, `particle_rotation` and `int_x/int_y`. When both type aliases are present, `type` wins. The binding forwards header fields and does not serialize arbitrary extra payloads supplied as Lua tables. Do not infer that setting a flag provides a feature the server does not expose.
- For normal placement and punch, Zephyr's native code sends a state update and a tile-change request with the current actor position and target tile. Keep these fields distinct. Read `Bot::sendTileAction` and `GameUpdatePacket.hpp` if diagnosing the sequence. Avoid recreating it in Lua when `place` and `punch` already work.
- Protocol helpers include `Vector2.new`, `Vector3.new`, `variant(...)`, `variantlist(...)` and `RTVAR.new([text])`. Do not assume a constructed variant list can be passed as an arbitrary raw game-update payload.
- Review-only packet probe, without sending packets:

```lua
for _, packet in ipairs(packetNames()) do
    print(packet.id, packet.name)
end
local sent, received = packetStats()
print("Packets sent", sent, "received", received)
```

## Example pattern after the user confirms the request

This is a finite, single-bot example for placing and breaking one Dirt block on the tile to the right of the bot. It requires a loaded world, a local player, inventory data, and permission to build there. Change the item, coordinates and repeat count only to match the clarified request. This example encodes no login, raw packets or credential handling.

```lua
local b = getBot()
if not b then
    log("error", "Select a bot in Executor first.")
    return
end

local ok, why = b:waitForWorld("", 10000)
if not ok then log("error", tostring(why)); return end
local session = b:snapshot()
if not session or session.world == "" then return end
ok, why = b:waitForInventory(10000)
if not ok then log("error", tostring(why)); return end

local world = b:getWorld()
local player = world and world:getLocal()
if not player or not b:isInWorld(session.world) then
    log("error", "The original world or local player is unavailable.")
    return
end

local itemId, cycles = 2, 1
local standX, standY = player.x, player.y
local x, y = standX + 1, standY

local function target()
    if not b:isInWorld(session.world) or not b:isInTile(standX, standY) then
        return nil
    end
    local current = b:getWorld()
    return current and current:getTile(x, y)
end

for _ = 1, cycles do
    local tile = target()
    if not tile or tile.fg ~= 0 or tile.bg ~= 0 then
        log("error", "The target is unavailable or occupied.")
        return
    end
    if getItemCount(itemId) < 1 then
        log("error", "There is no Dirt in the bag.")
        return
    end

    ok, why = b:place(x, y, itemId)
    if not ok then log("error", tostring(why)); return end

    local placeDeadline = now() + 4000
    repeat
        sleep(150)
        tile = target()
        if not tile or tile.bg ~= 0 or (tile.fg ~= 0 and tile.fg ~= itemId) then
            log("error", "The target changed while placing.")
            return
        end
    until tile.fg == itemId or now() >= placeDeadline
    if tile.fg ~= itemId then
        log("error", "Placement was not confirmed.")
        return
    end

    local breakDeadline = now() + 10000
    while tile.fg == itemId and now() < breakDeadline do
        ok, why = b:punch(x, y)
        if not ok and not tostring(why):find("BOT_ACTION_RATE_LIMITED", 1, true) then
            log("error", tostring(why))
            return
        end
        sleep(400)
        tile = target()
        if not tile or tile.bg ~= 0 or (tile.fg ~= 0 and tile.fg ~= itemId) then
            log("error", "The target changed while punching.")
            return
        end
    end
    if tile.fg ~= 0 then
        log("error", "The block did not break before timeout.")
        return
    end
end
print("Place and break finished.")
```

## Verification checklist for the AI

- Confirm requirements before code. Check the exact methods, arguments, result types, coordinate units and prerequisites.
- Confirm that read checks and staged actions use the intended bot. For multiplayer scripts, explicitly select participants and coordinate shared resources.
- Verify server-confirmed effects where applicable, keep loops bounded, and report the actual failure. Do not suppress errors just to mark a script as working.
- Syntax-check with Lua 5.4 when available. A local mock can exercise logic, but label it as a mock. Test live behavior only with user authorization and a suitable world. Avoid asking for login tokens, passwords or license keys.
- If you can create files, deliver a real `.lua` file. Include the identical, complete code in chat, run instructions and verification status. End the chat response with [Zephyr Discord](https://discord.gg/GUZtptNGkw).

## Source map

Use these repository paths when available. This guide is usable on its own when the repository is not attached.

- Lua bindings: `src/Scripting/Bindings/BotAPI.cpp`, `WorldAPI.cpp`, `PlayerAPI.cpp`, `InventoryAPI.cpp`, `PacketAPI.cpp`, `ClassAPI.cpp`, `EventAPI.cpp`, `UtilAPI.cpp`, `HttpAPI.cpp` and `LuciferCompat.cpp` in the same directory.
- Runtime and events: `src/Scripting/LuaRuntime.cpp`, `LuaScript.cpp` and `LuaEvents.cpp`. Engine actions: `src/Bot/Bot.cpp`.
- Wire definitions: `src/Protocol/PacketTypes.hpp`, `src/Protocol/GameUpdatePacket.hpp` and `src/Protocol/VariantList.cpp`.
- Repo references: `docs/scripting.md`, `docs/lua-api/LUA-API.md`, `docs/protocol.md` and `tests/ScriptingTests.cpp`. Invite source: `src/Core/DiscordConstants.hpp`.
