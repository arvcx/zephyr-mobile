# Live Surgery and Crime — 2026-12-01

Automation > Auto Surgery and Crime use the existing bot task queue, parser,
inventory, pacer and dialog-return transport. Offline practice controls have
been removed. Open surgery manually, or select a Crime deck and begin a battle,
then press Start. Explicit starts work with background automation paused.
Pause, Resume and Stop affect only that bot. Stop leaves the activity under
manual control; it never sends Give Up or Run Away.

## Controller and settings

LiveDialogTask exposes explicit phases and keeps one pending action. Only a
fresh dialog sequence permits another response. World generation/name bind the
task to its starting world, including same-world reloads. Crime also binds the
battle tile. Duplicate embedded fields, malformed callbacks and out-of-world
starting coordinates are rejected. No server session identifier is invented:
local sequence/generation checks cannot establish identity across every possible
same-world patient replacement.

Per-bot settings persist in surgery_activity and crime_activity: action delay,
response timeout, maximum actions, no-progress limit, consecutive skill failure
limit and minimum surgical tool stock. Defaults: 1200 ms, 10 seconds, 128 actions,
4 no-progress updates, 3 failures, stock 1. Load and task construction clamp
limits; settings are immutable during a task.

Timeout, unknown state, missing tool, changed dialog, lost console history or
limits pause execution. Resume never resends an answered sequence. Hard limits
require a new task; inspect the patient before restarting. Disconnect or world
change ends the task. No worker thread, busy wait or automatic login is added.

## Surgery rules

ActivityRules contains transport/UI-independent parsing and deterministic
choices. Decimal temperatures and unknown vitals are preserved; conflicting
duplicate vital rows are rejected. Emergencies, visibility, waking, bleeding,
fever, diagnosis, sanitation, offered Fix It, incision progression and bone
repair are reevaluated after each dialog. Offered callbacks and actual inventory
constrain every action. Production numeric identifiers come from server
callbacks. The inventory panel resolves names through the item database and
filters known surgical tools.

Normal/malady names, vicious-name forms and Love Struck are recognized. This
does not establish complete diagnosis-specific behavior: bone counts are
reported flags, and seasonal/special-condition coverage remains limited.
Unknown diagnoses pause. Incisions require a recognized diagnosis and reported
safe unconsciousness. Near-coma patients are not given further anesthetic merely
to continue treatment.

Fix It completion is inferred from a fresh dialog, unchanged incision count,
no reported skill failure and disappearance of the action. Returning Fix It
overrides this inference. Successful live captures must validate this transition.
Recognized skill failures count once per pending action. Updated state determines
the next choice, including partial action success.

Per-bot server console messages can confirm surgery success or known failure,
including captured medical-license revocation. Player bubbles and parsed chat
do not feed result detection. Inventory deltas are observed, not estimated;
manual activity can affect them, so they are not perfectly attributed rewards
or tool usage.

## Crime rules

The parser validates both Name - Life: N/M rows and offered cards. The policy
reuses CrimeCombat definitions/known villain decks, scoring actual HP, healing,
damage, counters and reported effects. It never reads the hidden next choice.
Unknown/random villain decks and unsupported-only cards pause. Server callbacks
enforce legal cards/cooldowns. Validated tilex, tiley and active state are echoed.
This heuristic is not the simulator's Optimal solver and guarantees no victory.
Defeat is recognized; an unestablished terminal state pauses instead of inventing
a victory.

## Evidence and release blockers

Owner recordings cover one failed Surg-E and one lost Jimmy Snow battle. Tests
combine observed formats with synthetic patient states/callbacks and a local
ENet peer. They verify software behavior, not live completion performance. No
game account was logged in during these tests.

Still required for complete release qualification:

- Successful live surgery and Crime victory captures, correlated inventory/state
  transitions, and validation of the exact final executable.
- Diagnosis-specific successful coverage, special/vicious/seasonal cases,
  patient-type differences and resolution of contradictory wiki rules.
- Automatic activity starts/target counts and aggregate statistics: current
  panels expose one manual-start session and observed inventory changes.
- A complete strongly typed optional state model (bone counts, trends etc.) and
  the original pure Evaluate(SurgeryState, SurgeryConfig) metadata contract.
- Inventory-capacity preflight based on verified reward semantics.

Historical simulator sources remain for tests/catalogue reuse, without offline
gameplay controls in these panels. This is live assistance with bounded failure
handling; not all original AutoSurg acceptance criteria are satisfied.

## Verification of this revision

2026-12-01, Windows x64 / MSVC:

| Check | Actual result |
| --- | --- |
| Debug application build | Exit 0 |
| Release application build | Exit 0; signing post-build step warns/fails |
| GameTests | 391 passed, 0 failed |
| UITests | 73 passed, 0 failed |
| ProtocolTests | 39 passed, 0 failed |
| SmokeTests | 69 passed, 0 failed |
| CoreTests | 50 passed, 0 failed |
| LicenseTests | 26 passed, 0 failed (LicenseTests-Audit executable) |
| Total | 648 passed, 0 failed |

All six test projects were rebuilt/relinked against current Debug libraries.
GameTests includes 20 LiveDialog cases covering offered callbacks, decimal and
reordered/malformed vitals, all named diagnoses at recognition level, emergency
priority, bone/seasonal tools, HP-based Crime choices, malformed embedded fields,
per-bot console isolation, cancellation, world reload, exact outgoing payloads,
duplicate-update protection, timeout, skill failures in console and dialog,
observed consumption, missing inventory/tools, multi-step synthetic completion,
no-progress/turn limits, and Crime target changes/defeat. Local tests use a
loopback ENet peer; no live success rate was measured. The UI regression test now
checks removal of the simulator panel and disabled Start when required live
state is absent. This does not replace visual or live gameplay qualification.

Tracked changed-file whitespace checks passed. Existing compiler/vendor/linker
warnings remain. Release output: build-vs/x64/Release/Zephyr.exe, SHA-256
71F408F3CAB35EDC562200B45CE5B1209F4A1CC55D3DD7741FD5BE1365B0814B.
Authenticode signing did not succeed; do not distribute this as a signed final
release. The older BLA/xollvm candidate was not regenerated or qualified for
these latest changes.

Main changed files for this iteration:

- src/Bot/Automation/ActivityRules.hpp and .cpp: independent parsing/choices.
- src/Bot/Automation/LiveDialogTask.hpp and .cpp: live execution lifecycle.
- src/Bot/Bot.hpp and .cpp: per-bot console stream, dialog invalidation on world
  reload, explicit-task ticking while background automation is paused.
- src/Bot/BotManager.cpp: bounded per-bot settings persistence.
- src/UI/Panels/CrimePage.cpp and BotDetailPanel.hpp/.cpp: shared live panels.
- tests/GameTests.cpp and tests/UITests.cpp: controller and UI regression checks.
- research/autosurgery.md, docs/CRIME_TODO.md and docs/RELEASE_READINESS.md:
  updated implementation scope and unresolved release evidence.
