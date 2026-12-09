# BotHax Shortcut ImGui

Supplemental shorthand patterns for the custom `SatanGui` wrapper. Use `imgui-lua-reference.md` as the primary ImGui API source.

## Custom Func
* [CreateWindow](#createwindow)
* [CreateTab](#createtab)
* [Paragraph](#paragraph)
* [Toggle](#toggle)
* [Slider](#slider)
* [Button](#button)
* [Input](#input)
* [Dropdown](#dropdown)
* [ColorPicker](#colorpicker)
* [Notify](#notify)

------------------------------

### CreateWindow
`Creating Window`

* Example :
```lua
SatanGui:CreateWindow({
    title = 'SatanScript - Bothax',
    size = ImVec2(500, 500
})
```
-----
### CreateTab
`Creating Tab`

* Example :
```lua
local tab = SatanGui:CreateTab({
    title = 'Main',
    Icon = 'HexCode'
})
```
-----
### Paragraph

* Example :
```lua
tab:Paragraph({
title = 'This Is Main Tab',
Desc = 'Description!'
})
```
----
### Toggle

* Example :
```lua
tab:Toggle({
Title = 'Enabled Some Feature',
Desc = 'This Is Toggle !',
Default = false,
Callback = function(state)
SatanGui:Notify(tostring(state))
end
})
```
----
### Slider 

* Example :
```lua
tab:Slider({
Title = 'Change Your Walk Speed!',
Desc = 'This Is Slider',
Min = 1,
Max = 100,
Default = 10,
Callback = function(value)
SatanGui:Notify('Speed Changed: '.. value)
end
```

Source snippet ends here in the original document. Treat the Slider example as partial.

---
*** Add File: C:\Users\dell\AppData\Local\Growtopia\scripts\components\bothax-lua-script-writer\README.md
# Bothax Lua Script Writer

`bothax-lua-script-writer` is a `skills.sh`-ready skill repository for writing, fixing, and explaining Growtopia BotHax executor Lua scripts.

It is optimized for:
- BotHax Lua APIs, hooks, packets, and structures
- classic Growtopia dialog builders and color codes
- RmlUi Lua API usage
- ImGui Lua bindings and custom `SatanGui`-style wrappers

## Repository Layout

```text
bothax-lua-script-writer/
  README.md
  skills/
    bothax-lua-script-writer/
      SKILL.md
      references/
```

## Install

Local path:

```bash
npx skills add ./bothax-lua-script-writer
```

GitHub repo:

```bash
npx skills add <owner>/bothax-lua-script-writer
```

List detected skills before installing:

```bash
npx skills add ./bothax-lua-script-writer --list
```

## Example Prompts

- `buat script Lua BotHax untuk auto farm dengan hook packet dan state toggle`
- `fix script BotHax ini, jangan pakai API yang tidak ada`
- `buat dialog classic Growtopia dengan add_button dan color code`
- `buat UI ImGui untuk fitur bot dengan checkbox, slider, dan input`
- `buat contoh Lua RmlUi document event handler`

## Notes

- The original markdown sources were copied into `references/` and lightly normalized for agent readability.
- Technical API names and examples were preserved; only non-technical chatter and broken markdown were cleaned up.
