#pragma once

// Auto-buy a world lock (item 9640) from a vending machine and drop it.
//
// The shape, and what is deliberately not in it:
//
// - Gems gate everything. `Bot::gems()` is only meaningful once the server has
//   reported the balance (`hasBalance()`), and the check runs *before* the
//   warp: a world load spent for a purchase the balance cannot afford is the
//   burst pattern the login gate exists to avoid.
// - The vending machine is found by its tile extra (`kVendingMachine`),
//   nearest first, the same search shape `TutorialTask::findForeground` uses.
//   `Bot::wrench` walks adjacent by itself, so no walk logic lives here.
// - The purchase is the dialog's own buy button, answered by label. The
//   vending dialog's exact shape is unverified: if the dialog carries no
//   button whose label contains "buy", the task logs the dialog name and
//   buttons at Info and waits instead of guessing (Mori's `action|buy` text
//   action exists, but the pack id it takes is invented here if used, so it
//   is not used).
// - One purchase at a time: after the answer, the task waits until the server
//   confirms the lock in the bag (`countOf(9640) > 0`) before it warps to the
//   drop target and drops. The drop is `Bot::drop`, whose own two-frame dialog
//   flow answers itself on the bot's tick.

#include <cstdint>
#include <string>

#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Bot.hpp"
#include "Core/Json.hpp"
#include "Game/World/World.hpp"

namespace zephyr::bot {

class AutoBuyWlTask final : public AutomationTask {
public:
    AutoBuyWlTask() = default;

    const char* name() const override { return "auto-buy-wl"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;
    void stop(Bot& bot) override;
    bool restartable() const override { return false; }
    core::JsonValue toJson() const override;

    /// The gems gate as one decision: the balance must be known *and* at or
    /// above the threshold. Public and static so the "no warp while short"
    /// rule is pinned without a world, the same reason `Bot::tileInReach` is.
    [[nodiscard]] static bool gemsSufficient(bool hasBalance, uint64_t gems, uint64_t threshold);

    /// The label of the first button whose text contains "buy"
    /// (case-insensitive), or "" when the dialog has none. Public and static
    /// for the same reason: the label match is the whole purchase decision.
    [[nodiscard]] static std::string findBuyButton(const DialogRequest& dialog);

    /// The nearest vending-machine tile (`tileExtra::kVendingMachine`) to
    /// (px, py), Manhattan distance. Public and static so the search rule can
    /// be pinned against a loaded world.
    [[nodiscard]] static bool findNearestVending(const game::World& world, int32_t px, int32_t py,
                                                 int32_t& outX, int32_t& outY);

private:
    enum class Phase { Buy, WaitDialog, WaitBag, Drop, Done };

    /// One warp leg (to the vending world, or to the drop target). Returns
    /// true when the bot is standing in `target` and may act. A paced-out
    /// warp is not a failure; a refused one fails the task.
    [[nodiscard]] bool ensureWorld(Bot& bot, std::string_view target);

    Phase phase_ = Phase::Buy;
    uint64_t wrenchedAtMs_ = 0;
    uint64_t nextActionAtMs_ = 0;
    /// The last Info/Debug line, so a state that persists (short on gems, no
    /// vending machine, unanswered dialog) is logged once, not every tick.
    std::string lastNoted_;
    void note(Bot& bot, core::LogLevel level, const std::string& message);
};

} // namespace zephyr::bot
