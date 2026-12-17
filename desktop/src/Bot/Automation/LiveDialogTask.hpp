#pragma once
#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Automation/ActivityRules.hpp"
#include <map>

namespace zephyr::bot {
class LiveDialogTask final : public AutomationTask {
public:
    enum class Kind { Surgery, Crime };
    enum class Phase { Idle, Starting, WaitingForDialog, Evaluating, ExecutingAction, WaitingForUpdate, Completed, Failed, Paused, Stopped };
    enum class Outcome { None, Success, Failure };
    using Choice = activity::Choice;
    using Config = BotConfig::ActivitySettings;
    struct Progress {
        std::string status = "Idle", patient, previousAction, proposedAction;
        uint32_t turns = 0, skillFailures = 0, consecutiveFailures = 0;
        bool paused = false;
        Phase phase = Phase::Idle;
        Outcome outcome = Outcome::None;
        uint64_t elapsedMs = 0;
        std::map<uint16_t, uint32_t> consumed, received;
        std::vector<std::string> history;
    };
    explicit LiveDialogTask(Kind kind);
    LiveDialogTask(Kind kind, Config config);
    const char* name() const override { return kind_ == Kind::Surgery ? "auto-surgery" : "auto-crime"; }
    bool restartable() const override { return false; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t now) override;
    void stop(Bot&) override;
    void pause(bool value);
    Progress progress() const;
    static Choice choose(Kind kind, const DialogRequest& dialog);
    static std::string fields(Kind kind, const DialogRequest& dialog, std::string_view button);
    static Outcome outcome(Kind kind, std::string_view serverText);
    static bool skillFailure(std::string_view serverText);
    static const char* phaseName(Phase phase);
private:
    void hold(std::string reason);
    TaskState finish(Outcome outcome, std::string reason);
    void accountInventory(Bot& bot);
    Kind kind_;
    const Config config_;
    mutable std::mutex mutex_;
    Progress progress_;
    uint64_t sequence_ = 0, consoleSequence_ = 0, deadline_ = 0, next_ = 0, startedAt_ = 0;
    uint64_t worldGeneration_ = 0;
    std::string world_, lastText_, lastButton_, diagnosis_;
    unsigned unchanged_ = 0;
    bool stopped_ = false, fixed_ = false, pendingFix_ = false, failureSinceAction_ = false;
    std::optional<unsigned> pendingFixIncisions_;
    std::optional<std::pair<int,int>> crimeTarget_;
    std::map<uint16_t, uint32_t> inventory_;
    uint32_t inventoryVersion_ = 0;
};
}
