#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Bot.hpp"

namespace zephyr::bot {

class AutoGeigerTask final : public AutomationTask {
public:
    static constexpr const char* kName = "auto-geiger";
    explicit AutoGeigerTask(BotConfig::AutoGeigerSettings settings);

    [[nodiscard]] const char* name() const override { return kName; }
    [[nodiscard]] bool restartable() const override { return false; }
    [[nodiscard]] static core::Status validate(const BotConfig::AutoGeigerSettings& settings);
    [[nodiscard]] core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t now) override;
    void stop(Bot& bot) override;

private:
    struct Point {
        int32_t x;
        int32_t y;
        bool operator==(const Point&) const = default;
    };
    struct Reward {
        uint16_t id;
        uint32_t baseline = 0;
        uint32_t amount = 0;
    };
    enum class Phase { Prepare, Search, SettleReward, Deposit, Recharge };

    TaskState prepare(Bot& bot, uint64_t now);
    TaskState search(Bot& bot, uint64_t now);
    TaskState pickup(Bot& bot, uint64_t now);
    TaskState deposit(Bot& bot, uint64_t now);
    TaskState travel(Bot& bot, std::string_view world, uint64_t now);
    TaskState fail(Bot& bot, const char* reason) const;
    void beginRewardWait(uint64_t now);
    void observe(const GeigerSignal& signal);
    [[nodiscard]] std::optional<Point> chooseProbe(Point position) const;
    [[nodiscard]] static uint32_t pointKey(Point point);

    BotConfig::AutoGeigerSettings settings_;
    Phase phase_ = Phase::Prepare;
    std::vector<Point> candidates_;
    std::unordered_set<uint32_t> tried_;
    std::optional<Point> target_;
    std::vector<Reward> rewards_;
    std::optional<uint32_t> beforeDrop_;
    uint32_t dropAmount_ = 0;
    uint64_t dropDeadline_ = 0;
    uint64_t pickupDeadline_ = 0;
    uint64_t actionAt_ = 0;
    uint64_t dwellUntil_ = 0;
    uint64_t minSignalAt_ = 0;
    uint64_t lastSignalAt_ = 0;
    uint64_t rechargeUntil_ = 0;
    uint64_t chargeDeadline_ = 0;
    uint64_t chargeWaitSinceMs_ = 0;
    uint64_t mapGeneration_ = 0;
    uint32_t deadBeforeHunt_ = 0;
    uint32_t warpAttempts_ = 0;
    uint32_t quietProbes_ = 0;
    uint32_t probeCount_ = 0;
    bool readAtProbe_ = false;
    bool chargeEquipSent_ = false;
    std::atomic<bool> stopped_{false};
};

} // namespace zephyr::bot
