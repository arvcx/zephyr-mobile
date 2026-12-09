#pragma once

#include "Bot/Automation/FleetModule.hpp"

namespace zephyr::bot {

/// Fleet-aware spread.
///
/// When two bots are stacked on the same tile (which happens right after a
/// world load, or when several bots are told to go to one spot), the higher-id
/// bot steps aside to a free neighbour. Without a shared registry a bot cannot
/// know it is standing on another, so this is the smallest demonstration of what
/// the fleet registry buys: no per-bot script needed.
class SpreadModule final : public FleetModule {
public:
    [[nodiscard]] std::string_view name() const override { return "spread"; }
    void tick(Bot& bot, FleetState& fleet) override;
};

} // namespace zephyr::bot
