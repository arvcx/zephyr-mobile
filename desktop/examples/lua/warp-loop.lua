-- warp-loop.lua — the auto-warp-loop preset in five lines.
--
-- This is deliberately tiny because the built-in preset already does it with
-- pathfinding, dwell time and world selection handled. The script exists to show
-- that `join` is one call and that a loop needs a sleep in it.
--
-- What it does *not* do is farm between worlds. If you want that, use the
-- auto-warp-loop preset in the Bots panel rather than writing this yourself: the
-- preset queues rotation and farming as one pipeline, and a script can only
-- enqueue one thing at a time.

local WORLDS = { "FARM", "BLAZE", "PENJORY" }
local DWELL_MS = 30000  -- how long to stay before moving on

local bot = getBot()
if bot == nil then
    log("no bot bound to this script")
    return
end

local index = 0
while true do
    index = index % #WORLDS + 1
    local target = WORLDS[index]
    log("warping to " .. target)

    -- join sends action|join_request. It does not wait: the world arrives some
    -- time later, so the sleep below is the only ordering guarantee there is.
    bot:join(target)

    -- Longer than a real join, deliberately. Warping faster than the server
    -- answers produces a queue of requests for worlds it then refuses.
    sleep(DWELL_MS)
end