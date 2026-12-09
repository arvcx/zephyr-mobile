#pragma once

// The Lucifer-compatible part of the Lua surface.
//
// Why this exists: Lucifer is the bot whose scripts users already have, and its
// API is the one they type from muscle memory. Making those scripts run here is
// cheaper than asking every user to rewrite them, and it costs no engine change
// at all — everything below is a thin adapter over bindings that already exist.
//
// The rule this file follows is: **never add a second implementation of
// something the engine already has.** Where Lucifer's name and Zephyr's differ,
// this file aliases; where the engine has the capability under a different
// shape, it adapts; only genuinely missing capabilities are implemented.
//
//   Lucifer name        -> what this file does
//   -----------------------------------------------------------------
//   getInfo / getInfos  -> ALREADY PRESENT in InventoryAPI; widened there to
//                          read the catalogue when no bot is attached, and not
//                          duplicated here
//   read / write        -> alias of the existing file.read / file.write, with
//                          the script directory as the sandbox
//   getUsername         -> NEW (the bot's own name)
//   getLocal            -> already present, untouched
//   addBot (table form) -> adapter onto the existing addBot(string, token);
//                          string arguments still forward unchanged
//   removeBot           -> NEW (BotManager::remove)
//   sendRaw             -> already present as a bot method
//   removeColor         -> already present, untouched
//
// Deliberately not ported: `runThread` (this runtime has one cooperative thread;
// Zephyr's own runThread documents the same ceiling), `addUbiBot` (needs a
// Google/Ubisoft password flow this build does not implement), and the whole
// auto-farm/auto-fish/auto-cook automation namespace (bot-side behaviours, not
// API surface — a script setting `bot.auto_farm.enabled` would be writing to a
// field nothing reads).

extern "C" {
#include <lua.h>
}

namespace zephyr::scripting {

/// Installs the Lucifer-compatible globals that are not already present.
///
/// Called after the native bindings, so an alias can forward to them. Every
/// name is installed only if the Lua global is still nil: a real binding always
/// wins over a compatibility alias, which is what stops this file from
/// shadowing the engine as it grows.
void installLuciferCompat(::lua_State* lua);

} // namespace zephyr::scripting
