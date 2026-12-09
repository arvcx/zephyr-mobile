# Automation release audit — December 2, 2026

This is a bounded source review and local regression change, not certification
of successful real-game operation or of an account's ban risk. Crime, Surgery
and Ghost Hunt availability is handled by the release policy separately.

## Concrete changes

`AutoGeigerTask` previously waited a fixed 2.5 seconds after requesting a reward
deposit. Any inventory reduction counted as success, even if one item was removed
from a ten-item request; a later ACK was treated as a failed deposit and the hunt
resumed without retaining the pending transfer state. It now keeps the requested
amount and a ten-second response deadline. It waits for the complete inventory
decrement, sends no repeated drop request while pending, and fails with the
remaining items held when the ACK is missing or partial. The existing protected
drop/dialog mechanism is reused so stored items are not reclaimed by a later
collector. No new protocol fields or messages were invented.

Stopping Geiger cancels its unsent protected-drop response, stops its pending
world retry and walk, and makes later updates return Cancelled. A missing-counter
pickup in the correct supply world now has a 30-second deadline (plus the next
paced tick); unrelated materials remain excluded by the shared exact-UID
`pickupMaterials` selector. Travel retains its existing three-attempt bound.

## Scope inspected

| Module | Source paths examined | Result / material limit |
| --- | --- | --- |
| Farming / AutoFarm | `FarmingEngine.cpp`, `Presets.cpp` composite | Existing harvest/plant ACK and pacing logic reviewed; live farming not rerun here. |
| Rotation / Plant & Harvest | `FarmingEngine.cpp` | Existing fresh-map door arrival, world-generation guard, reserve and drop-ACK checks retained. |
| Factory | `FarmingEngine.cpp`, `FarmingEngine.hpp` | Existing one-pending row action and bounded placement/drop response retained; no protocol changes. |
| Place & Break | `PlaceBreakTask.cpp/.hpp` | Existing per-cell hit observation and delay logic retained. |
| Geiger | `AutoGeigerTask.cpp/.hpp` | Deposit and pickup bounds fixed as above. |
| Collect | `Presets.cpp`, `CollectModule.cpp` | Existing required-item filters and shared protected-drop exclusion retained. |
| Cook | `AutoCookTask.cpp` | Existing generation/oven response checks, protected deposit and cancelled warp cleanup reviewed. |
| Malady | `Presets.cpp` | Existing verified-activity subset and restriction/world checks retained; unsupported maladies remain unsupported. |
| Clear World | `AutoClearWorldTask.cpp` | Existing world-generation/crew and tile-access checks reviewed; no new live evidence. |

This review does not exhaust every branch, configuration or possible network
ordering. Reconnect scheduling in BotManager/Bot and the central task-manager
concurrency rules remain outside this worker's ownership and must be validated
by their owning audit. Several older task types rely on the manager to stop
driving them after cancellation rather than having their own atomic stop flag;
in-flight callback ordering needs central coordination rather than a claim
that each task is independently race-free.

## Verification

New `tests/AutomationReleaseTests.inc` uses the shared deterministic game fixtures
and a local ENet socket, with four regressions: partial deposit ACK, late full
ACK preserving pre-existing inventory, cancellation of an unsent drop dialog,
and missing required supplies with unrelated ground items. IDs 2204 and 2242
reuse the existing Geiger tests; no production ID was guessed.

The root agent owns compilation, inclusion at the end of `GameTests.cpp`, and
actual test-result reporting. This worker ran no build or game session. Source
changes passed `git diff --check`; do not interpret that as runtime validation.
