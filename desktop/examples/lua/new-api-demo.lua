-- new-api-demo.lua — a small tour of the API added on 2026-10-31:
--
--   * bot.status / BotStatus  — the SylphieJS/Lucifer vocabulary
--     (offline, connecting, online, error, suspended). The exact engine state
--     is still available as bot:state() ("connected", "in world", ...).
--   * bot:findPath(x, y)      — walks and returns only once the bot is there.
--     bot:getPath(x, y) stays read-only and returns the route as an array.
--   * bot.auto_reconnect      — reaches bots.json and the live connection.
--   * Webhook.new(url):send() — optional Discord notification, posted over the
--     engine's async HTTP client.
--
-- Safe by design: it only waits, reports, and walks three tiles to the right.
-- It does not break, place or drop anything. Fill webhookURL to receive the
-- same lines in Discord.

local bot = getBot()
if bot == nil then
    log("error", "this script needs a bound bot")
    return
end

local webhookURL = ""        -- e.g. "https://discord.com/api/webhooks/..."
local webhookName = "Zephyr"

local function notify(text)
    if webhookURL == "" then
        return
    end
    local ok, err = pcall(function()
        local wh = Webhook.new(webhookURL)
        wh.username = webhookName
        wh.content = string.format("[%s] %s", bot.name or "bot", text)
        wh:send()
    end)
    if not ok then
        log("warn", "webhook failed: " .. tostring(err))
    end
end

-- The new switch: writes the bot's config and the live connection's copy, and
-- persists in bots.json like the other settings.
bot.auto_reconnect = true
log("info", "auto_reconnect = " .. tostring(bot.auto_reconnect))

-- Wait online with the documented vocabulary. bot.status used to answer the
-- engine state name ("in world"), which never equals BotStatus.online, so a
-- loop like this one could never end.
local waited = 0
while bot.status ~= BotStatus.online do
    log("info", "status " .. bot.status .. "; connecting...")
    bot:connect()
    sleep(5000)
    waited = waited + 5000
    if waited >= 60000 then
        log("error", "still " .. bot.status .. " after 60 s; stopping")
        notify("could not get online: " .. bot.status)
        return
    end
end
log("info", "online")
notify("online")

-- "Online" means the session is up; being in a world is a separate fact.
local worldWaited = 0
while not bot:isInWorld() do
    sleep(500)
    worldWaited = worldWaited + 500
    if worldWaited >= 30000 then
        log("warn", "online but not in a world; warp it from the World page")
        return
    end
end
log("info", "in world " .. (bot.world or ""))
notify("in world " .. (bot.world or ""))

-- Read-only route first: getPath never moves the bot.
local targetX = bot.x + 3
local targetY = bot.y
local route = bot:getPath(targetX, targetY)
if route == nil then
    log("warn", string.format("no route to (%d,%d)", targetX, targetY))
    return
end
log("info", string.format("route to (%d,%d): %d step(s)", targetX, targetY, #route))

-- Now walk it. findPath yields this script while the bot walks and returns
-- true only once it has arrived (or it already stood there).
log("info", string.format("walking to (%d,%d)...", targetX, targetY))
local arrived, err = bot:findPath(targetX, targetY)
if not arrived then
    log("warn", "walk failed: " .. tostring(err))
    notify("walk failed: " .. tostring(err))
    return
end
log("info", string.format("arrived at (%d,%d)", bot.x, bot.y))
notify(string.format("arrived at (%d,%d)", bot.x, bot.y))
