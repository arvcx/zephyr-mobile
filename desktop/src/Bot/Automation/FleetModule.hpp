#pragma once

// In-engine, fleet-aware automation modules.
//
// A module is a piece of native C++ that runs inside a bot's tick and is handed
// the shared FleetState, so it can see the rest of the fleet and coordinate. This
// is the alternative to a per-bot Lua VM: the coordination (claim a target, spread
// out, divide loot) is engine logic that every module can use, instead of script
// logic each author has to reinvent.
//
// A module never owns the bot or the connection. It reads the bot's world/player
// state and calls the bot's paced verbs (walkTo, punch, collectObject, ...). The
// bot re-checks whether a module is enabled each tick, so a module can be toggled
// live through FleetState's AutomationConfig.

#include <memory>
#include <string>
#include <string_view>

#include "Bot/FleetState.hpp"

namespace zephyr::bot {

class Bot;

/// One tick's worth of work. Returns after doing at most one thing, because the
/// bot tick is short and the pacer gates the next action anyway.
class FleetModule {
public:
    virtual ~FleetModule() = default;

    /// Stable name used in AutomationConfig (e.g. "collect").
    [[nodiscard]] virtual std::string_view name() const = 0;

    /// Called once per bot tick while the module is enabled for this bot.
    virtual void tick(Bot& bot, FleetState& fleet) = 0;
};

using FleetModulePtr = std::unique_ptr<FleetModule>;

} // namespace zephyr::bot
