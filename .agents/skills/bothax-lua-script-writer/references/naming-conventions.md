# Naming Conventions

Use these conventions for generated Lua unless the user provides a different style.

## Top-Level Layout

Preferred section order:

1. `CONFIG`
2. `STATE`
3. helper functions
4. hook registration
5. UI renderers
6. worker functions
7. `main()` or explicit bootstrap

## Tables

- Use `CONFIG` for user-tunable values.
- Use `STATE` for runtime flags, hook IDs, caches, and transient UI state.
- Use descriptive nested names such as `STATE.inventory_cache`, `STATE.dialog_open`, `CONFIG.auto_collect`.

## Hooks

- Hook IDs should be lowercase strings with a clear feature prefix, such as `auto_farm_main` or `packet_logger_text`.
- Name hook setup helpers like `register_hooks()` and cleanup helpers like `unregister_hooks()` or `cleanup()`.
- Name callback parameters by payload type when known, such as `packet`, `varlist`, `event`, or `payload`.

## Helpers

- Use verb-based helper names such as `send_wrench_packet()`, `build_main_dialog()`, `refresh_world_state()`, `handle_toggle_change()`.
- Keep helper scope narrow. One helper should perform one operation or one validation pass.

## UI

- For classic dialogs, keep dialog IDs short but specific, such as `seed_name`, `auto_mode`, `save_settings`.
- For ImGui, use a single table such as `UI` when the UI has independent state from `STATE`.
- For RmlUi elements, use names like `root_element`, `submit_button`, `status_label`, `menu_document`.

## Constants

- Use uppercase snake case for stable constants such as `HOOK_ID`, `PACKET_TYPE`, or `DEFAULT_DELAY`.
- Use local constants near the code that consumes them unless they are shared widely.

## Comments

- Prefer short comments that explain intent, not syntax.
- Add a comment only when the step would be hard to infer from the code itself.
