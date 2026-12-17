#pragma once
#include <array>
#include <atomic>
#include <optional>
#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Bot.hpp"

namespace zephyr::bot {
class AutoGhostTask final : public AutomationTask {
public:
    static constexpr const char* kName = "auto-ghost";
    explicit AutoGhostTask(BotConfig::AutoGhostSettings settings) : settings_(std::move(settings)) {}
    const char* name() const override { return kName; }
    bool restartable() const override { return false; }
    static core::Status validate(const BotConfig::AutoGhostSettings& settings);
    struct Site { int32_t x, y; }; // Jar tile; the bot stands one tile above it.
    static std::optional<Site> captureSite(const game::World& world, const game::Npc& ghost, uint64_t now);
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t now) override;
    void stop(Bot& bot) override;
private:
    void phase(Bot& bot, GhostHuntPhase phase, const char* detail);
    TaskState fail(Bot& bot, const char* detail);
    TaskState finishAttempt(Bot& bot, uint64_t now, bool captured);
    TaskState shoot(Bot& bot, const game::Npc& ghost, uint64_t now, uint64_t positionTime);
    TaskState collect(Bot& bot, uint64_t now);
    TaskState beginRestock(Bot& bot, uint64_t now);
    TaskState supplies(Bot& bot, uint64_t now);
    TaskState travel(Bot& bot, std::string_view target, uint64_t now);
    TaskState resumeHunt(Bot& bot, uint64_t now);
    static bool supportedSite(const game::World& world, int32_t x, int32_t jarY);
    static bool ghostClose(const game::Npc& ghost, const game::Player& player, uint64_t now);
    std::optional<uint16_t> item(const Bot& bot, std::string_view name) const;
    bool wearing(const Bot& bot, uint16_t id) const;

    BotConfig::AutoGhostSettings settings_;
    GhostHuntSnapshot state_;
    std::array<uint64_t,256> retryAfter_{};
    std::array<uint16_t,2> equipment_{};
    std::optional<uint16_t> pendingEquipment_;
    uint16_t jar_=0, filled_=0, seed_=0;
    uint32_t rewardBefore_=0, seedBefore_=0, dropBefore_=0, consecutiveMisses_=0;
    uint32_t shotsBefore_=0, outOfRange_=0, invalidAim_=0;
    uint64_t nextAction_=0, deadline_=0, equipmentDeadline_=0, searchDeadline_=0;
    uint64_t shotAt_=0, walkAt_=0, supplyDeadline_=0, travelDeadline_=0, travelGeneration_=0;
    std::string huntWorld_, travelTarget_;
    bool travelSent_=false, travelArrived_=false;
    std::array<uint32_t,2> earned_{};
    uint32_t depositBefore_=0, depositCount_=0;
    size_t depositIndex_=0;
    uint64_t generation_=0, placedAt_=0, activeAt_=0, expiresAt_=0;
    bool worldReady_=false, warpSent_=false;
    unsigned pursuitExtensions_=0;
    std::atomic<bool> stopped_{false};
    std::mutex stateMutex_;
};
}
