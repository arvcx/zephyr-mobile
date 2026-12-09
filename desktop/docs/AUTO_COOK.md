# Auto Cook

## Implementation checklist

- [x] Reuse the automation queue, inventory, item catalogue, and World Viewer.
- [x] Verify 26 recipe schedules and 73 ingredient or output names against the wiki and local retail items.dat.
- [x] Add the Cook tab, recipe search, heat settings, ingredient counts, and a per-bot oven selection.
- [x] Verify the oven heat dialog, ingredient confirmation, and two result paths against the supplied retail trace.
- [x] Run queued oven cycles using absolute deadlines and server-confirmed inventory and oven state.
- [x] Add Start, Stop, repeat limits, progress, counters, and oven markers.
- [x] Build Release x64 and run GameTests and UITests.
- [ ] Verify the new implementation in a live Zephyr cooking session.
- [ ] Verify in-oven Salsa combination and add scheduling support for the dependent recipes.

## Retail capture

The Home Oven reported foreground item 4618. The first ingredient used a tile-change request and produced the oven dialog with matching tile coordinates and the ingredient ID. Heat replies use the dialog's own button IDs: low, med, and high. Each accepted ingredient produced an inventory decrease and a coordinate-specific oven update. A final punch produced an inventory increase followed by an empty oven update.

The Low Heat attempt returned Berry Crepes at 69%. The High Heat attempt with intentionally mistimed and reordered ingredients returned Disgusting Mess at 40%. These are result classification fixtures. They do not isolate heat as a cause of the failure.

## Scheduling

The Cook grid shows a 9-by-7 region around the saved cooking position or the bot's current position. The World Viewer can select farther oven tiles and shares the grid's saved selection. Supported ovens can be picked as soon as their foreground update arrives. Multiple selected ovens cook concurrently with individual timers. The scheduler gives due actions priority over opening a new oven and waits for each action's confirmation before sending the next. Recipe deadlines are relative to each oven's heat reply send time. This avoids pushing all subsequent actions back by the wait for the first ingredient confirmation. Choose a cooking position in range of the selected ovens. Repeat loops over the selection, and the maximum is a total cycle limit.

When an ingredient is missing and Storage World is set, the bot visits that world and picks up matching ground items. It checks the ingredients and output space for the planned group before starting any oven. Restocking runs between groups. The game collects stacks as a unit. Back in the cooking world, the bot walks to the saved Cook Position or its starting tile when no position was saved. A restock timeout returns the bot and reports the missing ingredient.

The task checks one complete cycle's ingredients and one available inventory slot before it sends the first ingredient. It confirms server debits and oven updates without resending a timed-out action. Success requires an empty oven and the expected output in inventory. A confirmed failure product increments the failed count. Stop, world change, and connection loss do not resume recipes automatically. A stopped recipe can leave ingredients in its oven.

Salsa is assembled in the oven from Habanero Pepper and Tomato. The catalogue describes those ingredients, while automatic execution of the two Salsa recipes stays unavailable pending a capture of the combination. The other 24 presets use the generic oven path. The supplied retail trace exercises Berry Crepes only.

## Verification

Release x64 builds successfully. The executable is unsigned. All 344 game tests and 69 UI tests passed in Debug. The cooking fixture exercises two selected ovens, ingredient and result confirmations, and stopping before a pending heat reply. No live Zephyr cooking session was started.

## Sources

- [Cooking guide and heat multipliers](https://growtopiawiki.com/w/Guide:Cooking)
- [Recipe timings](https://growtopiawiki.com/w/Cooking_(update)/Cooking_Recipes)
- [Intermediate ingredients](https://growtopiawiki.com/w/Cooking_(update)/Important_Items_%26_Ingredients)
