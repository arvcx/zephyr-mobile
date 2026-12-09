# Automation and proxy update — December 1, 2026

## Delivered behavior

- Proxy panel checks feed the credential-aware login cache. Manual successes
  last five minutes within this process; cached login checks preserve full
  HTTP/GT status. Restart and credential changes require a new check.
- Debug item loading uses bulk reads, moves parsed records and reserves lookup
  capacity. Local before/after catalogue measurements are in PROXY_STARTUP.md;
  they are not a full UI-startup benchmark. Startup logging now measures actual
  startup time rather than reporting zero.
- Automation → Ghost Hunt equips the required set, follows regular ghost NPCs,
  finds reachable jar sites, waits for placement confirmation, estimates jar
  activation/capture windows, fires through the existing punch action, and
  confirms captures through inventory rewards. Targets and settings are per bot;
  waits, misses, cancellation, disconnects and world changes are bounded.
- Inventory has a per-bot 1–200 Drop/Trash slider and no local amount popup.
  Requests clamp to actual stock; normal server quantity dialogs are handled
  internally. Manual drops are excluded from that bot's collection by object
  UID until pickup removes the object. Another player's new drop is eligible.
- Geiger, Cook, Plant/Splice and World Setup share material-only pickup routing.
  It searches the loaded world without requiring a Door ID, walks through the
  normal directional pathfinder, skips unreachable candidates and requests
  only matching object UIDs. Actual backpack capacity and existing stacks are
  checked. Ambient collection yields to automations that own their collection.

## Files for this update

New implementation: `src/Bot/Automation/AutoGhostTask.{hpp,cpp}`,
`src/Bot/GhostHunt.hpp`, `src/Bot/DropProtection.{hpp,cpp}`.

Integration: `src/Bot/Bot.{hpp,cpp}`, `BotManager.{hpp,cpp}`,
`BotActions.{hpp,cpp}`, `FleetState.{hpp,cpp}`, `ProxyStartupCheck.{hpp,cpp}`;
`src/Bot/Automation/{AutoGeigerTask,AutoCookTask,WorldSetupTask,CollectModule}.cpp`;
`src/Bot/Farming/FarmingEngine.cpp`; `src/Game/World/World.{hpp,cpp}`;
`src/Game/Items/ItemDatabase.cpp`; `src/Core/Application.cpp`;
`src/UI/Panels/{BotDetailPanel,ProxyPanel}.{hpp,cpp}`.

Tests: `tests/GameTests.cpp`, `tests/InventoryPickupTests.inc`, `tests/UITests.cpp`.
Research/details: `research/GHOST_HUNTING.md`, `INVENTORY_PICKUP.md`,
`PROXY_STARTUP.md`. The workspace already contained other changes; this list
describes the current work, not every pre-existing dirty file.

## Verification

Debug x64 application and all six Debug test projects build successfully.
GameTests **438/0**, UITests **74/0**, SmokeTests **69/0**, ProtocolTests **39/0**,
CoreTests **50/0**, LicenseTests **26/0**: **696 passed, 0 failed**.
The focused checks use deterministic models and a local ENet/SOCKS5 environment;
no game account or customer proxy was contacted. The new UI render test covers
Ghost Hunt at wide/compact widths. Inventory quantity/protection is exercised
through bot/network fixtures; the slider was not driven through a native UI.
Changed tracked source/test files pass `git diff --check`.

Artifact: `build-vs/x64/Debug/Zephyr.exe`. Only Debug was requested/built;
this update does not assert Release verification.

## Remaining qualification

- Ghost type mappings are corroborated in local source trees, not a successful
  live ghost capture. Fresh NPC cadence, gun aim, jar positioning and reliability
  still need an authorized live trace. Seasonal/boss ghosts are excluded.
- Manual drop attribution has no verified wire owner. The local request, item,
  exact quantity delta, position and new/changed UID are correlated; simultaneous
  identical drops at the same location remain ambiguous. Tracking is process-local.
- A cached healthy proxy can fail later; a successful check does not guarantee
  a subsequent game login or measure game RTT.
