#pragma once

// Farming automation.
//
//   select world → analyse tiles → find target → pathfind → act → verify →
//   collect / replant → repeat
//
// The profile holds every tunable the UI exposes; the task itself only reads it.

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Farming/FactoryPlan.hpp"
#include "Bot/Farming/PlantHarvestPlan.hpp"
#include "Core/Json.hpp"

namespace zephyr::game {
class ItemDatabase;
struct Tile;
} // namespace zephyr::game

namespace zephyr::bot {

struct BotConfig;

/// Remembers when each crop started growing, so a harvest can wait for it.
///
/// The game's own signal is `tileFlags::kIsSeedling`. Two facts make that flag
/// insufficient on its own, and both are recorded here rather than assumed:
///
///  - the clear is not always delivered: this server sends tree state with no
///    extra data (AGENTS §5.5e), so a flag set when the map arrived can stay set
///    for the whole session, which would leave the farm harvesting nothing;
///  - a tile the bot planted comes back through the type 3 echo with no flags at
///    all, so it would look ripe the instant it went into the ground.
///
/// So the first sighting of a growing crop is timed, and once the seed's own
/// `growTime` (real items.dat data) has passed the crop is harvested whether or
/// not the flag cleared. A stale flag then costs one grow cycle, not the farm.
class GrowthClock {
public:
    /// True when the crop on this tile may be harvested. Records the tile the
    /// first time it is seen growing; a later call does not move the deadline.
    [[nodiscard]] bool cropReady(const game::Tile& tile, const game::ItemDatabase* items,
                                 int32_t x, int32_t y, uint64_t nowMs);

    /// Starts the grow window of a tile the bot has just planted.
    void markPlanted(int32_t x, int32_t y, uint64_t nowMs);

    void clear() noexcept { since_.clear(); }

private:
    std::unordered_map<uint32_t, uint64_t> since_;
};

struct FarmProfile {
    std::string name = "default";
    std::string world = "FARM";

    uint16_t targetItem = 0;           ///< item the bot collects: a planted tile keeps
                                       ///< the seed id in `foreground` while it grows,
                                       ///< so this is normally the seed as well. 0 = none.
    uint16_t plantItem = 0;            ///< the seed the bot re-plants (see isSeedItem).
                                       ///< 0 = none chosen; replanting is refused without one.
    uint16_t harvestTool = 0;          ///< pick/shovel id, 0 = bare hand
    uint16_t dropItem = 0;             ///< where collected items go, 0 = keep

    int32_t searchRadius = 12;         ///< tiles around the bot
    int32_t maxTargetsPerCycle = 4;    ///< how many tiles to fill per pass
    uint32_t actionDelayMs = 110;      ///< pacing between server actions
    uint32_t cycleDelayMs = 600;       ///< pause between passes
    bool replant = true;
    bool dropCollected = false;
    bool followDiagonally = true;
    uint32_t maxCycles = 0;            ///< 0 = unlimited
    bool stopWhenFull = true;

    [[nodiscard]] core::JsonValue toJson() const;
    static Result<FarmProfile> fromJson(const core::JsonValue& value);
};

struct FarmStats {
    uint64_t cycles = 0;
    uint64_t collected = 0;
    uint64_t planted = 0;
    uint64_t failed = 0;
    uint64_t itemsHarvested = 0;
};

/// Farming task for one bot.
class FarmingTask final : public AutomationTask {
public:
    explicit FarmingTask(FarmProfile profile, bool plantAboveSupport = false)
        : profile_(std::move(profile)), plantAboveSupport_(plantAboveSupport) {}

    const char* name() const override { return "farming"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;
    void stop(Bot& bot) override;
    bool restartable() const override { return false; }
    core::JsonValue toJson() const override;

    [[nodiscard]] const FarmProfile& profile() const noexcept { return profile_; }
    void setProfile(FarmProfile profile) { profile_ = std::move(profile); }
    [[nodiscard]] const FarmStats& stats() const noexcept { return stats_; }
    [[nodiscard]] uint16_t currentTargetItem() const noexcept { return currentItem_; }

private:
    bool canPlantAt(const Bot& bot, int32_t x, int32_t y, const game::Tile& tile) const;

    struct Target {
        int32_t x = 0;
        int32_t y = 0;
    };

    TaskState collectOrHarvest(Bot& bot, const Target& target, uint64_t nowMs);
    TaskState plant(Bot& bot, const Target& target, uint64_t nowMs);

    FarmProfile profile_;
    bool plantAboveSupport_ = false;
    FarmStats stats_{};
    GrowthClock growth_;
    std::deque<Target> queue_;
    std::vector<Target> currentPass_;
    size_t passIndex_ = 0;
    uint16_t currentItem_ = 0;
    bool planting_ = false;
    uint64_t nextActionAtMs_ = 0;
    bool waiting_ = false;
};

/// Joins a list of worlds in order, then returns to the first.
class WorldRotationTask final : public AutomationTask {
public:
    explicit WorldRotationTask(std::vector<std::string> worlds, uint32_t dwellMs = 30000);

    const char* name() const override { return "world rotation"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;
    bool restartable() const override { return false; }
    [[nodiscard]] size_t size() const noexcept { return worlds_.size(); }
    [[nodiscard]] size_t index() const noexcept { return index_; }

private:
    std::vector<std::string> worlds_;
    uint32_t dwellMs_;
    size_t index_ = 0;
    uint64_t joinedAtMs_ = 0;
};

/// A native farm rotation. World names may include a door suffix (`WORLD:DOOR`)
/// for warp; matching uses the world portion reported by the server.
struct RotationPlan {
    std::vector<std::string> farms;
    std::string homeWorld;
    std::string seedStorageWorld;
    uint16_t blockId = 0;
    uint16_t seedId = 0;
    uint32_t farmSeconds = 120;
    uint32_t homeSeconds = 30;
    uint32_t seedDropAmount = 100;
    uint32_t seedStorageThreshold = 0;
    uint32_t restSeconds = 0;
    uint32_t gemLimit = 0;
    bool replant = true;
};

[[nodiscard]] RotationPlan rotationPlanFromConfig(const BotConfig& config);

class PlantHarvestTask final : public AutomationTask {
public:
    static constexpr char kName[] = "plant-harvest";
    explicit PlantHarvestTask(PlantHarvestPlan plan) : plan_(std::move(plan)) {}
    [[nodiscard]] const char* name() const override { return kName; }
    [[nodiscard]] core::Status validate(const Bot& bot) const;
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t now) override;
    void stop(Bot& bot) override;
    [[nodiscard]] bool restartable() const override { return false; }

private:
    enum class Phase { Farm, Storage };
    enum class SpliceStage { FirstSent, SecondSent };
    struct SpliceTarget {
        int32_t x;
        int32_t y;
        SpliceStage stage;
        uint64_t deadline;
    };
    void enter(Bot& bot, Phase phase);
    TaskState fail(Bot& bot, std::string_view reason);
    TaskState farm(Bot& bot, uint64_t now);
    TaskState collectSpliceSeeds(Bot& bot, uint64_t now);
    TaskState splice(Bot& bot, uint64_t now);

    PlantHarvestPlan plan_;
    size_t farmIndex_ = 0;
    Phase phase_ = Phase::Farm;
    bool arrived_ = false;
    uint64_t warpAt_ = 0;
    uint64_t worldGeneration_ = 0;
    uint64_t phaseAt_ = 0;
    uint16_t crop_ = 0;
    uint16_t storageSeed_ = 0;
    std::optional<SpliceTarget> spliceTarget_;
    uint64_t collectAgainAt_ = 0;
    size_t spliceCount_ = 0;
    uint32_t splicePairLimit_ = 0;
    std::unique_ptr<FarmingTask> farmer_;
    std::unique_ptr<AutomationTask> collector_;
};

class FactoryTask final : public AutomationTask {
public:
    explicit FactoryTask(FactoryPlan plan) : plan_(std::move(plan)) {}
    [[nodiscard]] const char* name() const override { return "factory"; }
    [[nodiscard]] core::Status validate(const Bot& bot) const;
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t now) override;
    void stop(Bot& bot) override;
    [[nodiscard]] bool restartable() const override { return false; }

private:
    enum class Phase { Harvest, Break, Plant, Grind, Store };
    TaskState fail(std::string_view reason);
    TaskState step(const core::Status& status);
    void enter(Phase phase);
    TaskState grindWheat(Bot& bot, uint64_t now);

    FactoryPlan plan_;
    GrowthClock growth_;
    Phase phase_ = Phase::Harvest;
    uint16_t block_ = 0;
    uint16_t flour_ = 0;
    uint16_t grinder_ = 0;
    uint16_t dropItem_ = 0;
    uint64_t grinderDialog_ = 0;
    uint32_t wheatBefore_ = 0;
    uint32_t flourBefore_ = 0;
    bool grindSubmitted_ = false;
    uint64_t warpAt_ = 0;
    uint64_t deadline_ = 0;
    int32_t pendingX_ = -1;
    uint16_t pendingForeground_ = 0;
    uint32_t collectingUid_ = 0;
    uint64_t collectUntil_ = 0;
    uint32_t beforeDrop_ = 0;
    uint32_t requestedDrop_ = 0;
    bool breaking_ = false;
    std::string activeTarget_;
    uint64_t worldGeneration_ = 0;
    bool arrived_ = false;
};

class FarmRotationTask final : public AutomationTask {
public:
    explicit FarmRotationTask(RotationPlan plan) : plan_(std::move(plan)) {}
    const char* name() const override { return "farm rotation"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;
    void stop(Bot& bot) override;
    bool restartable() const override { return false; }
    core::JsonValue toJson() const override;

private:
    enum class Phase : uint8_t { Farm, SeedStorage, Home, Rest };
    void enter(Phase phase, uint64_t nowMs);
    void nextFarm(uint64_t nowMs);
    bool worldReady(Bot& bot, std::string_view target, uint64_t nowMs);
    uint32_t seedCount(const Bot& bot) const;

    RotationPlan plan_;
    Phase phase_ = Phase::Farm;
    size_t farmIndex_ = 0;
    uint64_t phaseAtMs_ = 0;
    uint64_t restUntilMs_ = 0;
    uint64_t warpRequestedAtMs_ = 0;
    uint64_t worldGeneration_ = 0;
    uint64_t dropRequestedAtMs_ = 0;
    bool arrived_ = false;
    bool warpFailed_ = false;
    bool dropRequested_ = false;
    uint32_t seedsBeforeDrop_ = 0;
    std::unique_ptr<AutomationTask> worker_;
    std::unique_ptr<AutomationTask> collector_;
};

/// Replants every empty tile that has a farmable background.
class ReplantTask final : public AutomationTask {
public:
    ReplantTask(uint16_t plantItem, int32_t radius, uint32_t actionDelayMs);

    const char* name() const override { return "replant"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;
    bool restartable() const override { return false; }
    [[nodiscard]] uint32_t planted() const noexcept { return planted_; }

private:
    uint16_t plantItem_;
    int32_t radius_;
    uint32_t actionDelayMs_;
    std::vector<std::pair<int32_t, int32_t>> tiles_;
    size_t index_ = 0;
    uint32_t planted_ = 0;
    uint64_t nextActionAtMs_ = 0;
};

/// Waits for a condition (used by scripts and by the reconnect helper).
class WaitTask final : public AutomationTask {
public:
    WaitTask(uint32_t durationMs) : durationMs_(durationMs) {}

    const char* name() const override { return "wait"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;

private:
    uint32_t durationMs_;
    uint64_t startedAtMs_ = 0;
};

} // namespace zephyr::bot
