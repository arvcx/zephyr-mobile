#pragma once

// No-tile farming: the "dummy" style loop.
//
// A normal farm plants seeds, waits for them to grow, harvests, and replants.
// A world of static blocks (a Malady-like target, a sign wall, a row of
// existing blocks) has no seed cycle to ride, so this task instead walks to a
// block, breaks it, picks up what it drops, and moves on without ever calling
// place().
//
// Everything it needs is already verified: World::findHarvestable() honours the
// real collision type from items.dat, so doors, locks and quest items are not
// candidates, and Inventory::isFull() is the server's own bag state rather than
// a local guess.

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Farming/FarmingEngine.hpp"
#include "Core/Json.hpp"

namespace zephyr::bot {

struct NoTileProfile {
    std::string name = "no-tile";
    std::string world = "FARM";

    /// Block the bot harvests. 0 means "any harvestable block", which is what
    /// a mixed target world needs.
    uint16_t targetItem = 0;
    /// Sent to the server as the fist/punch id. The game's fist is item 0.
    uint16_t punchItem = 0;

    int32_t searchRadius = 14;       ///< how far from the bot to look for a block
    int32_t reach = 2;               ///< tiles away a block may be broken from
    uint32_t actionDelayMs = 110;    ///< pacing between server actions
    uint32_t cycleDelayMs = 250;     ///< pause when nothing is in range
    uint32_t maxCycles = 0;          ///< 0 = unlimited
    bool stopWhenFull = true;        ///< idle once the bag is full
    /// Drop each harvest into this item's slot instead of keeping it, e.g. a
    /// chest. 0 keeps everything in the bag.
    uint16_t dropTarget = 0;
    /// Walk back to the start tile between passes. On by default: without it a
    /// long queue drifts the bot to the edge of the search radius and it stalls.
    bool returnToOrigin = true;

    [[nodiscard]] core::JsonValue toJson() const;
    static Result<NoTileProfile> fromJson(const core::JsonValue& value);
};

struct NoTileStats {
    uint64_t cycles = 0;
    uint64_t harvested = 0;
    uint64_t failed = 0;
    uint64_t itemsCollected = 0;
};

/// Harvests blocks without ever placing a tile.
class NoTileFarmingTask final : public AutomationTask {
public:
    explicit NoTileFarmingTask(NoTileProfile profile) : profile_(std::move(profile)) {}

    const char* name() const override { return "no-tile farming"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;
    void stop(Bot& bot) override;
    bool restartable() const override { return false; }
    core::JsonValue toJson() const override;

    [[nodiscard]] const NoTileProfile& profile() const noexcept { return profile_; }
    void setProfile(NoTileProfile profile) { profile_ = std::move(profile); }
    [[nodiscard]] const NoTileStats& stats() const noexcept { return stats_; }

private:
    struct Target {
        int32_t x = 0;
        int32_t y = 0;
    };

    /// Fills queue_ with every harvestable block in range, nearest first.
    void scan(Bot& bot, uint64_t nowMs);
    /// Walks back to where the scan started, if returnToOrigin is set.
    TaskState returnToOriginTile(Bot& bot, uint64_t nowMs);

    NoTileProfile profile_;
    NoTileStats stats_{};
    GrowthClock growth_;
    std::deque<Target> queue_;
    Target origin_{};
    size_t passIndex_ = 0;
    uint64_t nextActionAtMs_ = 0;
    uint64_t nextScanAtMs_ = 0;
    bool returning_ = false;
    bool warnedFull_ = false;
};

} // namespace zephyr::bot
