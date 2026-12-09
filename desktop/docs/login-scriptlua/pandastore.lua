local input_text = [[
EMAIL|MAC|RID|TOKEN
]]
-- Format yang didukung (satu akun per baris):
--   EMAIL|MAC|RID|TOKEN
--   EMAIL|TOKEN|MAC|RID|WK
--   EMAIL|MAC:RID:WK:TOKEN
-- Tambahkan |0 / |1 / |2 / |4 (atau |windows / |ios / |macos / |android)
-- di akhir baris untuk memaksa platform akun itu.
-- ============================================================================
-- SCRIPT SETTINGS & CONFIGURATION
-- ============================================================================
local auto_infect_malady      = false
local min_reconnect_interval  = 15
local max_reconnect_interval  = 25
local delay_add               = 0
local gem_limit               = 2000000
local debug_pack              = "world_lock_10_pack"
-- List of messages for auto spam
local spam_messages = {
    "aaa", "bbb", "ccc", "ddd", "eee", "fff", "ggg", "hhh"
}
-- ============================================================================
-- AUTO PLATFORM
-- 0 = windows, 1 = ios, 2 = macos, 4 = android
-- ============================================================================
local platform_default = 4
-- Paksa platform untuk domain email tertentu (opsional), contoh:
--   ["jimel.com"] = 2,
local platform_by_domain = {
}
local platform_by_name = {
    windows = 0,
    win     = 0,
    ios     = 1,
    macos   = 2,
    mac     = 2,
    android = 4,
}
-- ============================================================================
-- HELPER FUNCTIONS
-- ============================================================================
math.randomseed(os.time())

local function generate_random_password(length)
    local charset = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
    local password = ""
    for _ = 1, length do
        local rand = math.random(1, #charset)
        password = password .. charset:sub(rand, rand)
    end
    return password
end

local function normalize_platform(value)
    if value == nil then
        return nil
    end
    local text = tostring(value):lower():gsub("%s+", "")
    if text == "" then
        return nil
    end
    local number = tonumber(text)
    if number == 0 or number == 1 or number == 2 or number == 4 then
        return number
    end
    return platform_by_name[text]
end

--- Deteksi platform dari data device pada baris token:
---   wk bukan NONE0  -> registry Windows (NONE1/NONE2 juga Windows)
---   wk NONE0 + MAC 02:00:00:00:00:00 -> Android/iOS (default Android)
---   wk NONE0 + MAC asli             -> macOS
--- iOS tidak punya penanda sendiri; paksa lewat |1 atau platform_by_domain.
---@param email string
---@param mac string
---@param wk string
---@return number
local function detect_platform(email, mac, wk)
    local domain = tostring(email or ""):match("@([%w%.%-]+)$")
    if domain and platform_by_domain[domain:lower()] then
        return platform_by_domain[domain:lower()]
    end

    local wk_text = tostring(wk or ""):upper()
    local mac_text = tostring(mac or ""):lower()
    local mobile_mac = (mac_text == "" or mac_text == "02:00:00:00:00:00")

    if wk_text == "" then
        if mobile_mac then
            return platform_default
        end
        return 0
    end
    if wk_text ~= "NONE0" then
        return 0
    end
    if mobile_mac then
        return platform_default
    end
    return 2
end

--- Parse satu baris jadi tabel { email, token, mac, rid, wk, platform }
--- Mendukung tiga format:
---   Format 1: email|token|mac|rid|wk[|platform]
---   Format 2: email|mac:rid:wk:token[|platform]
---   Format 3: email|mac|rid|token
---@param line string
---@return table|nil
local function parse_line(line)
    local parts = {}
    for field in string.gmatch(line, "([^|]+)") do
        parts[#parts + 1] = field
    end

    if #parts < 2 then
        return nil
    end

    local email = parts[1]
    local platform
    if #parts >= 3 then
        platform = normalize_platform(parts[#parts])
    end

    -- Format 2: field kedua digabung dengan ':'
    if #parts <= 3 then
        local seg = {}
        for s in string.gmatch(parts[2], "([^:]+)") do
            seg[#seg + 1] = s
        end
        -- Butuh minimal 9 bagian: 6 MAC + rid + wk + token
        if #seg >= 9 then
            return {
                email = email,
                token = table.concat(seg, ":", 9),
                mac   = table.concat({ seg[1], seg[2], seg[3], seg[4], seg[5], seg[6] }, ":"),
                rid   = seg[7],
                wk    = seg[8],
                platform = platform,
            }
        end
        return nil
    end

    -- Format 1
    if #parts >= 5 then
        return {
            email = email,
            token = parts[2],
            mac   = parts[3],
            rid   = parts[4],
            wk    = parts[5],
            platform = platform,
        }
    end

    -- Format 3: email|mac|rid|token (urutan header)
    local mac_index
    for index = 2, #parts do
        if parts[index]:match("^%x%x:%x%x:%x%x:%x%x:%x%x:%x%x$") then
            mac_index = index
            break
        end
    end
    if not mac_index then
        return nil
    end

    local rest = {}
    for index = 2, #parts do
        if index ~= mac_index then
            rest[#rest + 1] = parts[index]
        end
    end
    if #rest < 2 then
        return nil
    end
    local token, rid = rest[1], rest[2]
    if #rid > #token then
        token, rid = rid, token
    end
    return {
        email = email,
        token = token,
        mac   = parts[mac_index],
        rid   = rid,
        wk    = "",
        platform = platform,
    }
end
-- ============================================================================
-- BOT ADDITION & INITIALIZATION
-- ============================================================================
for line in string.gmatch(input_text, "([^\r\n]+)") do
    local data = parse_line(line)

    if data then
        local email, token, mac, rid, wk = data.email, data.token, data.mac, data.rid, data.wk
        local platform = data.platform or detect_platform(email, mac, wk)

        -- Generate random password for bot instance
        local password = generate_random_password(12)
        local information = {
            ["display"]  = email,
            ["secret"]   = email,
            ["name"]     = token,
            ["mac"]      = mac,
            ["rid"]      = rid,
            ["wk"]       = wk,
            ["platform"] = platform,
        }
        local bot = addBot(information)

        -- Reconnect configurations
        bot.min_reconnect = min_reconnect_interval
        bot.max_reconnect = max_reconnect_interval
        bot:getConsole().enabled = true
        -- Malady auto settings
        local malady = bot.auto_malady
        malady.enabled = auto_infect_malady
        malady.auto_grumbleteeth = true
        malady.auto_refresh = true
        malady.auto_chicken_feet = true
        -- Auto spam settings
        local spam = bot.auto_spam
        spam.random_interval = true
        spam.show_emote = false
        spam.randomizer = false
        spam.interval = 5
        spam.use_color = false
        local messages = spam.messages
        for _, msg in ipairs(spam_messages) do
            messages:add(msg)
        end
        -- Auto tutorial settings
        local tutorial = bot.auto_tutorial
        tutorial.enabled = true
        tutorial.set_high_level = true
        tutorial.set_random_skin = true
        tutorial.set_random_profile = true
        -- Rotation settings
        bot.rotation.auto_exchange = true
        bot.rotation.harvest_until_level = true
        bot.rotation.enabled = false
        -- General bot settings
        bot.bypass_logon = false
        bot:setPack(debug_pack)
        bot.gem_limit = gem_limit
        bot.auto_ban = false
        bot.dynamic_delay = false
        if delay_add > 0 then
            sleep(delay_add)
        end
    end
end