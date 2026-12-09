local input_text = [[

]]

-- EMAIL|LTOKEN|MAC|RID|WK

for line in string.gmatch(input_text, "([^\r\n]+)") do
    local email, token, mac, rid, wk = line:match("([^|]+)|([^|]+)|([^|]+)|([^|]+)|([^|]+)")
    local information = {
        ["display"] = email,
        ["secret"] = email,
        ["name"] = token,
        ["rid"] = rid,
        ["mac"] = mac,
        ["wk"] = wk,
        ["platform"] = 2,
    }

    -- 0 windows
    -- 1 ios
    -- 2 macos
    -- 4 android

    local bot = addBot(information)
    sleep(100)
    bot:getConsole().enabled = true
    sleep(50)
end