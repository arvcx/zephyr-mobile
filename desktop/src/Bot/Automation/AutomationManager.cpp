#include "Bot/Automation/AutomationManager.hpp"

#include <algorithm>

#include "Bot/Bot.hpp"
#include "Bot/BotEvents.hpp"
#include "Core/Logger.hpp"

namespace zephyr::bot {

namespace {
constexpr const char* kSubsystem = "bot.automation";
constexpr size_t kMaxHistory = 40;
void stopTask(const TaskPtr& task, Bot& owner) noexcept {
    try { task->stop(owner); }
    catch (const std::exception& error) { LUM_ERROR(kSubsystem,"task cleanup threw: %s",error.what()); }
    catch (...) { LUM_ERROR(kSubsystem,"task cleanup threw an unknown exception"); }
}
}

AutomationManager::~AutomationManager() { cancelAll(); }

std::string_view AutomationManager::disabledReason(std::string_view name) noexcept {
    // Auto Surgery and Ghost Hunt are re-enabled after the live defects found on
    // 2026-12-10 were fixed (tool labels carry the "Surgical " item prefix; the
    // ghost controller now walks into punch reach instead of firing at nothing,
    // does not drop a reachable target on the first 30 s timer, and re-walks to
    // the armed jar instead of quitting on a one-tile position echo).
    // Auto Crime stays held back: only one recorded defeat exists and the villain
    // deck model is not established, so the card policy cannot be verified.
    if(name=="auto-crime") return "Auto Crime is temporarily disabled pending verification.";
    return {};
}

core::Status AutomationManager::enqueue(TaskPtr task, uint32_t maxAttempts) {
    if (!task) {
        return Error(ErrorCode::INVALID_ARGUMENT, "cannot queue a null task");
    }
    const std::string name = task->name() != nullptr ? std::string(task->name()) : std::string();
    if(name.empty()) return Error(ErrorCode::INVALID_ARGUMENT,"an automation task must have a name");
    if(const auto reason=disabledReason(name);!reason.empty())
        return Error(ErrorCode::NOT_IMPLEMENTED,std::string(reason));
    {
        std::lock_guard lock(mutex_);
        if (queue_.size() >= 32) {
            return Error(ErrorCode::PROXY_LIMIT_EXCEEDED, "automation queue is full")
                .with("depth", std::to_string(queue_.size()));
        }
        TaskEntry entry;
        entry.task = std::move(task);
        entry.maxAttempts = std::max<uint32_t>(1, maxAttempts);
        queue_.push_back(std::move(entry));
    }
    // The name is captured before the move: `task` is empty by now, and reading
    // through a moved-from shared_ptr is a null dereference that fires on the
    // first Plant/Collect click of anyone running with debug logging on.
    LUM_DEBUG(kSubsystem, "bot %u queued task '%s'", owner_ != nullptr ? owner_->id() : 0,
              name.c_str());
    return Status::ok();
}

void AutomationManager::cancelAll() {
    std::deque<TaskEntry> pending;
    {
        std::lock_guard lock(mutex_);
        pending.swap(queue_);
        resumeWorld_.clear();
        resumeJoinSent_ = false;
    }
    for (auto& entry : pending) {
        if (entry.task && entry.state == TaskState::Running) {
            stopTask(entry.task,*owner_);
        }
        entry.state = TaskState::Cancelled;
        ++cancelled_;
    }
}

bool AutomationManager::suspendForReconnect(std::string_view currentWorld) {
    TaskPtr suspended;
    {
        std::lock_guard lock(mutex_);
        resumeJoinSent_ = false;
        if (!resumeWorld_.empty()) return true;
        if (queue_.empty()) return false;
        auto& entry = queue_.front();
        if (entry.state != TaskState::Running || !entry.task->resumesAfterDisconnect()) return false;

        resumeWorld_ = entry.task->reconnectWorld();
        if (resumeWorld_.empty()) resumeWorld_ = currentWorld;
        if (resumeWorld_.empty()) return false;
        suspended = entry.task;
        entry.state = TaskState::Pending;
        entry.attempts = 0;
        entry.startedAtMs = 0;
        record(std::string("waiting to reconnect and resume ") + suspended->name() +
               " in " + resumeWorld_);
    }
    stopTask(suspended,*owner_);
    return true;
}

bool AutomationManager::reconnectPending() const {
    std::lock_guard lock(mutex_);
    return !resumeWorld_.empty();
}

bool AutomationManager::hasTaskNamed(std::string_view name) const {
    std::lock_guard lock(mutex_);
    for (const TaskEntry& entry : queue_) {
        if (entry.task && entry.task->name() != nullptr && name == entry.task->name()) {
            return true;
        }
    }
    return false;
}

core::Status AutomationManager::cancelTaskNamed(std::string_view name) {
    return cancelMatchingTask(name, nullptr);
}

bool AutomationManager::hasTask(const TaskPtr& task) const {
    std::lock_guard lock(mutex_);
    return task && std::ranges::any_of(queue_, [&](const TaskEntry& entry) { return entry.task == task; });
}

core::Status AutomationManager::cancelTask(const TaskPtr& task) {
    if (!task) return Error(ErrorCode::NOT_RUNNING, "no automation task to cancel");
    return cancelMatchingTask(task->name(), task.get());
}

core::Status AutomationManager::cancelMatchingTask(std::string_view name, const AutomationTask* task) {
    TaskPtr running;
    std::string taskName;
    {
        std::lock_guard lock(mutex_);
        const auto found = std::find_if(queue_.begin(), queue_.end(), [&](const TaskEntry& entry) {
            if (task) return entry.task.get() == task;
            return entry.task && entry.task->name() != nullptr && name == entry.task->name();
        });
        if (found == queue_.end()) {
            return Error(ErrorCode::NOT_RUNNING, "no automation task named " + std::string(name));
        }
        taskName = found->task->name();
        if (found->state == TaskState::Running) {
            running = found->task;
        }
        if (found == queue_.begin()) {
            resumeWorld_.clear();
            resumeJoinSent_ = false;
        }
        queue_.erase(found);
    }
    if (running && owner_ != nullptr) {
        stopTask(running,*owner_);
    }
    ++cancelled_;
    {
        std::lock_guard lock(mutex_);
        record("cancelled " + taskName);
    }
    return Status::ok();
}


void AutomationManager::tick(uint64_t now) {
    if (owner_ == nullptr) {
        return;
    }

    TaskPtr disabled;
    {
        std::lock_guard lock(mutex_);
        if(!queue_.empty() && !disabledReason(queue_.front().task->name()).empty()) disabled=queue_.front().task;
    }
    if(disabled) { static_cast<void>(cancelTask(disabled)); return; }

    TaskPtr running;
    bool needsStart = false;
    {
        std::lock_guard lock(mutex_);
        if (queue_.empty()) {
            return;
        }
        TaskEntry& entry = queue_.front();
        if (!resumeWorld_.empty()) {
            const auto botState = owner_->state();
            const bool atDestination = botState == BotState::InWorld &&
                                       owner_->world().name() == resumeWorld_;
            if (!atDestination) {
                if (botState != BotState::Connected && botState != BotState::InWorld) return;
                if (!resumeJoinSent_) {
                    const auto joined = owner_->warpForAutomation(resumeWorld_);
                    if (!joined.isOk() && joined.error().code() == ErrorCode::BOT_ACTION_RATE_LIMITED) {
                        return;
                    }
                    if (joined.isOk()) {
                        resumeJoinSent_ = true;
                        return;
                    }
                    record("could not rejoin " + resumeWorld_ + ": " + joined.error().toString());
                } else {
                    record("could not rejoin " + resumeWorld_ + ": world entry did not complete");
                }
                resumeWorld_.clear();
                resumeJoinSent_ = false;
                ++failed_;
                queue_.pop_front();
                return;
            }
            if (owner_->localPlayer() == nullptr || !owner_->inventoryReceived()) return;
            record(std::string("resuming ") + entry.task->name() + " in " + resumeWorld_);
            resumeWorld_.clear();
            resumeJoinSent_ = false;
        }
        if (entry.state == TaskState::Pending) {
            // Claim the entry before releasing the queue lock; cancellation can still remove it.
            needsStart=true;
            entry.state=TaskState::Running;
            entry.startedAtMs=now;
        }
        if (entry.state != TaskState::Running) {
            return; // cancelled or waiting
        }
        running = entry.task;
    }

    if(running && needsStart) {
        core::Status started=Status::ok();
        try { started=running->start(*owner_); }
        catch(const std::exception& error) { started=Error(ErrorCode::BOT_ACTION_FAILED,error.what()); }
        catch(...) { started=Error(ErrorCode::BOT_ACTION_FAILED,"task startup threw an unknown exception"); }
        bool active=false;
        {
            std::lock_guard lock(mutex_);
            const auto found=std::ranges::find_if(queue_,[&](const auto& entry){return entry.task==running;});
            if(found!=queue_.end()) {
                if(!started.isOk()) {
                    record(std::string("could not start ")+running->name()+": "+started.error().toString());
                    ++failed_;
                    if(found==queue_.begin()) {resumeWorld_.clear();resumeJoinSent_=false;}
                    queue_.erase(found);
                } else if(found->state==TaskState::Running) {active=true;++started_;}
            }
        }
        if(!active) {stopTask(running,*owner_);return;}
    }

    if (running) {
        TaskState next = TaskState::Running;
        try {
            next = running->update(*owner_, now);
        } catch (const std::exception& error) {
            LUM_ERROR(kSubsystem, "task '%s' threw: %s", running->name(), error.what());
            next = TaskState::Failed;
        } catch (...) {
            LUM_ERROR(kSubsystem, "task '%s' threw an unknown exception", running->name());
            next = TaskState::Failed;
        }

        TaskPtr finished;
        core::EventPtr terminalEvent;
        {
            std::lock_guard lock(mutex_);
            // The lock was released across update(), and cancelAll() swaps the queue
            // empty in that window, so front() here was a read past the end of an
            // empty deque. Re-find the entry this tick owns rather than trusting
            // front(): a task queued during the window would otherwise be the one
            // marked Completed and popped.
            const auto found =
                std::find_if(queue_.begin(), queue_.end(), [&](const TaskEntry& candidate) {
                    return candidate.task == running;
                });
            if (found == queue_.end() || found->state != TaskState::Running) {
                return;
            }
            TaskEntry& entry = *found;
            switch (next) {
            case TaskState::Running:
                break;
            case TaskState::Waiting:
                break;
            case TaskState::Completed:
                ++completed_;
                ++entry.attempts;
                record(std::string("completed ") + running->name());
                break;
            case TaskState::Failed:
                ++entry.attempts;
                if (entry.attempts < entry.maxAttempts && running->restartable()) {
                    entry.state = TaskState::Pending;
                    record(std::string("retrying ") + running->name() + " (" +
                           std::to_string(entry.attempts) + '/' +
                           std::to_string(entry.maxAttempts) + ')');
                    break;
                }
                ++failed_;
                record(std::string("failed ") + running->name());
                break;
            case TaskState::Cancelled:
                ++cancelled_;
                record(std::string("cancelled ") + running->name());
                break;
            case TaskState::Pending:
                break;
            }

            if (isTerminal(next) || entry.state == TaskState::Pending) {
                if (entry.state != TaskState::Pending) {
                    entry.state = next;
                    entry.completedAtMs = now;
                }
                if (isTerminal(entry.state)) {
                    if (owner_->eventBus() != nullptr) {
                        terminalEvent=std::make_shared<core::TaskEvent>(
                            owner_->id(), running->name(), toString(entry.state));
                    }
                    finished = running;
                    queue_.erase(found);
                }
            }
        }
        // A terminal task gets its stop hook, the same way a cancelled one does.
        // Without this a task that failed mid-walk left the bot walking to a
        // coordinate nobody was going to act on -- FactoryTask and MaladyTask
        // both rely on stop() to call Bot::stopWalk(). Called outside the lock
        // because stop() reaches into the Bot, and a future task that stops by
        // cancelling a sibling would deadlock here.
        if (finished) {
            stopTask(finished,*owner_);
        }
        if(terminalEvent && owner_->eventBus()!=nullptr) owner_->eventBus()->publish(std::move(terminalEvent));
    }
}

std::string AutomationManager::currentTaskName() const {
    std::lock_guard lock(mutex_);
    if (queue_.empty() || !queue_.front().task) {
        return {};
    }
    return queue_.front().task->name();
}

TaskState AutomationManager::currentTaskState() const {
    std::lock_guard lock(mutex_);
    if (queue_.empty()) {
        return TaskState::Completed;
    }
    return queue_.front().state;
}

AutomationStats AutomationManager::stats() const {
    AutomationStats out;
    std::lock_guard lock(mutex_);
    out.queued = queue_.size();
    if (!queue_.empty() && queue_.front().state == TaskState::Running) {
        out.running = 1;
    }
    out.started = started_.load();
    out.completed = completed_.load();
    out.failed = failed_.load();
    out.cancelled = cancelled_.load();
    return out;
}


bool AutomationManager::idle() const {
    std::lock_guard lock(mutex_);
    return queue_.empty();
}

std::vector<std::string> AutomationManager::history() const {
    std::lock_guard lock(mutex_);
    return history_;
}

void AutomationManager::record(std::string line) {
    history_.push_back(line);
    while (history_.size() > kMaxHistory) {
        history_.erase(history_.begin());
    }
}

core::JsonValue AutomationManager::toJson() const {
    std::lock_guard lock(mutex_);
    const AutomationStats snapshot = [&] {
        AutomationStats stats;
        stats.queued = queue_.size();
        stats.started = started_.load();
        stats.completed = completed_.load();
        stats.failed = failed_.load();
        stats.cancelled = cancelled_.load();
        return stats;
    }();

    core::JsonArray pending;
    for (const auto& entry : queue_) {
        core::JsonValue item = core::JsonValue::object();
        item.set("name", std::string(entry.task ? entry.task->name() : "?"));
        item.set("state", std::string(toString(entry.state)));
        item.set("attempts", static_cast<int64_t>(entry.attempts));
        pending.push_back(std::move(item));
    }

    core::JsonArray log;
    for (const auto& line : history_) {
        log.push_back(line);
    }

    core::JsonValue root = core::JsonValue::object();
    root.set("queued", static_cast<int64_t>(snapshot.queued));
    root.set("started", static_cast<int64_t>(snapshot.started));
    root.set("completed", static_cast<int64_t>(snapshot.completed));
    root.set("failed", static_cast<int64_t>(snapshot.failed));
    root.set("cancelled", static_cast<int64_t>(snapshot.cancelled));
    root.set("tasks", core::JsonValue::array(std::move(pending)));
    root.set("history", core::JsonValue::array(std::move(log)));
    return root;
}

} // namespace zephyr::bot
