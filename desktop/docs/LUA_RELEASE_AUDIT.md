# Lua release audit — December 2, 2026

This is a bounded source audit, not live gameplay certification. Scope:
`LuaRuntime`, `LuaScript` configuration/execution, BotAPI direct tile/item actions,
WorldAPI tile/object/player access, InventoryAPI item access, and the existing
property and ready-harvest contracts.

## Corrected

- Separate configured Lua memory cap from live allocation accounting; free and
  failed realloc behavior no longer increase or lose track of the cap.
- Protect standard-library and coroutine initialization so small memory caps
  produce runtime errors instead of invoking Lua panic.
- Restore the caller stack after every regular chunk, including errors.
- Use Lua loader status for syntax errors in both execution modes.
- Restore the instruction hook when restarting after an interrupt.
- Serialize runtime configuration changes with the script execution lock.
- Validate direct integer coordinates, item IDs and object IDs before narrowing.
  Huge or negative unsigned inputs produce normal Lua argument errors instead
  of wrapping to another real tile/item. Place/wear/unwear reject 0 and the
  inventory sentinel. Read-only catalogue queries retain item0 semantics.
- Relative movement computes in 64 bits and rejects destinations outside int32
  before calling the bot. Existing drop/trash false+error validation is retained.

`LuaArguments.hpp` contains the shared bounded integer conversions. Tests in
`ScriptingTests.cpp` cover OOM/recovery, initialization, repeated stack use,
syntax classification, interrupt restart and representative wrapping inputs.
The new binding regression asserts that invalid coordinates/items do not alter
position or inventory and that ordinary tile/item queries remain valid.

## Existing API contracts checked

- Bot/world properties precede same-named methods. Existing property regressions
  cover numeric x/y, world dimensions, names and explicit getter methods.
- `tile:isReadyToHarvest()` evaluates captured seed metadata and known growTime;
  existing tests cover growing/ripe/nonseed/unknown cases and table mutation.
  `tile:canHarvest()` is the compatibility seed-extra predicate, not a maturity
  check. Scripts that need ripe trees must use `isReadyToHarvest()`.
- Raw packet-table APIs deliberately remain low-level interfaces; the bounded
  direct-action change does not redefine their wire-field interpretation.

## Remaining review boundaries

WorldAPI `getTile`, `getTiles` and `getTilesSafe` now copy tiles under the world
read lock and release it before Lua allocation. BotAPI and WorldAPI now use
PlayerManager owning snapshots for local/player lookups and player lists.
The regression mutates the source tile from a Lua allocator callback and checks
that returned tile values stay from the earlier snapshot; it also proves that
the owning write lock can be acquired during Lua allocation.

A complete per-method compatibility inventory, adversarial network/disconnect
stress, live script gameplay and HTTP/file integration were not exhaustively
validated here. The operator requested no further builds; newly added numeric
binding tests are source-only until the operator's LLVM build runs them. Root
reports the earlier focused LuaRuntime run separately.

Compatibility correction: `bot:setSkin`, `setCountry`, `setMac`, `setRid` and
`updateBot` now return the existing `(false, message)` error shape with
`NOT_IMPLEMENTED`. Valid skin-range validation is retained, but unsupported
changes never claim success. These source changes and the new regressions have
not been built or executed after the operator's no-build directive.


The final source follow-up also moves standalone PlayerAPI getters onto owning
snapshots and rejects wrapping player/item lookup arguments there. `world:isPublic`
reads its lock flag under the world guard; `world:getTileParent` copies the
resolved tile under that guard and rejects missing, negative, malformed or
wrapping parent indices instead of silently resolving tile zero. An additional
parent-index regression and a PlayerManager snapshot-survives-clear regression
are source-only until the owner's LLVM test build runs them.
