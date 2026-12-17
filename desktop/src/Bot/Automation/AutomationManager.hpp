#pragma once

// Automation engine.
//
// Tasks are pluggable units of work with an explicit lifecycle
// (pending → running → waiting → completed/failed/cancelled). Farming, world
// rotation, collection and replanting are all tasks, so nothing about
// automation is hardcoded into Bot.

#include <atomic>
#include <utility>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "Bot/BotState.hpp"
#include "Core/Error.hpp"
#include "Core/EventBus.hpp"
#include "Core/Json.hpp"

namespace zephyr::bot {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

class Bot;

class AutomationTask {
public:
    virtual ~AutomationTask() = default;

    [[nodiscard]] virtual const char* name() const = 0;
    [[nodiscard]] virtual core::Status start(Bot& bot) = 0;
    /// Called on every automation tick; return Waiting to yield the tick.
    virtual TaskState update(Bot& bot, uint64_t nowMs) = 0;
    virtual void stop(Bot&) {}
    [[nodiscard]] virtual bool restartable() const { return true; }
    [[nodiscard]] virtual bool resumesAfterDisconnect() const { return false; }
    [[nodiscard]] virtual std::string reconnectWorld() const { return {}; }
    [[nodiscard]] virtual core::JsonValue toJson() const { return core::JsonValue::object(); }
};

using TaskPtr = std::shared_ptr<AutomationTask>;

/// One queued unit of work.
struct TaskEntry {
    TaskPtr task;
    TaskState state = TaskState::Pending;
    uint32_t attempts = 0;
    uint32_t maxAttempts = 3;
    uint64_t startedAtMs = 0;
    uint64_t completedAtMs = 0;
    core::Error error;
    std::string detail;
};

struct AutomationStats {
    size_t queued = 0;
    size_t running = 0;
    uint64_t started = 0;
    uint64_t completed = 0;
    uint64_t failed = 0;
    uint64_t cancelled = 0;
};

class AutomationManager {
public:
    explicit AutomationManager(Bot* owner) : owner_(owner) {}
    ~AutomationManager();

    AutomationManager(const AutomationManager&) = delete;
    AutomationManager& operator=(const AutomationManager&) = delete;

    /// Appends a task. The queue drains on tick().
    core::Status enqueue(TaskPtr task, uint32_t maxAttempts = 3);
    /// Nonempty while a built-in activity is held out of the public client.
    [[nodiscard]] static std::string_view disabledReason(std::string_view name) noexcept;

    /// Clears the queue and stops the running task.
    void cancelAll();
    bool suspendForReconnect(std::string_view currentWorld);
    [[nodiscard]] bool reconnectPending() const;
    /// Cancels the running task only; the queue keeps its order.
    /// page uses it to show whether AutoFarm is on without holding a pointer to
    /// a task the queue may already have completed and erased.
    [[nodiscard]] bool hasTaskNamed(std::string_view name) const;
    /// Removes the first task with this name and stops it if it was running.
    core::Status cancelTaskNamed(std::string_view name);
    [[nodiscard]] bool hasTask(const TaskPtr& task) const;
    core::Status cancelTask(const TaskPtr& task);

    /// Runs one iteration. Never blocks.
    void tick(uint64_t nowMs);

    [[nodiscard]] std::string currentTaskName() const;
    [[nodiscard]] TaskState currentTaskState() const;
    [[nodiscard]] AutomationStats stats() const;
    [[nodiscard]] core::JsonValue toJson() const;
    [[nodiscard]] bool idle() const;

    /// Per-task execution log, surfaced in the bot detail panel.
    [[nodiscard]] std::vector<std::string> history() const;

private:
    core::Status cancelMatchingTask(std::string_view name, const AutomationTask* task);
    void finish(TaskEntry& entry, TaskState state, core::Error error = Error::none());
    void record(std::string line);

    Bot* owner_ = nullptr;
    mutable std::mutex mutex_;
    std::deque<TaskEntry> queue_;
    std::string resumeWorld_;
    bool resumeJoinSent_ = false;
    std::vector<std::string> history_;
    std::atomic<uint64_t> started_{0};
    std::atomic<uint64_t> completed_{0};
    std::atomic<uint64_t> failed_{0};
    std::atomic<uint64_t> cancelled_{0};
};

} // namespace zephyr::bot
