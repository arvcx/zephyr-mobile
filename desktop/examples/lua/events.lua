-- events.lua — reacting to the world instead of polling it.
--
-- Two styles, and a script may mix them. A global function with the reference
-- name (onWorldJoin, onChat, ...) is the whole subscription: the engine calls
-- it when the event happens, and nothing has to be registered. `listen(name, fn)`
-- is the engine's own spelling, which reports its handles through listeners().
-- Both receive the same payload table; `onChat` also gets the text as a second
-- argument, because that is the shape a GTBot-JS script expects.
--
-- A callback runs on whichever thread published the event and is serialised
-- against this script's scheduler by a lock, so it cannot overlap the main
-- chunk. It also cannot yield: sleep() inside a listener is ignored with a
-- warning, and long work belongs in the main chunk.

local bot = getBot()
if bot == nil then
    log("no bot bound to this script")
    return
end

log("watching " .. tostring(getWorld() and getWorld():name() or "nothing"))

-- Global handlers. No listen() call anywhere, which is how a reference script
-- is written. Every handler takes one payload table:
--
--   onConnect(event)                bot_connect   {bot, server}
--   onDisconnect(event)             bot_disconnect {bot, reason, detail}
--   onWorldJoin(world)              world_enter   {name, width, height}
--   onWorldLeave(world)             world_leave   {name}
--   onPlayerJoin(player)            player_join   {name, netId, x, y}
--   onPlayerLeave(player)           player_leave  {name, netId}
--   onTileChange(tile)              tile_change   {x, y, foreground, background}
--   onConsole(event)                console       {severity, message}
--   onPacket(event)                 packet        {direction, net_id, ...}
--
-- onChat is the one that takes two arguments, since its text is its own
-- argument in the reference contract; tick has no handler at all: it is
-- listen() only, since a per-frame callback has to be cheap to be worth having.
function onWorldJoin(world)
    log("joined " .. world.name .. " (" .. world.width .. "x" .. world.height .. ")")
end

function onPlayerJoin(player)
    log(player.name .. " spawned at " .. player.x .. "," .. player.y)
end

function onChat(player, message)
    -- A line the server wrapped in `action|input`: `name` is the speaker and
    -- `message` the same text the payload carries as `text`.
    log("<" .. player.name .. "> " .. message)
end

function onTileChange(tile)
    -- Fires for every tile the world changes under the bot. Count rather than
    -- log: a farm moves thousands of tiles a minute.
    changed = (changed or 0) + 1
    lastTile = tile.foreground
end

function onDisconnect(event)
    log("disconnected: " .. tostring(event.reason))
end

-- listen() for the events with no reference handler, and for the ones a script
-- would rather count than greet.
local packets = listen("packet", function(event)
    -- Fires for every decoded packet, which during a farm is thousands a
    -- minute. This is the shape of a cheap listener.
    seen = (seen or 0) + 1
    lastKind = event.type_name
end)

listen("tick", function(event)
    -- event.now is the uptime in ms. tick has no global handler.
    uptime = event.now
end)

-- The main chunk stays alive; without this it returns immediately and the
-- handlers go with it.
while true do
    sleep(5000)
    if seen and seen > 0 then
        log("packets: " .. seen .. " (last " .. tostring(lastKind) ..
            "), tiles changed: " .. tostring(changed or 0) ..
            ", uptime " .. tostring(uptime) .. "ms")
        seen = 0
        changed = 0
    end
end
