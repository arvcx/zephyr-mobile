-- Top-row place-and-break: 3 tiles right above the bot, loop until the bag is empty.
-- Edit BLOCK_ID to the block you carry. Runs the same place/punch verbs as the UI FnB card.
local BLOCK_ID = 2 -- Dirt

local function bagCount()
    return getItemCount(BLOCK_ID) or 0
end

local function fg(x, y)
    local t = getTile(x, y)
    if t == nil then return -1 end
    return t.foreground or 0
end

if bot == nil then return end

while bagCount() > 0 do
    local bx = bot:getX()
    local by = bot:getY()
    -- 3 tiles above the bot, left to right: (bx-1,by-1) (bx,by-1) (bx+1,by-1)
    local done = true
    for dx = -1, 1 do
        if bagCount() <= 0 then break end
        local x = bx + dx
        local y = by - 1
        local f = fg(x, y)
        if f == 0 then
            local ok = bot:place(x, y, BLOCK_ID)
            if ok then sleep(300) end
            done = false
        elseif f == BLOCK_ID then
            local ok = bot:punch(x, y)
            if ok then sleep(300) end
            done = false
        end
        -- foreign block / lock / door: never touched
    end
    if done then
        -- No empty tile and no our-block tile: nothing to do this cycle.
        sleep(300)
    end
end

log("top-row pnb finished: bag has no block " .. BLOCK_ID .. " left")
