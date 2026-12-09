-- ============================================================
- SURAT BYPASS LOGIN
-- ============================================================
local ACCOUNTS = [[

]]

local SETTINGS = {
    account_file         = "akun.txt", -- hanya dipakai jika ACCOUNTS di atas kosong
    auto_connect         = true,
    delay_between_adds   = 0,
    custom_platform      = "0", -- Jangan di ubah ya, sementara hanya support windows saja

    min_reconnect        = 15,
    max_reconnect        = 25,
    auto_reconnect       = true,

    auto_infect_malady   = true,
    malady_grumbleteeth  = true,
    malady_refresh       = true,
    malady_chicken_feet  = true,

    auto_spam_enabled    = false,
    spam_interval        = 5,
    spam_random_interval = true,
    spam_show_emote      = false,
    spam_use_color       = false,
    spam_randomizer      = false,
    spam_messages        = {
        "y", "ha?", "lol", "sure", "what!", "pleasse", "dontt!!!",
        "ga", "ikeh", "ah", "g", "t", "n", "v", "x", "kk", "hh", "vvv", "xxnx"
    },

    auto_tutorial        = true,
    tutorial_high_level  = true,
    tutorial_random_skin = true,
    tutorial_profile     = true,

    rotation_auto_exch   = true,
    harvest_until_level  = true,
    rotation_enabled     = false,

    debug_pack           = "world_lock_10_pack",
    gem_limit            = 2000000,
    auto_ban             = true,
    dynamic_delay        = true,
    bypass_logon         = false,
}

math.randomseed(os.time())

local function safe_read_file(filePath)
    if not filePath or filePath == "" then return "" end
    local ok, res = pcall(function() return read(filePath) end)
    if ok and type(res) == "string" and res ~= "" then
        return res
    end
    local f = io.open(filePath, "r")
    if f then
        local content = f:read("*a")
        f:close()
        return content or ""
    end
    return ""
end

local function clean_token_value(t)
    if not t then return "" end
    local tk = tostring(t):gsub("^%s+", ""):gsub("%s+$", ""):gsub("[\"']", "")
    local token_param = tk:match("[?&]token=([^&#\r\n\t]+)")
    if token_param then tk = token_param end
    tk = tk:gsub("%%2B", "+"):gsub("%%2b", "+"):gsub("%%2F", "/"):gsub("%%2f", "/")
    tk = tk:gsub("%%3D", "="):gsub("%%3d", "="):gsub("%%20", "+"):gsub(" ", "+")
    if #tk % 4 == 2 then
        tk = tk .. "=="
    elseif #tk % 4 == 3 then
        tk = tk .. "="
    end
    return tk
end

local function resolve_platform(id)
    if Platform and Platform.windows then
        return Platform.windows
    end
    return 0
end

local function parse_account_line(line)
    line = line:gsub("^%s+", ""):gsub("%s+$", "")
    if line == "" or line:sub(1, 1) == "#" or line:sub(1, 2) == "//" then
        return nil, "empty_or_comment"
    end

    local email, token, mac, rid, wk, platform_id, password, growid
    local format_detected = "unknown"

    -- 1. Format Key-Value (e.g. token:...|mac:...|rid:... atau token:...;mac:...)
    if (line:find("mac:") or line:find("token:") or line:find("name:")) and (line:find("|") or line:find(";")) then
        local sep = line:find("|") and "([^|]+)" or "([^;]+)"
        local kv = {}
        for item in string.gmatch(line, sep) do
            local k, v = item:match("^([^:]+):(.*)$")
            if k and v then
                kv[k:lower():gsub("%s+", "")] = v:gsub("^%s+", ""):gsub("%s+$", "")
            end
        end
        if kv["token"] or kv["name"] then
            token       = clean_token_value(kv["token"] or kv["name"])
            email       = kv["display"] or kv["secret"] or kv["email"] or kv["mail"] or "Bot"
            mac         = kv["mac"] or "02:00:00:00:00:00"
            rid         = kv["rid"] or ""
            wk          = kv["wk"] or "NONE0"
            platform_id = "0"
            format_detected = "key_value"
        end
    end

    -- 2. Format yang mengandung pemisah Pipa '|'
    if not token and line:find("|") then
        local parts = {}
        for p in string.gmatch(line, "([^|]+)") do
            local clean_p = p:match("^%s*(.-)%s*$")
            if clean_p and clean_p ~= "" then
                parts[#parts + 1] = clean_p
            end
        end

        -- Subformat 2A: EMAIL|MAC:RID:WK:TOKEN (Format Utama Output gettoken.exe / refreshed_v4_valkey)
        if #parts == 2 and parts[2]:find(":") then
            email = parts[1]
            local rem = parts[2]
            local subparts = {}
            for sp in string.gmatch(rem, "([^:]+)") do
                local clean_sp = sp:match("^%s*(.-)%s*$")
                if clean_sp and clean_sp ~= "" then
                    subparts[#subparts + 1] = clean_sp
                end
            end

            if #subparts >= 9 then
                mac   = string.format("%s:%s:%s:%s:%s:%s", subparts[1], subparts[2], subparts[3], subparts[4], subparts[5], subparts[6])
                rid   = subparts[7]
                wk    = subparts[8]
                local tok_parts = {}
                for i = 9, #subparts do
                    tok_parts[#tok_parts + 1] = subparts[i]
                end
                token = clean_token_value(table.concat(tok_parts, ":"))
                platform_id = "0"
                format_detected = "refreshed_v4_valkey"
            elseif #subparts >= 8 then
                mac   = string.format("%s:%s:%s:%s:%s:%s", subparts[1], subparts[2], subparts[3], subparts[4], subparts[5], subparts[6])
                rid   = subparts[7]
                wk    = "NONE0"
                local tok_parts = {}
                for i = 8, #subparts do
                    tok_parts[#tok_parts + 1] = subparts[i]
                end
                token = clean_token_value(table.concat(tok_parts, ":"))
                platform_id = "0"
                format_detected = "refreshed_v3_standard"
            elseif #parts[2] >= 40 then
                token = clean_token_value(parts[2])
                format_detected = "pipe_email_token"
            end
        end

        -- Subformat 2B: Pipa Multi-Kolom (EMAIL|MAC|RID|WK|TOKEN atau GROWID|EMAIL|MAC|RID|...)
        if not token and #parts >= 3 then
            for _, p in ipairs(parts) do
                if p:find("@") and not email then
                    email = p
                elseif p:find("^%x%x:%x%x:%x%x:%x%x:%x%x:%x%x$") and not mac then
                    mac = p
                elseif #p == 32 and not p:find(":") and not rid then
                    rid = p
                elseif (#p == 32 or p == "NONE0") and p ~= rid and not wk then
                    wk = p
                elseif #p >= 40 and not token then
                    token = clean_token_value(p)
                end
            end
            if token and token ~= "" then
                format_detected = "pipe_multi_column"
            end
        end

        -- Subformat 2C: EMAIL|TOKEN murni (2 kolom pipa)
        if not token and #parts == 2 and parts[1]:find("@") and #parts[2] >= 40 then
            email = parts[1]
            token = clean_token_value(parts[2])
            format_detected = "pipe_email_token"
        end

        -- Subformat 2D: GROWID|PASSWORD (2 kolom pipa)
        if not token and #parts == 2 and not parts[1]:find("@") and #parts[2] < 64 then
            growid   = parts[1]
            password = parts[2]
            format_detected = "legacy_credentials"
        end
    end

    -- 3. Format Menggunakan Pemisah Kolon ':' Murni (Tanpa tanda pipa '|')
    -- Contoh: user@gmail.com:02:00:00:00:00:00:RID:WK:TOKEN
    -- Atau: user@gmail.com:TOKEN
    -- Atau: GROWID:PASSWORD
    if not token and not growid and not line:find("|") and line:find(":") then
        local subparts = {}
        for sp in string.gmatch(line, "([^:]+)") do
            local clean_sp = sp:match("^%s*(.-)%s*$")
            if clean_sp and clean_sp ~= "" then
                subparts[#subparts + 1] = clean_sp
            end
        end

        -- Format 3A: Kolon Lengkap dengan MAC (email : 6-part mac : rid : wk : token)
        -- Total minimal 10 parts: [1]=email, [2..7]=mac, [8]=rid, [9]=wk, [10..]=token
        if #subparts >= 10 and subparts[1]:find("@") then
            email = subparts[1]
            mac   = string.format("%s:%s:%s:%s:%s:%s", subparts[2], subparts[3], subparts[4], subparts[5], subparts[6], subparts[7])
            rid   = subparts[8]
            wk    = subparts[9]
            local tok_parts = {}
            for i = 10, #subparts do
                tok_parts[#tok_parts + 1] = subparts[i]
            end
            token = clean_token_value(table.concat(tok_parts, ":"))
            platform_id = "0"
            format_detected = "colon_full_format"

        -- Format 3B: Kolon dengan MAC tanpa WK (email : 6-part mac : rid : token)
        -- Total minimal 9 parts: [1]=email, [2..7]=mac, [8]=rid, [9..]=token
        elseif #subparts >= 9 and subparts[1]:find("@") then
            email = subparts[1]
            mac   = string.format("%s:%s:%s:%s:%s:%s", subparts[2], subparts[3], subparts[4], subparts[5], subparts[6], subparts[7])
            rid   = subparts[8]
            wk    = "40db4045f2d8c572efe8c4a060605726"
            local tok_parts = {}
            for i = 9, #subparts do
                tok_parts[#tok_parts + 1] = subparts[i]
            end
            token = clean_token_value(table.concat(tok_parts, ":"))
            platform_id = "0"
            format_detected = "colon_no_wk_format"

        -- Format 3C: EMAIL:TOKEN (hanya email dan token dipisah kolon)
        elseif subparts[1]:find("@") and #subparts >= 2 then
            email = subparts[1]
            local tok_parts = {}
            for i = 2, #subparts do
                tok_parts[#tok_parts + 1] = subparts[i]
            end
            local cand_token = table.concat(tok_parts, ":")
            if #cand_token >= 40 then
                token = clean_token_value(cand_token)
                format_detected = "colon_email_token"
            end

        -- Format 3D: GROWID:PASSWORD
        elseif #subparts == 2 and not subparts[1]:find("@") and #subparts[2] < 64 then
            growid   = subparts[1]
            password = subparts[2]
            format_detected = "legacy_credentials_colon"
        end
    end

    -- 4. Format 1 Kolom / RAW Token
    if not token and not growid then
        local trimmed = line:match("^%s*(.-)%s*$")
        if trimmed:sub(1, 5) == "@rja_" then
            growid   = trimmed
            password = "xxxx"
            format_detected = "rja_token_account"
        elseif #trimmed >= 64 then
            token    = clean_token_value(trimmed)
            email    = "TokenBot_" .. tostring(math.random(1000, 9999))
            format_detected = "raw_token"
        end
    end

    -- Kembalikan Hasil Ekstraksi
    if token and token ~= "" then
        return {
            is_token  = true,
            display   = email or "Bot",
            secret    = email or "Bot",
            name      = token,
            token     = token,
            mac       = mac or "02:00:00:00:00:00",
            rid       = rid or "",
            wk        = (wk and wk ~= "" and wk ~= "NONE0") and wk or "40db4045f2d8c572efe8c4a060605726",
            platform  = 0,
            connect   = SETTINGS.auto_connect,
        }, format_detected
    elseif growid and growid ~= "" then
        return {
            is_token  = false,
            growid    = growid,
            password  = password or "xxxx",
            platform  = 0,
        }, format_detected
    end

    return nil, "unrecognized_format"
end

local accounts_data = ""
local source_label = ""

if ACCOUNTS and ACCOUNTS:gsub("%s+", "") ~= "" then
    accounts_data = ACCOUNTS
    source_label = "ACCOUNTS (paste di dalam script)"
else
    accounts_data = safe_read_file(SETTINGS.account_file)
    if accounts_data == "" or accounts_data:gsub("%s+", "") == "" then
        local candidate_fallbacks = { "sukses.txt", "2akun.txt", "READY.txt", "akun.txt" }
        for _, fname in ipairs(candidate_fallbacks) do
            if fname ~= SETTINGS.account_file then
                local try_data = safe_read_file(fname)
                if try_data ~= "" and try_data:gsub("%s+", "") ~= "" then
                    accounts_data = try_data
                    SETTINGS.account_file = fname
                    break
                end
            end
        end
    end
    source_label = SETTINGS.account_file
end

if accounts_data == "" or accounts_data:gsub("%s+", "") == "" then
    print("[FATAL] Tidak ada akun ditemukan! Paste akun ke variabel ACCOUNTS di bagian atas script, atau sediakan file akun.txt / sukses.txt / 2akun.txt / READY.txt")
    return
end

print(string.format("[INFO] Membaca akun dari: %s\n", source_label))

local total_added   = 0
local total_failed  = 0
local format_stats  = {}

for raw_line in accounts_data:gmatch("[^\r\n]+") do
    local acc_info, detected_fmt = parse_account_line(raw_line)

    if acc_info then
        local bot = nil

        if acc_info.is_token then
            local bot_options = {
                ["display"]  = acc_info.display,
                ["secret"]   = acc_info.secret,
                ["name"]     = acc_info.name,
                ["token"]    = acc_info.token or acc_info.name,
                ["mac"]      = acc_info.mac,
                ["rid"]      = acc_info.rid,
                ["wk"]       = acc_info.wk,
                ["wako"]     = acc_info.wk,
                ["platform"] = 0,
                ["connect"]  = acc_info.connect,
            }

            local ok, res = pcall(function() return addBot(bot_options) end)
            if ok and res then
                bot = res
            else
                local ok2, res2 = pcall(function()
                    return addBot(acc_info.name, "xxxx", acc_info.mac, acc_info.rid, 0)
                end)
                if ok2 and res2 then
                    bot = res2
                else
                    local ok3, res3 = pcall(function()
                        return addTokenBot(acc_info.name)
                    end)
                    if ok3 and res3 then bot = res3 end
                end
            end
        else
            local ok, res = pcall(function()
                return addBot(acc_info.growid, acc_info.password)
            end)
            if ok and res then bot = res end
        end

        if bot then
            total_added = total_added + 1
            format_stats[detected_fmt] = (format_stats[detected_fmt] or 0) + 1

            pcall(function()
                bot.min_reconnect  = SETTINGS.min_reconnect
                bot.max_reconnect  = SETTINGS.max_reconnect
                bot.auto_reconnect = SETTINGS.auto_reconnect
            end)

            pcall(function()
                local malady = bot.auto_malady
                if malady then
                    malady.enabled           = SETTINGS.auto_infect_malady
                    malady.auto_grumbleteeth = SETTINGS.malady_grumbleteeth
                    malady.auto_refresh      = SETTINGS.malady_refresh
                    malady.auto_chicken_feet = SETTINGS.malady_chicken_feet
                end
            end)

            pcall(function()
                local spam = bot.auto_spam
                if spam then
                    spam.enabled         = SETTINGS.auto_spam_enabled
                    spam.random_interval = SETTINGS.spam_random_interval
                    spam.show_emote      = SETTINGS.spam_show_emote
                    spam.randomizer      = SETTINGS.spam_randomizer
                    spam.interval        = SETTINGS.spam_interval
                    spam.use_color       = SETTINGS.spam_use_color

                    if spam.messages and SETTINGS.spam_messages then
                        for _, msg in ipairs(SETTINGS.spam_messages) do
                            pcall(function() spam.messages:add(msg) end)
                        end
                    end
                end
            end)

            pcall(function()
                local tut = bot.auto_tutorial
                if tut then
                    tut.enabled            = SETTINGS.auto_tutorial
                    tut.set_high_level     = SETTINGS.tutorial_high_level
                    tut.set_random_skin    = SETTINGS.tutorial_random_skin
                    tut.set_random_profile = SETTINGS.tutorial_profile
                end
            end)

            pcall(function()
                if bot.rotation then
                    bot.rotation.auto_exchange       = SETTINGS.rotation_auto_exch
                    bot.rotation.harvest_until_level = SETTINGS.harvest_until_level
                    bot.rotation.enabled             = SETTINGS.rotation_enabled
                end
            end)

            pcall(function()
                bot.bypass_logon  = SETTINGS.bypass_logon
                bot.gem_limit     = SETTINGS.gem_limit
                bot.auto_ban      = SETTINGS.auto_ban
                bot.dynamic_delay = SETTINGS.dynamic_delay
                if bot.setPack then
                    bot:setPack(SETTINGS.debug_pack)
                end
            end)

            if SETTINGS.auto_connect then
                pcall(function()
                    if bot.connect then bot:connect() end
                end)
            end

            local label = acc_info.display or acc_info.growid or "Bot"
            print(string.format("[%03d] [SUKSES] %-30s | Format: %s", total_added, label, detected_fmt))

            if SETTINGS.delay_between_adds > 0 then
                sleep(SETTINGS.delay_between_adds)
            end
        else
            total_failed = total_failed + 1
            print(string.format("[GAGAL] %s", raw_line:sub(1, 50)))
        end
    else
        if detected_fmt ~= "empty_or_comment" then
            total_failed = total_failed + 1
            print(string.format("[SKIP] Format tidak dikenali: %s", raw_line:sub(1, 50)))
        end
    end
end

print("\n================== RINGKASAN ==================")
print(string.format("Total Bot Berhasil : %d", total_added))
print(string.format("Total Gagal/Skip   : %d", total_failed))
for fmt_name, count in pairs(format_stats) do
    print(string.format("  • %-20s : %d", fmt_name, count))
end
print("===============================================\n")