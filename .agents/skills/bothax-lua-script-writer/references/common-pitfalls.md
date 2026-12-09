# Common Pitfalls

## Accuracy

- Do not invent BotHax APIs, fields, packet flags, or event names that are not present in the references.
- Do not assume C++ or vanilla Growtopia APIs exist in Lua unless they are explicitly documented here.
- Treat `imgui-shortcuts.md` as supplemental only; use `imgui-lua-reference.md` for the primary API surface.

## Hooks

- Reusing the same hook ID for unrelated logic can overwrite or conflict with existing behavior.
- Hook callbacks should be small; move complex logic into helpers.
- If a script can be toggled off, provide cleanup with `RemoveHook(...)` or `RemoveHooks(...)` when appropriate.
- Do not block packets or events unless the intended return behavior is clear.

## Loops and Threads

- Busy loops without `Sleep(...)` can stall or overload the executor.
- Do not read nil-sensitive state such as world, inventory, tile, or player data inside worker loops without guards.
- Keep background work in `RunThread(...)` or `RunDelayed(...)` when it should not execute inline with hook callbacks.

## Packets and Variants

- Keep packet payload construction obvious; opaque string concatenation is hard to verify and easy to break.
- Use placeholders when exact payload content is unknown instead of fabricating a protocol shape.
- Prefer documenting assumptions directly in the answer when packet semantics are incomplete.

## UI

- Do not mix classic dialog commands, RmlUi APIs, and ImGui APIs in one snippet unless the user explicitly wants a hybrid flow.
- Dialog return IDs, checkbox IDs, text input IDs, and button IDs must stay consistent across the dialog string.
- When using color codes in classic dialogs, keep the backtick code attached to the intended text fragment.

## Structure

- Avoid one giant callback with all logic inline; split into config, state, helpers, hooks, and UI.
- Avoid global mutation without clear ownership. Prefer one `CONFIG` table and one `STATE` table.
- When fixing user code, preserve their feature intent first and only refactor as much as needed to make it valid and maintainable.
