# Crime and Fishing implementation report

Date: 2026-11-30.

## Implemented

Crime is now a real offline simulator and strategy UI, with 34 sourced card definitions,
19 villain presets, worn equipment bonuses, inventory checks, three native strategies,
seeded comparisons, individual practice turns, HP/effects/history and measured statistics.
Ms. Terry requires an observed hand; no random hand is silently substituted.

Fishing uses two balanced columns when there is room, and stacks on narrow windows.
Rod/bait selectors and retained-catch storage occupy the left column. Water coordinates,
auto detection, map selection and the return position occupy the right column.
The existing fishing execution and storage behavior is retained. Auto Cook implementation
and recipes were not edited.

## Changed files for this work

- `src/Game/Items/CrimeCombat.hpp`, `CrimeCombat.cpp`: catalogue, presets, equipment, simulator, strategy and benchmark runner.
- `src/UI/Panels/CrimePage.cpp`: task-pool simulation and practice UI; no connection captured by worker callbacks.
- `src/UI/Panels/BotDetailPanel.hpp`, `BotDetailPanel.cpp`: Crime navigation/state and compact Fishing layout.
- `tests/CrimeTests.cpp`: 14 targeted cases covering the engine and all presets.
- `tests/UITests.cpp`: extend real ImGui automation navigation to Crime and Fishing.
- `vs/GameTests.vcxproj`: include the new test source. Engine/UI already use source globs.
- `docs/research/CRIMEFIGHTING.md`, `crime-card-sources.json`: sources, card/villain tables, model conventions and limitations.
- `docs/CRIME_TODO.md`, this report: delivery and outstanding integration.

This checkout had many pre-existing edits, which were preserved.

## Validation

- Crime tests: 14 passed, 0 failed.
- Complete GameTests: 366 passed, 0 failed, including existing AutoFish and AutoCook tests.
- Complete UITests: 73 passed, 0 failed. Headless tests cover tab navigation at normal/narrow widths; no live visual pixel comparison is claimed.
- Existing Release x64 solution builds successfully to `build-vs/x64/Release/Zephyr.exe`.
- Release was subsequently signed on 2026-11-30 with the existing CN=Arvc certificate from CurrentUser\My and a verified DigiCert timestamp. SignTool applied the signature successfully; /pa verification reports an untrusted self-signed root. No trust-store changes were made.
- Changed-file whitespace check passed.
- Existing UITests.exe was locked; validation used the same project with only its test executable name changed to UITests-Crime through a temporary MSBuild property file. No running user app was stopped.

## Measured offline benchmark

Debug x64, Firebug, base player HP 8, no equipment, seed 42, 10 runs per strategy:

| Strategy | Win/loss/draw | Average turns | Worst turns | Total elapsed ms |
|---|---:|---:|---:|---:|
| Preset | 9/1/0 | 6.60 | 8 | 2.392 |
| Adaptive | 10/0/0 | 6.40 | 7 | 23.105 |
| Optimal (bounded) | 10/0/0 | 6.50 | 7 | 289.656 |

These are measurements of the offline model, not server success rates or production performance promises.
A separate test runs every preset once under all three strategies; Ms. Terry uses an explicit observed example deck in that test.

## Remaining limitations

Live Crimefighting automation and World Viewer villain recognition are not implemented.
The repository does not establish combat dialog fields or the NPC type-to-villain mapping.
Individual card descriptions are source checked, but simultaneous exceptional ordering
still needs an authorized capture; the research file lists the simulator conventions.
Battle Boots has no invented numeric saving rate. Base player HP is user-supplied.
No login/logout, live battle, VPS deployment, commit or push was performed for this task.
