local input_text = [[
PASTE THE RESPONSE RECEIVED FROM THE BOT HERE
]]

for line in string.gmatch(input_text, "([^\r\n]+)") do
    local fields = {}
    for value in string.gmatch(line .. "|", "(.-)|") do
        table.insert(fields, value)
    end

    local code = fields[1]
    local token = fields[2]
    local mac = fields[3]
    local rid = fields[4]
    local platform = fields[5]
    local vid = fields[6]
    local platform_id = tonumber(string.match(platform or "", "^%d+"))

    local information = {
        ["secret"] = code,
        ["name"] = token,
        ["mac"] = mac,
        ["rid"] = rid,
        ["platform"] = platform_id,
    }

    if (platform_id == 1 or platform_id == 2) and vid and vid ~= "" then
        information["vid"] = vid
    end

    if platform_id == 1 or platform_id == 4 then
        information["wk"] = "NONE0"
    end

    bot = addBot(information)
    bot:getConsole().enabled = true
    bot.bypass_logon = false -- Set to true to enable bypass logon.
end