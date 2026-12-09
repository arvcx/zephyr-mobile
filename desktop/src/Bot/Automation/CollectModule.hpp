#pragma once

#include "Bot/Automation/FleetModule.hpp"

namespace zephyr::bot {

/// Fleet-aware item collection.
///
/// Every bot running this module looks at the world's dropped items and claims
/// one before walking to it, so a fleet in the same world divides the loot
/// instead of all chasing the nearest drop. A drop you are standing on is
/// collected directly; otherwise the bot walks onto it (walking onto a tile
/// collects the item underfoot).
class CollectModule final : public FleetModule {
public:
    [[nodiscard]] std::string_view name() const override { return "collect"; }
    void tick(Bot& bot, FleetState& fleet) override;
};

} // namespace zephyr::bot
