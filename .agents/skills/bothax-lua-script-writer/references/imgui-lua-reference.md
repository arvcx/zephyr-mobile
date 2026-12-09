# ImGui Lua Functions Reference

## Introduction

This document provides a comprehensive reference for Dear ImGui functions in Lua bindings, tailored to the context of a provided Lua script (likely a cheat tool GUI for Growtopia). Dear ImGui is a bloat-free immediate-mode GUI library for C++, with Lua bindings exposing nearly all functions (~300 out of 400+ in C++). This reference covers:

- **Functions Used in Script**: Functions explicitly used in the provided Lua code (`MainMenu()`), such as `Begin`, `Checkbox`, `InputText`, etc.
- **Additional Common Functions**: Other ImGui functions commonly supported in Lua bindings like **cimgui** or **love-imgui**, based on [Dear ImGui GitHub](https://github.com/ocornut/imgui), [cimgui](https://github.com/cimgui/cimgui), and [LuaJIT-ImGui](https://github.com/sonoro1234/LuaJIT-ImGui).
- **Lua Binding Notes**:
  - Naming: Uses `ImGui.FunctionName()` (capitalized module, e.g., `ImGui.Begin`).
  - Pointers/Out-params: Handled via multiple return values (e.g., `changed, newValue = ImGui.Checkbox(...)`).
  - Vectors: Use `ImVec2(x, y)` or tables `{x=1, y=2}`.
  - Unsupported: Some C++ overloads or internal functions may be unavailable; check binding-specific docs (e.g., `definitions.lua` in cimgui).

**Sources**:
- Dear ImGui repo: [imgui.h](https://github.com/ocornut/imgui/blob/master/imgui.h)
- Binding references: [cimgui](https://github.com/cimgui/cimgui), [love-imgui](https://github.com/slages/love-imgui), [imgui_lua_bindings](https://github.com/megumumpkin/imgui_lua_bindings)
- Demo: Use `ImGui.ShowDemoWindow()` to explore features interactively.

**Last Updated**: October 24, 2025

## Functions Used in Provided Script

These functions are directly used in the `MainMenu()` Lua script, organized by category with examples from the script and aligned with Dear ImGui documentation.

### Window Management

| Function | Description | Lua Signature | Returns | Script Example |
|----------|-------------|---------------|---------|----------------|
| `ImGui.SetNextWindowSize(size)` | Sets size for next window before `Begin`. | `ImGui.SetNextWindowSize(size)` | - | `ImGui.SetNextWindowSize(WindowSize)`<br>`ImGui.SetNextWindowSize(ImVec2(300, 370))` |
| `ImGui.Begin(name, open?, flags?)` | Begins a window with name, optional open state, and flags. | `ImGui.Begin(name, open, flags)` | `open, visible` (bools) | `if ImGui.Begin('CreativePS - Proxy (Made by Duxii & Screamy)', true, ImGui.WindowFlags.Resize) then ... end` |
| `ImGui.End()` | Ends current window. | `ImGui.End()` | - | `ImGui.End()` |
| `ImGui.GetWindowSize()` | Gets current window size. | `ImGui.GetWindowSize()` | `ImVec2` | `local CurrentSize = ImGui.GetWindowSize()` |

### Tab Bar

| Function | Description | Lua Signature | Returns | Script Example |
|----------|-------------|---------------|---------|----------------|
| `ImGui.BeginTabBar(id, flags?)` | Begins tab bar for grouping content. | `ImGui.BeginTabBar(id, flags)` | `bool` | `if ImGui.BeginTabBar("tabs") then ... end` |
| `ImGui.EndTabBar()` | Ends tab bar. | `ImGui.EndTabBar()` | - | `ImGui.EndTabBar()` |
| `ImGui.BeginTabItem(label, open?, flags?)` | Begins a tab item. | `ImGui.BeginTabItem(label, open, flags)` | `open` (bool) | `if ImGui.BeginTabItem("Cheats") then ... end` |
| `ImGui.EndTabItem()` | Ends tab item. | `ImGui.EndTabItem()` | - | `ImGui.EndTabItem()` |

### Columns & Layout

| Function | Description | Lua Signature | Returns | Script Example |
|----------|-------------|---------------|---------|----------------|
| `ImGui.Columns(count, id?, border?)` | Divides window into columns (deprecated; prefer tables). | `ImGui.Columns(count, id, border)` | - | `ImGui.Columns(4, nil, false)` |
| `ImGui.NextColumn()` | Moves to next column. | `ImGui.NextColumn()` | - | `ImGui.NextColumn()`<br>`ImGui.NextColumn(2)` |
| `ImGui.SameLine(offset?, spacing?)` | Places next item on same line. | `ImGui.SameLine(offset, spacing)` | - | `ImGui.SameLine()` |
| `ImGui.Spacing()` | Adds vertical spacing. | `ImGui.Spacing()` | - | `ImGui.Spacing()` |
| `ImGui.NewLine()` | Adds newline. | `ImGui.NewLine()` | - | `ImGui.NewLine()` |

### Text & Labels

| Function | Description | Lua Signature | Returns | Script Example |
|----------|-------------|---------------|---------|----------------|
| `ImGui.Text(text)` | Displays non-interactive text. | `ImGui.Text(text)` | - | `ImGui.Text("Fast Toggles:")` |

### Checkboxes

| Function | Description | Lua Signature | Returns | Script Example |
|----------|-------------|---------------|---------|----------------|
| `ImGui.Checkbox(label, value)` | Checkbox toggle. | `ImGui.Checkbox(label, value)` | `changed, newValue` (bools) | `local changed, newValue = ImGui.Checkbox(option, CheatStates[option])` |

### Buttons

| Function | Description | Lua Signature | Returns | Script Example |
|----------|-------------|---------------|---------|----------------|
| `ImGui.Button(label, size?)` | Standard button. | `ImGui.Button(label, size)` | `bool` (clicked) | `if ImGui.Button("Convert BGL to DL") then ... end` |

### Input Fields

| Function | Description | Lua Signature | Returns | Script Example |
|----------|-------------|---------------|---------|----------------|
| `ImGui.InputText(label, text, max_length?, flags?)` | Single-line text input. | `ImGui.InputText(label, text, max_length, flags)` | `changed, newText` | `local changed, NewTextPull = ImGui.InputText("##PullText", TextPull, 121)` |
| `ImGui.InputFloat(label, value, step?, step_fast?, format?, flags?)` | Float input. | `ImGui.InputFloat(label, value, step, step_fast, format, flags)` | `changed, newValue` | `changed, SbCount = ImGui.InputFloat("##Count", SbCount, 1, 1, "%.0f")` |

### Color Editors

| Function | Description | Lua Signature | Returns | Script Example |
|----------|-------------|---------------|---------|----------------|
| `ImGui.ColorEdit4(label, col, flags?)` | RGBA color editor. | `ImGui.ColorEdit4(label, col, flags)` | `changed, r, g, b, a` | `local changed, newSkinColor = ImGui.ColorEdit4("##SkinColor", SavedSkinColor)` |

### Child Windows

| Function | Description | Lua Signature | Returns | Script Example |
|----------|-------------|---------------|---------|----------------|
| `ImGui.BeginChild(id, size?, border?, flags?)` | Begins child window (scrollable region). | `ImGui.BeginChild(id, size, border, flags)` | `bool` | `ImGui.BeginChild("SpinLogsChild", ImVec2(0, 250), true)` |
| `ImGui.EndChild()` | Ends child window. | `ImGui.EndChild()` | - | `ImGui.EndChild()` |

## Additional Common ImGui Functions

These functions are commonly supported in Lua bindings (e.g., cimgui, love-imgui) but not used in the provided script. They are included for completeness, based on Dear ImGui documentation and binding generators (e.g., cimgui's `definitions.lua`).

### Core Functions

| Function | Description | Lua Signature | Returns | Example |
|----------|-------------|---------------|---------|---------|
| `ImGui.NewFrame()` | Starts a new ImGui frame. | `ImGui.NewFrame()` | - | `ImGui.NewFrame()` |
| `ImGui.EndFrame()` | Ends the ImGui frame. | `ImGui.EndFrame()` | - | `ImGui.EndFrame()` |
| `ImGui.Render()` | Renders frame to draw lists. | `ImGui.Render()` | - | `ImGui.Render()` |
| `ImGui.GetVersion()` | Gets ImGui version string. | `ImGui.GetVersion()` | `string` | `local ver = ImGui.GetVersion()` |
| `ImGui.ShowDemoWindow(open?)` | Shows interactive demo window. | `ImGui.ShowDemoWindow(open)` | `open` (bool) | `ImGui.ShowDemoWindow(true)` |
| `ImGui.GetTime()` | Gets time since app start. | `ImGui.GetTime()` | `float` | `local t = ImGui.GetTime()` |
| `ImGui.GetFrameCount()` | Gets current frame count. | `ImGui.GetFrameCount()` | `int` | `local frame = ImGui.GetFrameCount()` |
| `ImGui.GetIO()` | Gets IO structure (input state). | `ImGui.GetIO()` | `io_table` | `local io = ImGui.GetIO()` |

### Menus

| Function | Description | Lua Signature | Returns | Example |
|----------|-------------|---------------|---------|---------|
| `ImGui.BeginMainMenuBar()` | Begins main menu bar. | `ImGui.BeginMainMenuBar()` | `bool` | `if ImGui.BeginMainMenuBar() then ... ImGui.EndMainMenuBar() end` |
| `ImGui.EndMainMenuBar()` | Ends main menu bar. | `ImGui.EndMainMenuBar()` | - | `ImGui.EndMainMenuBar()` |
| `ImGui.BeginMenu(label, enabled?)` | Begins menu. | `ImGui.BeginMenu(label, enabled)` | `bool` | `if ImGui.BeginMenu("File") then ... ImGui.EndMenu() end` |
| `ImGui.EndMenu()` | Ends menu. | `ImGui.EndMenu()` | - | `ImGui.EndMenu()` |
| `ImGui.MenuItem(label, shortcut?, selected?, enabled?)` | Menu item (button-like). | `ImGui.MenuItem(label, shortcut, selected, enabled)` | `selected` (bool) | `if ImGui.MenuItem("Open", "Ctrl+O") then ... end` |

### Sliders & Drags

| Function | Description | Lua Signature | Returns | Example |
|----------|-------------|---------------|---------|---------|
| `ImGui.SliderFloat(label, value, min, max, format?, flags?)` | Float slider. | `ImGui.SliderFloat(label, value, min, max, format, flags)` | `changed, newValue` | `local val = ImGui.SliderFloat("Slider", 0.5, 0, 1)` |
| `ImGui.SliderInt(label, value, min, max, format?)` | Int slider. | `ImGui.SliderInt(label, value, min, max, format)` | `changed, newValue` | `local val = ImGui.SliderInt("Int", 5, 0, 10)` |
| `ImGui.DragFloat(label, value, speed?, min?, max?, format?, flags?)` | Draggable float. | `ImGui.DragFloat(label, value, speed, min, max, format, flags)` | `changed, newValue` | `local val = ImGui.DragFloat("Drag", 0.5, 0.1)` |
| `ImGui.DragInt(label, value, speed?, min?, max?, format?)` | Draggable int. | `ImGui.DragInt(label, value, speed, min, max, format)` | `changed, newValue` | `local val = ImGui.DragInt("DragInt", 5, 1)` |

### Combo Boxes & Lists

| Function | Description | Lua Signature | Returns | Example |
|----------|-------------|---------------|---------|---------|
| `ImGui.BeginCombo(label, preview_value, flags?)` | Begins combo box. | `ImGui.BeginCombo(label, preview_value, flags)` | `bool` (open) | `if ImGui.BeginCombo("Combo", "Select") then ... ImGui.EndCombo() end` |
| `ImGui.EndCombo()` | Ends combo box. | `ImGui.EndCombo()` | - | `ImGui.EndCombo()` |
| `ImGui.Combo(label, current_item?, items, popup_max_height_in_items?)` | Simple combo from array. | `ImGui.Combo(label, current_item, items, height)` | `current_item` (int) | `local item = ImGui.Combo("Combo", 0, {"A", "B"})` |
| `ImGui.BeginListBox(label, size?)` | Begins list box. | `ImGui.BeginListBox(label, size)` | `bool` | `if ImGui.BeginListBox("List") then ... ImGui.EndListBox() end` |
| `ImGui.EndListBox()` | Ends list box. | `ImGui.EndListBox()` | - | `ImGui.EndListBox()` |

### Tooltips & Popups

| Function | Description | Lua Signature | Returns | Example |
|----------|-------------|---------------|---------|---------|
| `ImGui.BeginTooltip()` | Begins tooltip. | `ImGui.BeginTooltip()` | `bool` | `if ImGui.BeginTooltip() then ... ImGui.EndTooltip() end` |
| `ImGui.EndTooltip()` | Ends tooltip. | `ImGui.EndTooltip()` | - | `ImGui.EndTooltip()` |
| `ImGui.SetTooltip(text)` | Simple tooltip. | `ImGui.SetTooltip(text)` | - | `ImGui.SetTooltip("Hover tip")` |
| `ImGui.BeginPopup(id, flags?)` | Begins popup modal. | `ImGui.BeginPopup(id, flags)` | `bool` | `if ImGui.BeginPopup("Popup") then ... ImGui.EndPopup() end` |
| `ImGui.EndPopup()` | Ends popup. | `ImGui.EndPopup()` | - | `ImGui.EndPopup()` |
| `ImGui.OpenPopup(id, flags?)` | Opens popup. | `ImGui.OpenPopup(id, flags)` | - | `ImGui.OpenPopup("MyPopup")` |
| `ImGui.BeginPopupModal(name, opened?, flags?)` | Modal popup. | `ImGui.BeginPopupModal(name, opened, flags)` | `opened` (bool) | `if ImGui.BeginPopupModal("Modal", true) then ... ImGui.EndPopup() end` |

### Style & Colors

| Function | Description | Lua Signature | Returns | Example |
|----------|-------------|---------------|---------|---------|
| `ImGui.PushStyleColor(idx, col)` | Pushes style color. | `ImGui.PushStyleColor(idx, col)` | - | `ImGui.PushStyleColor(ImGui.Col_Button, ImVec4(1,0,0,1))` |
| `ImGui.PopStyleColor(count?)` | Pops style colors. | `ImGui.PopStyleColor(count)` | - | `ImGui.PopStyleColor()` |
| `ImGui.PushStyleVar(idx, val)` | Pushes style variable. | `ImGui.PushStyleVar(idx, val)` | - | `ImGui.PushStyleVar(ImGui.StyleVar_WindowPadding, 10)` |
| `ImGui.PopStyleVar(count?)` | Pops style vars. | `ImGui.PopStyleVar(count)` | - | `ImGui.PopStyleVar()` |
| `ImGui.StyleColorsDark(style?)` | Applies dark theme. | `ImGui.StyleColorsDark(style)` | - | `ImGui.StyleColorsDark()` |
| `ImGui.StyleColorsLight(style?)` | Applies light theme. | `ImGui.StyleColorsLight(style)` | - | `ImGui.StyleColorsLight()` |

### Draw List

| Function | Description | Lua Signature | Returns | Example |
|----------|-------------|---------------|---------|---------|
| `ImGui.GetWindowDrawList()` | Gets draw list for custom drawing. | `ImGui.GetWindowDrawList()` | `drawlist` | `local dl = ImGui.GetWindowDrawList()` |
| `drawlist:AddLine(p1, p2, col, thickness?)` | Draws line. | `drawlist:AddLine(p1, p2, col, thickness)` | - | `dl:AddLine(ImVec2(0,0), ImVec2(100,100), 0xFF0000FF)` |
| `drawlist:AddRect(pos, size, col, rounding?, flags?)` | Draws rectangle. | `drawlist:AddRect(pos, size, col, rounding, flags)` | - | `dl:AddRect(ImVec2(10,10), ImVec2(50,50), 0x00FF00FF)` |

(Additional DrawList functions: ~40, e.g., `AddCircle`, `AddText`. See binding docs.)

### Scrolling & Content Region

| Function | Description | Lua Signature | Returns | Example |
|----------|-------------|---------------|---------|---------|
| `ImGui.GetScrollX()` | Current horizontal scroll. | `ImGui.GetScrollX()` | `float` | `local x = ImGui.GetScrollX()` |
| `ImGui.GetScrollY()` | Current vertical scroll. | `ImGui.GetScrollY()` | `float` | `local y = ImGui.GetScrollY()` |
| `ImGui.SetScrollHereY(ratio?)` | Scrolls to current item Y. | `ImGui.SetScrollHereY(ratio)` | - | `ImGui.SetScrollHereY(0.5)` |
| `ImGui.GetContentRegionAvail()` | Available content region size. | `ImGui.GetContentRegionAvail()` | `ImVec2` | `local avail = ImGui.GetContentRegionAvail()` |

## Binding-Specific Notes

- **cimgui**: Auto-generated, ~300 functions. Uses LuaJIT/FFI: `local ImGui = require("imgui")`. Full DrawList support.
- **love-imgui**: LÖVE2D-specific, ~200 functions. Integrates with `love.graphics`.
- **Unsupported Functions**: Some C++ overloads (e.g., variadic templates) may be missing. Check binding's `definitions.lua` or docs.
- **Extensions**: For advanced plotting, use ImPlot (separate binding). See [ImGui Wiki](https://github.com/ocornut/imgui/wiki).

## Example Usage

Below is a simplified version of the provided script, showing key ImGui functions:

```lua
local ImGui = require("imgui")

function MainMenu()
    if IsMenuVisible then
        ImGui.SetNextWindowSize(WindowSize)
        local open, visible = ImGui.Begin("CreativePS - Proxy", true, ImGui.WindowFlags.Resize)
        if visible then
            if ImGui.BeginTabBar("tabs") then
                if ImGui.BeginTabItem("Cheats") then
                    ImGui.Columns(4, nil, false)
                    ImGui.Text("Fast Toggles:")
                    for _, option in ipairs(CheatOptions.FastCommands) do
                        local changed, newValue = ImGui.Checkbox(option, CheatStates[option])
                        if changed then CheatStates[option] = newValue end
                    end
                    ImGui.NextColumn()
                    ImGui.Text("Anti Toggles:")
                    ImGui.Columns(1)
                    if ImGui.Button("Rejoin World") then
                        RejoinWorld = true
                    end
                    ImGui.EndTabItem()
                end
                if ImGui.BeginTabItem("Visual") then
                    local changed, newSkinColor = ImGui.ColorEdit4("##SkinColor", SavedSkinColor)
                    ImGui.EndTabItem()
                end
                ImGui.EndTabBar()
            end
            ImGui.End()
        end
    end
end
```

## Notes

- **Context**: The script appears to be a GUI for a Growtopia cheat tool, with features like toggles, logs, and network interactions (`SendPacket`). ImGui functions are used for UI layout (tabs, columns) and inputs (checkboxes, text fields).
- **Dear ImGui Reference**: All functions align with [imgui.h](https://github.com/ocornut/imgui/blob/master/imgui.h) and demo (`imgui_demo.cpp`).
- **Binding Check**: Verify your binding (e.g., cimgui, love-imgui) for exact function availability. Some bindings may omit advanced functions like `ImDrawList` or `ImGuiTable`.
- **Extensions**: For features like advanced plotting, check [ImPlot](https://github.com/epezent/implot) or other ImGui extensions.

For updates, regenerate from cimgui's `definitions.lua` or consult binding documentation.