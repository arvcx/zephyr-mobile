local input_text = [[
EMAIL|MAC|RID|WK|TOKEN
]]

-- ============================================================================
-- CONFIG
-- ============================================================================
local min_reconnect_interval = 15
local max_reconnect_interval = 25
local delay_add              = 0
socks_bypass = false

-- ============================================================================
-- PARSER
-- ============================================================================
--- Parse satu baris jadi tabel { email, token, mac, rid, wk }
--- Format: email|mac1:mac2:mac3:mac4:mac5:mac6:rid:wk:token
---@param line string
---@return table|nil
local function parse_line(line)
    local email, rest = line:match("^([^|]+)|(.+)$")
    if not email or not rest then
        return nil
    end

    local seg = {}
    for s in string.gmatch(rest, "([^:]+)") do
        seg[#seg + 1] = s
    end

    -- Butuh minimal 9 bagian: 6 MAC + rid + wk + token
    if #seg < 9 then
        return nil
    end

    local mac   = table.concat({ seg[1], seg[2], seg[3], seg[4], seg[5], seg[6] }, ":")
    local rid   = seg[7]
    local wk    = seg[8]
    -- token digabung ulang biar aman kalau ada ':' (base64 sebenarnya gak ada)
    local token = table.concat(seg, ":", 9)

    return {
        email = email,
        token = token,
        mac   = mac,
        rid   = rid,
        wk    = wk,
    }
end

-- ============================================================================
-- BOT LOGIN
-- ============================================================================
for line in string.gmatch(input_text, "([^\r\n]+)") do
    local data = parse_line(line)

    if data then
        local information = {
            ["display"]  = data.email,
            ["secret"]   = data.email,
            ["name"]     = data.token,
            ["mac"]      = data.mac,
            ["rid"]      = data.rid,
            ["wk"]       = data.wk,
            ["platform"] = 0,
        }
        local bot = addBot(information)

        -- Reconnect config
        bot.min_reconnect = min_reconnect_interval
        bot.max_reconnect = max_reconnect_interval
        bot:getConsole().enabled = true

        -- Login settings
        bot.bypass_logon = socks_bypass

        if delay_add > 0 then
            sleep(delay_add)
        end
    end
end