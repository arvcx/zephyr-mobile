# Inventory actions and material pickup

## Inventory tab

The Drop/Trash quantity is a per-bot session slider from 1 through 200. The
button uses the lesser of that quantity and the current inventory stack. A
slider value of 200 with 90 available requests 90. There is no separate local
quantity popup. Trash remains a destructive button and deletes the selected
amount when pressed.

The normal server request and its quantity confirmation are still required by
the protocol. `Bot::requestItemDialog` and `applyItemDialogAnswer` handle this
exchange internally; the UI does not invent a one-packet drop/trash command.
An unrelated or stale confirmation must not answer the pending item action.

## Preventing the bot from recollecting its own manual drop

Inventory-tab Drop uses `Bot::dropFromInventory`. When its server dialog is
confirmed, the bot records an expectation containing the world, item, quantity,
local tile and existing object quantities. A resulting matching new object or
stack increase is associated with its actual world object UID. `DropProtection`
is shared code used by the existing fleet protection and by a separate
per-bot manual-drop tracker; manual protection does not make other bots inherit
that bot's exclusion.

`Bot::isProtectedDrop` is consulted by automatic collection and by the final
`collectObject` action. Protection applies to the object, not to every copy of
the item type or every object at that coordinate. When a pickup notification
removes that object, the per-bot protection for its UID is forgotten. A player
who picks it up and drops it again creates a new eligible object. An existing
mixed-origin stack that grows through the manual drop is protected as one
object because collection addresses the whole UID.

There is no verified dropper identity in the current new-object packet decode.
Ownership is therefore correlated using the initiated request, exact quantity
delta, nearby coordinates and a short expectation window. Another player
dropping the same item and quantity at the same location during that window is
ambiguous. This implementation does not claim perfect attribution in that
case. The tracker is process-local; it is not a persistent item blacklist.

## Storage and pickup worlds

`pickupMaterials` is the shared target-only retrieval operation. It scans the
loaded world's drop list for the required item IDs, excludes protected objects
and invalid coordinates, considers reachable approaches and advances through
the existing directional pathfinder one paced step at a time. Once in pickup
reach it sends ObjectActivate for the selected UID only. Several different
items at the same pixel position therefore do not become one pickup request.
A Door ID is an optional entry destination, not a substitute for searching the
world after entry. The bot still needs access and a traversable route.

The common retrieval path is integrated with:

- Auto Geiger counter pickup.
- Auto Cook ingredient restocking.
- World setup supply restocking.
- Plant/Harvest seed and splice-seed restocking.

Their existing world travel, restock deadlines and task-specific inventory
requirements remain responsible for deciding when to enter or leave storage.
Auto fishing, Factory and farm rotation already own their collection/deposit
flows. `automationOwnsCollection` prevents the ambient auto-collector and
`CollectModule` from collecting unrelated objects while an automation with its
own collector is active, including world setup's supply phase and Ghost Hunt.
Ordinary farm/clear-world collection retains its own existing filters.

## Validation boundary

The parent task records the final Debug build and automated test results.
Loopback/test-fixture success establishes local routing, UID selection,
quantity and exclusion behavior; it does not prove successful live gameplay
or a measured internet pickup success rate.

December 1 validation: Debug x64 build passed; all six rebuilt suites passed,
**696 / 0** (Game 438, UI 74, Smoke 69, Protocol 39, Core 50, License 26).
Ten focused inventory/material cases cover 200-to-90 clamping, internal server
dialog reply, per-bot protection, direct collection refusal, another player's
pickup/re-drop, exact count and merged-stack correlation, cancelled expectations,
stacked unrelated items, distant no-door retrieval, unreachable candidate fallback,
full stacks, actual server backpack capacity and ambient-collector suppression.
The unreachable-candidate test uses an explicitly solid synthetic item and
asserts eventual collection of only the reachable target UID.
