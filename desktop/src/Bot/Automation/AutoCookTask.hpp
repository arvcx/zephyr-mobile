#pragma once

#include <mutex>
#include <map>
#include <optional>

#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Bot.hpp"
#include "Game/Items/CookingRecipes.hpp"

namespace zephyr::bot {

class AutoCookTask final : public AutomationTask {
public:
    static constexpr const char* kName = "auto-cook";
    using Position = std::pair<int32_t, int32_t>;

    struct OvenProgress {
        Position position;
        enum class State { Waiting, Preparing, Cooking, Completed, Failed } state = State::Waiting;
        uint32_t remainingMs = 0;
        float fraction = 0.0f;
    };

    struct Progress {
        std::string status = "Queued";
        std::vector<OvenProgress> ovens;
        uint32_t succeeded = 0;
        uint32_t failed = 0;
        uint32_t remainingMs = 0;
        float fraction = 0.0f;
        bool finished = false;
    };

    explicit AutoCookTask(BotConfig::CookingSettings settings);
    const char* name() const override { return kName; }
    bool restartable() const override { return false; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t now) override;
    void stop(Bot& bot) override;
    [[nodiscard]] Progress progress() const;

    [[nodiscard]] static std::string heatReply(const DialogRequest& dialog, Position oven,
                                                uint16_t item, game::cooking::Heat heat);

private:
    enum class Phase { Prepare, ToStorage, Stock, Return, Cooking, ToOutput, Deposit, ReturnFromOutput };
    enum class OvenPhase { Queued, Heat, Confirm, Insert, Finish, Result, Done };
    struct OvenRun {
        OvenPhase phase = OvenPhase::Queued;
        size_t step = 0;
        uint64_t startedAt = 0;
        uint64_t deadline = 0;
        uint64_t dialogSequence = 0;
        uint32_t before = 0;
        uint32_t ingredientCount = 0;
    };
    struct Insertion {
        uint16_t item;
        uint32_t atMs;
    };

    [[nodiscard]] TaskState fail(Bot& bot, std::string message);
    [[nodiscard]] TaskState cook(Bot& bot, uint64_t now);
    [[nodiscard]] size_t batchSize(const Bot& bot) const;
    [[nodiscard]] uint16_t missingIngredient(const Bot& bot, size_t cycles = 1) const;
    [[nodiscard]] TaskState travel(Bot& bot, uint64_t now, const std::string& source,
                                  const std::string& world, Phase next);
    [[nodiscard]] TaskState deposit(Bot& bot, uint64_t now);
    [[nodiscard]] TaskState stock(Bot& bot, uint64_t now);
    [[nodiscard]] bool expired(uint64_t now) const { return now >= waitUntil_; }

    const BotConfig::CookingSettings settings_;
    mutable std::mutex mutex_;
    Progress progress_;
    Phase phase_ = Phase::Prepare;
    std::string storage_;
    std::string output_;
    std::map<uint16_t, uint32_t> outputs_;
    uint32_t depositBefore_ = 0;
    uint32_t depositCount_ = 0;
    std::string pendingWarp_;
    std::string restockError_;
    Position cookPosition_{-1, -1};
    uint64_t restockAt_ = 0;
    uint64_t retryStorageAt_ = 0;
    uint64_t positionDeadline_ = 0;
    size_t pathfindingMaxNodes_ = 0;
    bool stopped_ = false;
    std::vector<Insertion> insertions_;
    std::vector<uint16_t> resultItems_;
    std::vector<uint16_t> failureItems_;
    std::vector<uint32_t> resultCounts_;
    std::vector<uint32_t> failureCounts_;
    std::vector<OvenRun> runs_;
    std::optional<size_t> pending_;
    size_t batchRemaining_ = 0;
    size_t nextOven_ = 0;
    uint32_t duration_ = 0;
    uint64_t generation_ = 0;
    uint64_t waitUntil_ = 0;
};

} // namespace zephyr::bot
