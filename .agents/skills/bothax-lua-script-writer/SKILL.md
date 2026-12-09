---
name: bothax-lua-script-writer
description: Use when writing, fixing, or explaining Growtopia BotHax executor Lua scripts, including Bothax hooks, packets, world and inventory APIs, classic dialog UI, RmlUi Lua APIs, and ImGui-based interfaces.
---

# Bothax Lua Script Writer

Use this skill for BotHax executor Lua work. It is intended to produce complete, runnable scripts when the references are sufficient, and to avoid inventing undocumented APIs when they are not.

## Workflow

1. Identify the request type before reading references.
2. Load only the relevant reference files.
3. Reuse documented function names, fields, and examples exactly.
4. Prefer complete Lua output with clear local state, helper functions, and cleanup.
5. If a required API detail is missing from the references, say so explicitly and avoid guessing.

## Reference Routing

- BotHax executor APIs, hooks, packets, structures, constants:
  `references/bothax-api.md`
  Start with sections such as `## AddHook`, `## SendPacket`, `## SendPacketRaw`, `## SendVariantList`, `## GetWorld`, `## GetTile`, `## GetInventory`, `## RunThread`, `## Sleep`.
- Classic dialog building and interactive dialog components:
  `references/dialog-components.md`
- Growtopia inline color codes:
  `references/growtopia-colors.md`
- RmlUi Lua DOM, context, element, and event APIs:
  `references/rmlui-lua-api.md`
  Start with `## Context`, `## Document`, `## Element`, `## Event`, and form-control sections.
- ImGui Lua bindings:
  `references/imgui-lua-reference.md`
- Supplemental `SatanGui` wrapper shortcuts:
  `references/imgui-shortcuts.md`
- House style and generation aids:
  `references/script-patterns.md`
  `references/common-pitfalls.md`
  `references/naming-conventions.md`

## Output Rules

- Never invent new BotHax API names, hook names, or return shapes.
- Keep script structure explicit:
  configuration, state, helpers, hooks or UI, main flow, cleanup.
- Add short comments only where they prevent ambiguity.
- When fixing a script, preserve the user's intent and style unless the references show it is invalid.
- When building UI, choose the smallest relevant stack:
  classic dialog for server/dialog strings, RmlUi for DOM-style UI, ImGui for executor-side tool panels.
- For packet or hook work, keep payload placeholders obvious if the exact payload is not documented.

## Self-Check Before Finishing

- Function names match the references exactly.
- Hook IDs are stable strings and not duplicated accidentally.
- Repeated loops include `Sleep(...)` or an equivalent throttle when needed.
- Nil-sensitive data such as world, tile, player, or inventory access is guarded.
- Dialog button IDs, input IDs, and UI return IDs are consistent.
- If documentation is incomplete, the uncertainty is called out in the answer.
