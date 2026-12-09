#pragma once

#include <mutex>
#include <optional>
#include <unordered_set>

#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"

namespace zephyr::bot {

struct ClearWorldCrew;

class AutoClearWorldTask final : public AutomationTask {
public:
    static constexpr char kName[] = "auto-clear-world";
    ~AutoClearWorldTask() override;
    const char* name() const override { return kName; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t now) override;
    void stop(Bot& bot) override;
    bool restartable() const override { return false; }
    bool resumesAfterDisconnect() const override { return true; }

private:
    struct Target {
        int32_t index;
        PathNode tile;
        PathNode stand;
        uint16_t foreground;
        uint16_t background;
    };

    TaskState chooseTarget(Bot& bot, uint64_t now);
    void releaseTarget(uint64_t clearedAt = 0);

    std::mutex mutex_;
    std::shared_ptr<ClearWorldCrew> crew_;
    std::optional<Target> target_;
    std::unordered_set<int32_t> stalled_;
    uint64_t generation_ = 0;
    uint64_t retryAt_ = 0;
    uint64_t deadline_ = 0;
    uint64_t nextPunchAt_ = 0;
    int32_t health_ = -1;
    size_t pathSize_ = 0;
    size_t cleared_ = 0;
};

} // namespace zephyr::bot
