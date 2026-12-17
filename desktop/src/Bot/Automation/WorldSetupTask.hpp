#pragma once

#include <optional>
#include <unordered_set>
#include <vector>

#include "Bot/Automation/AutomationManager.hpp"

namespace zephyr::bot {

inline constexpr uint16_t kSetupSmallLock = 202;
inline constexpr uint16_t kSetupSignalJammer = 226;
inline constexpr uint16_t kSetupWorldLock = 242;
inline constexpr uint16_t kSetupUntradeableWorldLock = 9640;

enum class SetupLock : uint16_t {
    Small = kSetupSmallLock, Big = 204, Huge = 206, World = kSetupWorldLock,
    FirstWorld = kSetupUntradeableWorldLock
};

[[nodiscard]] const char* setupLockName(SetupLock lock);

struct WorldSetupPlan {
    bool smallLock = false;
    bool jammer = false;
    std::string storage;
    bool randomWorld = false;
    int nameLength = 5;
    int maxAttempts = 10;
    SetupLock lock = SetupLock::World;
    std::string reclaimWorld;
    /// Team member user ids for obstacle handling on the setup tiles.
    /// Empty = solo (no team).
    std::vector<uint32_t> teamBotIds;
    uint16_t lockItem() const { return static_cast<uint16_t>(lock); }
    bool placeSmallLock() const { return smallLock && !randomWorld; }
    bool needsStorage() const { return placeSmallLock() || jammer; }
    bool canStockLock() const { return randomWorld && lock != SetupLock::FirstWorld; }
    bool enabled() const { return randomWorld || needsStorage(); }
};

class WorldSetupTask final : public AutomationTask {
public:
    WorldSetupTask(TaskPtr work, WorldSetupPlan plan)
        : work_(std::move(work)), plan_(std::move(plan)) {}
    WorldSetupTask(TaskPtr work, std::shared_ptr<WorldSetupTask> leader)
        : work_(std::move(work)), leader_(std::in_place, leader) {}

    const char* name() const override { return work_->name(); }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t now) override;
    void stop(Bot& bot) override;
    bool restartable() const override { return false; }
    bool resumesAfterDisconnect() const override { return work_->resumesAfterDisconnect(); }
    std::string reconnectWorld() const override;

private:
    enum class Phase {
        WaitForLeader, JoinTeam, WaitForAccess, Prepare, ToReclaim, Reclaim, Search,
        Acquire, ToStorage, Stock, Return, Install, Work
    };
    struct Supply {
        uint16_t id;
        int32_t x;
        int32_t y;
    };

    TaskState runWork(Bot& bot);
    TaskState waitForLeader(Bot& bot);
    TaskState waitForAccess(Bot& bot, uint64_t now);
    TaskState prepare(Bot& bot, uint64_t now);
    TaskState reclaim(Bot& bot, uint64_t now);
    TaskState search(Bot& bot, uint64_t now);
    TaskState travel(Bot& bot, std::string_view target, Phase next, uint64_t now);
    TaskState stock(Bot& bot, uint64_t now);
    TaskState install(Bot& bot, uint64_t now);

    TaskPtr work_;
    WorldSetupPlan plan_;
    std::optional<std::weak_ptr<WorldSetupTask>> leader_;
    mutable std::mutex mutex_;
    std::shared_ptr<int> lease_;
    std::string destination_;
    std::string candidate_;
    std::unordered_set<std::string> attemptedWorlds_;
    uint64_t searchDeadline_ = 0;
    uint64_t candidateReadyAt_ = 0;
    bool claimSent_ = false;
    std::optional<Supply> claim_;
    std::optional<Supply> randomJammer_;
    std::optional<Supply> reclaimTarget_;
    std::vector<Supply> supplies_;
    Phase phase_ = Phase::Acquire;
    size_t supplyIndex_ = 0;
    uint64_t generation_ = 0;
    uint64_t deadline_ = 0;
    uint64_t retryAt_ = 0;
    bool dropSent_ = false;
    bool placeSent_ = false;
    bool stopped_ = false;
    /// Shared punch budget for clearing occupied setup tiles (one block each).
    int clearPunches_ = 0;
    bool strangerLogged_ = false;
    /// Jammer activation: 0 not sent, 1 sent awaiting echo, 2 done or given up.
    int jammerPunchStage_ = 0;
    int jammerPunchRetries_ = 0;
};

} // namespace zephyr::bot
