-- all-api.lua — a tour of every global, class and method the Zephyr Lua API
-- exposes, in one script.
--
-- It is written to be safe to run against a live bot: nothing here depends on a
-- specific world, and every lookup is nil-checked, so the script prints what it
-- finds and moves on. It is a reference and a smoke check at once — if a symbol
-- it calls has gone missing, the console says exactly which one.
--
-- Run it from the Scripts panel with a bot selected (and the bot started), or
-- leave it unbound to see the "no bot" branches.

-------------------------------------------------------------------------------
-- Helpers
-------------------------------------------------------------------------------

local function section(title)
    log("=== " .. title .. " ===")
end

-- Calls fn in a pcall and reports whether it worked, without aborting the tour.
local function try(label, fn, ...)
    local ok, err = pcall(fn, ...)
    if ok then
        log("  ok   " .. label)
    else
        log("  FAIL " .. label .. ": " .. tostring(err))
    end
end

-- Reports the Lua type of each named global, so a missing one is obvious.
local function dumpTypes(title, names)
    section(title)
    for _, name in ipairs(names) do
        log(string.format("  %-18s %s", name, type(_G[name])))
    end
end

-------------------------------------------------------------------------------
-- Globals that must exist
-------------------------------------------------------------------------------

dumpTypes("globals", {
    "getBot", "getBots", "getWorld", "getTile", "getTiles", "getTilesSafe",
    "getObject", "getObjects", "getPlayer", "getPlayers", "getNPC", "getNPCs",
    "getInfo", "getInfos", "getInventory", "getLocal", "findPlayer", "itemName",
    "isWalkable", "findItem", "findPath", "getProxyManager",
    "addEvent", "removeEvent", "removeEvents", "listen", "unlisten", "listeners",
    "listenEvents", "unlistenEvents",
    "after", "every", "stopTimer", "sleep", "runThread", "log", "print",
    "removeColor", "now", "zephyrVersion", "addBot", "clearConsole", "getBotId",
})

dumpTypes("classes", {
    "Vector2", "Vector3", "variant", "variantlist", "GameUpdatePacket", "RTVAR",
})

dumpTypes("enums", { "Platform", "BotStatus", "Proxy", "VariantType", "Event" })

-------------------------------------------------------------------------------
-- Protocol classes
-------------------------------------------------------------------------------

section("Vector2 / Vector3")
do
    local v2 = Vector2.new(3, 4)
    log(string.format("  Vector2.new(3,4) -> x=%s y=%s", v2.x, v2.y))
    local v3 = Vector3.new(1, 2, 3)
    log(string.format("  Vector3.new(1,2,3) -> x=%s y=%s z=%s", v3.x, v3.y, v3.z))
end

section("variant / variantlist")
do
    local v = variant.new()
    v:set(42)
    log("  variant int  -> " .. tostring(v:getInt()) .. " type=" .. tostring(v:getType()))
    v:set("hello")
    log("  variant str  -> " .. tostring(v:getString()))
    v:set(1.5)
    log("  variant real -> " .. tostring(v:getFloat()))
    v:set(5, 6)
    local p = v:getVector2()
    log(string.format("  variant vec2 -> %s,%s", p.x, p.y))
    v:reset()
    log("  variant reset-> type=" .. tostring(v:getType()))

    local list = variantlist.new()
    list:append("first")
    list:append("second")
    log("  variantlist  -> [0]=" .. tostring(list:get(0)) .. " [1]=" .. tostring(list:get(1)))
end

section("GameUpdatePacket")
do
    local pkt = GameUpdatePacket.new()
    pkt.type = 0          -- State
    pkt.netid = 1
    pkt.vec_x = 32.0
    pkt.vec_y = 64.0
    log(string.format("  packet type=%s netid=%s vec=(%s,%s)",
        pkt.type, pkt.netid, pkt.vec_x, pkt.vec_y))
end

section("RTVAR")
do
    local rt = RTVAR.new()
    rt:append("action", "dialog_return", false)
    rt:append("x", 36, true)
    log("  size=" .. tostring(rt:size()) ..
        " action=" .. tostring(rt:get("action")) ..
        " x=" .. tostring(rt:getInt("x")) ..
        " has(action)=" .. tostring(rt:contains("action")))
    log("  dump=" .. rt:dump())

    local rt2 = RTVAR.new("action|input\n|text|hi")
    log("  parsed action=" .. tostring(rt2:get("action")))
end

-------------------------------------------------------------------------------
-- Utility
-------------------------------------------------------------------------------

section("utility")
log("  now()              " .. tostring(now()))
log("  zephyrVersion()    " .. tostring(zephyrVersion()))
log("  getBotId()         " .. tostring(getBotId()))
log("  removeColor()      " .. removeColor("`4red`w plain"))
log("  getProxyManager()  mode=" .. tostring(getProxyManager().mode) ..
    " label=" .. tostring(getProxyManager().label))
log("  now() type         " .. type(now()))
log("  Version enum       " .. tostring(Platform.windows) ..
    " " .. tostring(BotStatus.online) ..
    " " .. tostring(Proxy.socks5) ..
    " " .. tostring(Event.game_message))

-------------------------------------------------------------------------------
-- Bot properties and actions
-------------------------------------------------------------------------------

local bot = getBot()

section("getBots()")
do
    local bots = getBots()
    log("  count = " .. tostring(#bots))
    for i, b in ipairs(bots) do
        -- Every bot answers both fields and methods.
        log(string.format("  [%d] name=%s status=%s world=%s netid=%d x=%d y=%d ping=%d gems=%d",
            i, tostring(b.name), tostring(b.status), tostring(b.world),
            b.netid or 0, b.x or 0, b.y or 0, b.ping or 0, b.gem_count or 0))
    end
end

if bot == nil then
    log("no bot is bound; skipping the bot/world/inventory tour")
else
    section("bot fields")
    log(string.format("  name=%s growid=%s status=%s world=%s netid=%s",
        tostring(bot.name), tostring(bot.growid), tostring(bot.status),
        tostring(bot.world), tostring(bot.netid)))
    log(string.format("  x=%s y=%s ping=%s gem_count=%s level=%s",
        tostring(bot.x), tostring(bot.y), tostring(bot.ping),
        tostring(bot.gem_count), tostring(bot.level)))

    -- Settable fields: auto_collect and collect_range are the bot's real farm
    -- config (persisted in bots.json like every setting); everything else goes
    -- to the bot object's side table. No packet is sent.
    bot.auto_collect = false
    bot.collect_range = 2
    log("  set auto_collect/collect_range -> " ..
        tostring(bot.auto_collect) .. "/" .. tostring(bot.collect_range))

    section("per-bot settings (persisted)")
    local okWalk = bot:walkms(500)
    log("  walkms(500)      " .. tostring(okWalk) .. " pacing.walk_ms=" ..
        tostring(bot:pacing().walk_ms))
    local okTile = bot:tilems(150)
    log("  tilems(150)      " .. tostring(okTile) .. " pacing.tile_ms=" ..
        tostring(bot:pacing().tile_ms))
    local okDrop = bot:dropms(300)
    log("  dropms(300)      " .. tostring(okDrop) .. " (drop/wear clock)")
    local okJitter = bot:jitterms(250)
    log("  jitterms(250)    " .. tostring(okJitter) .. " pacing.jitter_ms=" ..
        tostring(bot:pacing().jitter_ms))
    local refused, why = bot:walkms(4000)
    log("  walkms(4000)     " .. tostring(refused) .. " " .. tostring(why))

    section("bot:isInWorld / position queries")
    log("  isInWorld()      " .. tostring(bot:isInWorld()))
    log("  isInWorld('NONE')" .. tostring(bot:isInWorld("NONE")))
    log("  isInTile(x,y)    " .. tostring(bot:isInTile(bot.x, bot.y)))
    log("  getPing()        " .. tostring(bot:getPing()))
    log("  getPlaytime()    " .. tostring(bot:getPlaytime()))
    log("  getAge()         " .. tostring(bot:getAge()))
    log("  getActiveTime()  " .. tostring(bot:getActiveTime()))
    log("  getProxy()       " .. tostring(bot:getProxy()))

    section("bot:getLogin / getSignal / getCaptcha")
    local login = bot:getLogin()
    log(string.format("  login mac=%s rid=%s", tostring(login.mac), tostring(login.rid)))
    log("  signal   " .. tostring(bot:getSignal()))
    log("  captcha  " .. tostring(bot:getCaptcha()))

    section("bot:isWearing / wear helpers (no side effects here)")
    log("  isWearing(1) " .. tostring(bot:isWearing(1)))

    section("bot:getPath / findPath")
    local path = bot:getPath(bot.x + 1, bot.y)
    log("  getPath() -> " .. (path and (#path .. " nodes") or "nil"))
    local fp = findPath(bot.x + 1, bot.y)
    log("  findPath() -> " .. (fp and (#fp .. " nodes") or "nil"))

    --------------------------------------------------------------------------
    -- World
    --------------------------------------------------------------------------

    local world = getWorld()
    if world == nil then
        log("bot is not in a world; skipping world tour")
    else
        section("world fields")
        log(string.format("  name=%s x=%s y=%s tile_count=%s version=%s public=%s",
            tostring(world.name), tostring(world.x), tostring(world.y),
            tostring(world.tile_count), tostring(world.version),
            tostring(world.public)))

        section("world methods")
        local tile = world:getTile(0, 0)
        log("  getTile(0,0) -> " .. (tile and ("fg=" .. tostring(tile.fg) .. " bg=" .. tostring(tile.bg)) or "nil"))
        log("  getTilesSafe() count = " .. tostring(#world:getTilesSafe()))
        log("  getObjects()   count = " .. tostring(#world:getObjects()))
        log("  getPlayers()   count = " .. tostring(#world:getPlayers()))
        log("  getNPCs()      count = " .. tostring(#world:getNPCs()))
        log("  isValidPosition(0,0) " .. tostring(world:isValidPosition(0, 0)))
        log("  hasAccess(0,0)      " .. tostring(world:hasAccess(0, 0)))
        log("  hasAdventure(1)     " .. tostring(world:hasAdventure(1)))
        log("  windows field tiles count = " .. tostring(#world.tiles))
        log("  windows field objects     = " .. tostring(#world.objects))
        log("  windows field players     = " .. tostring(#world.players))
        log("  windows field npcs        = " .. tostring(#world.npcs))

        -- Tile methods on whatever tile we can find.
        if tile ~= nil then
            log("  tile:hasExtra()  " .. tostring(tile:hasExtra()))
            log("  tile:canHarvest()" .. tostring(tile:canHarvest()))
            log("  tile:hasFlag(0x40) " .. tostring(tile:hasFlag(0x40)))
            log("  tile:getExtra()  " .. tostring(tile:getExtra()))
            log("  tile:getParent() " .. tostring(tile:getParent()))
        end

        -- World lookups by net id / name.
        local localPlayer = world:getLocal()
        if localPlayer ~= nil then
            log(string.format("  getLocal() name=%s posx=%s posy=%s isLocalPlayer=%s",
                tostring(localPlayer.name), tostring(localPlayer.posx),
                tostring(localPlayer.posy), tostring(localPlayer.isLocalPlayer)))
        end

        section("globals against the bound bot")
        log("  getTile(0,0)     " .. tostring(getTile(0, 0) and "table" or "nil"))
        log("  getTiles()       count = " .. tostring(#getTiles()))
        log("  getTilesSafe()   count = " .. tostring(#getTilesSafe()))
        log("  getObjects()     count = " .. tostring(#getObjects()))
        log("  getPlayers()     count = " .. tostring(#getPlayers()))
        log("  getNPCs()        count = " .. tostring(#getNPCs()))
        log("  isWalkable(0,0)  " .. tostring(isWalkable(0, 0)))
        log("  findItem(242)    " .. tostring(findItem(242)))
        log("  getNPC(1)        " .. tostring(getNPC(1)))
        log("  getObject(1)     " .. tostring(getObject(1)))
    end

    --------------------------------------------------------------------------
    -- Inventory
    --------------------------------------------------------------------------

    local inv = getInventory()
    if inv == nil then
        log("no inventory; skipping inventory tour")
    else
        section("inventory")
        log("  itemcount=" .. tostring(inv.itemcount) ..
            " slotcount=" .. tostring(inv.slotcount) ..
            " version=" .. tostring(inv.version))
        log("  used()=" .. tostring(inv:used()) .. " free()=" .. tostring(inv:free()))

        local items = inv:getItems()
        log("  getItems() count = " .. tostring(#items))
        if #items > 0 then
            local first = items[1]
            log(string.format("  first item id=%s name=%s slot=%s",
                tostring(first.id), tostring(first.name), tostring(first.slot)))
            local one = inv:getItem(first.id)
            log("  getItem(" .. tostring(first.id) .. ") count=" .. tostring(one and one.count))
            log("  getItemCount(" .. tostring(first.id) .. ")=" .. tostring(inv:getItemCount(first.id)))
            log("  findItem(" .. tostring(first.id) .. ")=" .. tostring(inv:findItem(first.id)))
            log("  canCollect(" .. tostring(first.id) .. ")=" .. tostring(inv:canCollect(first.id)))
        end
    end

    --------------------------------------------------------------------------
    -- Item database
    --------------------------------------------------------------------------

    section("getInfo / getInfos")
    local info = getInfo(242)   -- World Lock
    if info ~= nil then
        log(string.format("  getInfo(242) name=%s rarity=%s action=%s collision=%s grow=%s",
            tostring(info.name), tostring(info.rarity), tostring(info.action_type),
            tostring(info.collision_type), tostring(info.grow_time)))
        log("  seed_color = " .. (info.seed_color and
            (info.seed_color.r .. "," .. info.seed_color.g .. "," .. info.seed_color.b) or "nil"))
    else
        log("  getInfo(242) -> nil (items.dat not loaded?)")
    end
    log("  getInfo('dirt') -> " .. tostring(getInfo("dirt") and getInfo("dirt").id))
    log("  getInfos() count = " .. tostring(#getInfos()))
    log("  itemName(242)    " .. tostring(itemName(242)))
end

-------------------------------------------------------------------------------
-- Events and timers
-------------------------------------------------------------------------------

section("events / timers")
local fired = { chat = 0, packet = 0 }
addEvent(Event.chat, function(ev) fired.chat = fired.chat + 1 end)
addEvent("packet", function(ev) fired.packet = fired.packet + 1 end)
log("  listeners = " .. tostring(listeners().chat))

local once = after(200, function() log("  after(200) fired") end)
log("  after()   handle=" .. tostring(once))

local ticker
ticker = every(300, function()
    log("  every(300) fired; stopping")
    stopTimer(ticker)
end)
log("  every()   handle=" .. tostring(ticker))

-------------------------------------------------------------------------------
-- Bot actions (only when a live, in-world bot is bound)
-------------------------------------------------------------------------------

if bot ~= nil and bot:isInWorld() then
    section("bot actions against the live world (one pass)")
    local x, y = bot.x, bot.y

    try("say", function() bot:say("[all-api] tour running") end)
    try("setDirection", function() bot:setDirection(false) end)
    try("hit", function() bot:hit(x, y + 1) end)
    try("wrench", function() bot:wrench(x, y) end)
    try("place", function() bot:place(x, y + 1, 0) end)
    try("moveTile", function() bot:moveTile(x, y) end)
    try("moveTo", function() bot:moveTo(0, 0) end)
    try("moveRight", function() bot:moveRight() end)
    try("moveLeft", function() bot:moveLeft() end)
    try("moveUp", function() bot:moveUp() end)
    try("moveDown", function() bot:moveDown() end)
    try("walkTo", function() bot:walkTo(x, y) end)
    try("findWorldPath", function() bot:findWorldPath(x, y) end)
    try("collectObject", function() bot:collectObject(0) end)
    try("sendPacket(type,text)", function() bot:sendPacket(2, "action|input\n|text|\n") end)
    try("sendRaw(GameUpdatePacket)", function()
        local pkt = GameUpdatePacket.new()
        pkt.type = 0
        pkt.netid = bot.netid
        pkt.vec_x = x * 32 + 16
        pkt.vec_y = y * 32 + 16
        bot:sendRaw(pkt)
    end)
    try("respawn", function() bot:respawn() end)
    -- These change session/world state; left commented so a run is repeatable.
    -- try("setSkin",  function() bot:setSkin(3) end)
    -- try("warp",     function() bot:warp("FARM") end)
    -- try("enter",    function() bot:enter() end)
    -- try("retrieve", function() bot:retrieve(x, y) end)
    -- try("getInventory", function() bot:getInventory() end)
    -- try("getWorld",     function() bot:getWorld() end)
    -- try("getLog",       function() bot:getLog() end)
    -- try("getConsole",   function() bot:getConsole() end)
    -- try("runScript",    function() bot:runScript("return 1") end)
    -- try("autofarm", function() bot:autofarm(true) end)   -- queues the composite task
    -- try("autofarm", function() bot:autofarm(false) end)  -- cancels it
end

-------------------------------------------------------------------------------
-- Lifecycle (uncomment to drive the session; left off so re-running is safe)
-------------------------------------------------------------------------------

-- try("connect",    function() bot:connect() end)
-- try("join",       function() bot:join("FARM") end)
-- try("leaveWorld", function() bot:leaveWorld() end)
-- try("disconnect", function() bot:disconnect() end)
--
-- addBot accepts an ltoken under `ltoken`, `token` or `secret`, and returns the
-- new bot object (bot.id is its id):
-- local bot = addBot({ name = "worker1", ltoken = "token|rid|mac|wk" })
-- if bot then bot:connect() end   -- addBot does not spend the login itself
-- try("addBot", function() addBot({ name = "worker1", ltoken = "..." }) end)
--
-- sleep(500) yields the script body; guards must run inside it, not at load:
-- if bot then for i = 1, 3 do bot:moveRight(); sleep(500) end end
-- listenEvents(10)   -- block for events (this engine dispatches every frame)

removeEvents()
section("done")
log("all-api tour complete")
