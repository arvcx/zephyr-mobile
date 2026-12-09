# Script Patterns

These patterns are for shaping generated BotHax Lua scripts. Recheck exact APIs in `bothax-api.md` before finalizing code.

## Base Script Layout

```lua
local CONFIG = {
    enabled = false,
}

local STATE = {
    hook_ids = {},
}

local function cleanup()
    for _, hook_id in ipairs(STATE.hook_ids) do
        RemoveHook(hook_id)
    end
    STATE.hook_ids = {}
end

local function main()
    -- setup hooks, UI, or workers here
end

main()
```

## Hook Registration Pattern

Use stable hook IDs and keep the callback small.

```lua
local HOOK_ID = "feature_name_main"

AddHook(HOOK_ID, "<event_name>", function(payload)
    if not CONFIG.enabled then
        return false
    end

    -- inspect payload here
    return false
end)
```

## Guarded Worker Loop

Long-running logic should be isolated and throttled.

```lua
RunThread(function()
    while CONFIG.enabled do
        local world = GetWorld()
        if world ~= nil then
            -- work here
        end

        Sleep(100)
    end
end)
```

## World and Tile Guard Pattern

Always guard nil-sensitive lookups.

```lua
local world = GetWorld()
if world == nil then
    return
end

local tile = GetTile(target_x, target_y)
if tile == nil then
    return
end

-- consume tile fields only after the guard
```

## Inventory Gate Pattern

Use item checks before sending actions that consume inventory.

```lua
local item_count = GetItemCount(target_item_id)
if item_count <= 0 then
    return
end

local inventory = GetInventory()
if inventory == nil then
    return
end
```

## Packet Send Pattern

Separate payload creation from sending.

```lua
local packet = "action|input\n|text|example"
SendPacket(2, packet)
```

For raw packets, build the structure first and keep the write site obvious.

```lua
local pkt = {
    type = <packet_type>,
    value = <value>,
}

SendPacketRaw(false, pkt)
```

## Variant Pattern

Use a local table for readability.

```lua
local var = {
    [0] = "<event_name>",
    [1] = "<arg1>",
    [2] = "<arg2>",
}

SendVariantList(var)
```

## Classic Dialog Builder Pattern

Build dialog strings in ordered lines and keep IDs stable.

```lua
local lines = {
    "set_default_color|`o",
    "add_label_with_icon|big|Bot Menu``|left|32|",
    "add_spacer|small|",
    "add_text_input|seed_name|`wSeed Name:||30|",
    "add_checkbox|auto_mode|`wEnable Auto Mode``|0|",
    "add_button|save_settings|Save|0|0|",
}

local dialog = table.concat(lines, "\n")
```

Load `dialog-components.md` and `growtopia-colors.md` before adding component-specific lines.

## ImGui Panel Pattern

Use ImGui for tool panels and live toggles. Keep state in locals or tables.

```lua
local UI = {
    enabled = false,
    speed = 10,
    target = "",
}

local function render_menu()
    if ImGui.Begin("BotHax Tool") then
        local changed

        changed, UI.enabled = ImGui.Checkbox("Enable", UI.enabled)
        changed, UI.speed = ImGui.InputFloat("Speed", UI.speed, 1, 5, "%.0f")
        changed, UI.target = ImGui.InputText("Target", UI.target, 64)
    end
    ImGui.End()
end
```

Use `imgui-shortcuts.md` only when the request explicitly targets the custom wrapper style.

## RmlUi Pattern

Treat RmlUi as a document and event system. Load the exact type docs before using properties or methods.

```lua
local context = <resolved_context>
local document = <resolved_document>
local element = <resolved_element>

-- read Context, Document, Element, and Event docs before final code
```

## Networking Pattern

Keep HTTP or request logic isolated from hook callbacks.

```lua
local response = MakeRequest("<url>")
if response == nil then
    return
end

-- inspect response fields documented in HttpResponse
```
