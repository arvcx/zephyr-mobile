-- farm.lua — the smallest useful script, and the one to copy from.
--
-- It plants nothing and breaks nothing: it walks a small rectangle, harvests
-- whatever is under the bot's feet, and drops what it picked up into a chest.
-- That is deliberately less than the built-in auto-farm preset, because this
-- file exists to show the API and the pacing rules, not to be the best farmer.
--
-- The one thing not to change: keep the sleep() calls. The engine paces every
-- action itself (PRD2 F-34), and a script that walks as fast as it can adds
-- nothing but server-side rate limit pressure on top of that.

local bot = getBot()
if bot == nil then
    log("no bot bound to this script")
    return
end

log("starting in " .. tostring(getWorld() and getWorld():name() or "nowhere"))

-- Item ids are stable in items.dat but reading them as numbers is still opaque,
-- so they are named once at the top where they are easy to change.
local DIRT = 16
local CHEST = 415

local SIDE = 4       -- tiles per edge
local HARVEST = 100  -- ms between punches
local SETTLE = 150   -- ms after a punch before moving on

local function step(dx, dy)
    -- walkTo pathfinds. A teleport across the map is rejected by the server, so
    -- this walks adjacent tiles rather than jumping.
    bot:walkTo(bot:x() + dx, bot:y() + dy)
    sleep(HARVEST)
end

-- Two passes over the rectangle, the second back the way it came.
for pass = 1, 2 do
    local dir = pass == 1 and 1 or -1
    for i = 1, SIDE do
        step(dir, 0)
        -- punch takes the target tile. Standing on it is what picks the drop up.
        bot:punch(bot:x(), bot:y())
        sleep(SETTLE)
    end
    for i = 1, SIDE do
        step(0, dir)
        bot:punch(bot:x(), bot:y())
        sleep(SETTLE)
    end
end

-- Keep the bag empty, or the run stops being useful after a few minutes.
if getItemCount(CHEST) > 0 then
    bot:drop(CHEST)
    log("dropped what we picked up")
end

log("done; carrying " .. tostring(getItemCount(DIRT)) .. " dirt")