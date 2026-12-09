#include "Core/TaskManager.hpp"

#include <algorithm>
#include <chrono>

#include "Core/Logger.hpp"

namespace zephyr::core {

namespace {
constexpr const char* kSubsystem = "core.tasks";

uint64_t nowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

} // namespace

TaskManager::TaskManager(size_t workerCount) {
    if (workerCount == 0) {
        const unsigned hardware = std::thread::hardware_concurrency();
        workerCount = std::max<size_t>(1, std::min<size_t>(4, hardware > 0 ? hardware / 2u : 2u));
    }
    workerCount_ = workerCount;
}

TaskManager::~TaskManager() {
    shutdown();
}

void TaskManager::start() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) {
        return;
    }
    stopping_ = false;
    threads_.clear();
    threads_.reserve(workerCount_);
    for (size_t i = 0; i < workerCount_; ++i) {
        threads_.emplace_back([this] { workerLoop(); });
    }
    LUM_DEBUG(kSubsystem, "task manager started with %zu worker(s)", threads_.size());
}

void TaskManager::shutdown() {
    if (!running_.exchange(false)) {
        return;
    }
    stopping_ = true;
    signal_.notify_all();
    for (auto& thread : threads_) {
        if (thread.joinable()) {
            thread.join();
        }
    }
    threads_.clear();

    // Anything still queued is dropped: the application is shutting down.
    std::lock_guard lock(mutex_);
    high_.clear();
    normal_.clear();
    scheduled_.clear();
    LUM_DEBUG(kSubsystem, "task manager stopped after %llu task(s)",
              static_cast<unsigned long long>(completed_.load()));
}

Status TaskManager::submit(Task task, TaskPriority priority) {
    if (!task) {
        return Error(ErrorCode::INVALID_ARGUMENT, "empty task");
    }
    {
        std::lock_guard lock(mutex_);
        if (!running_.load() || stopping_.load()) {
            return Error(ErrorCode::NOT_RUNNING, "task manager is not running");
        }
        if (high_.size() + normal_.size() >= maxQueue_) {
            return Error(ErrorCode::TASK_QUEUE_FULL, "task queue is saturated")
                .with("limit", std::to_string(maxQueue_));
        }
        if (priority == TaskPriority::High) {
            high_.push_back(std::move(task));
        } else {
            normal_.push_back(std::move(task));
        }
        ++active_;
    }
    signal_.notify_one();
    return Status::ok();
}

Status TaskManager::schedule(Task task, std::string_view name, uint64_t intervalMs) {
    if (!task) {
        return Error(ErrorCode::INVALID_ARGUMENT, "empty task");
    }
    if (intervalMs == 0) {
        return Error(ErrorCode::INVALID_ARGUMENT, "schedule interval must be greater than zero");
    }
    {
        std::lock_guard lock(mutex_);
        const std::string key(name);
        auto it = std::find_if(scheduled_.begin(), scheduled_.end(),
                               [&key](const ScheduledTask& entry) { return entry.name == key; });
        if (it != scheduled_.end()) {
            it->task = std::move(task);
            it->intervalMs = intervalMs;
            it->nextRun = nowMs() + intervalMs;
        } else {
            scheduled_.push_back(ScheduledTask{key, std::move(task), intervalMs, nowMs() + intervalMs});
        }
    }
    signal_.notify_all();
    return Status::ok();
}

void TaskManager::unschedule(std::string_view name) {
    std::lock_guard lock(mutex_);
    const std::string key(name);
    scheduled_.erase(std::remove_if(scheduled_.begin(), scheduled_.end(),
                                    [&key](const ScheduledTask& entry) { return entry.name == key; }),
                     scheduled_.end());
}

size_t TaskManager::pending() const {
    std::lock_guard lock(mutex_);
    return high_.size() + normal_.size() + scheduled_.size();
}

void TaskManager::workerLoop() {
    for (;;) {
        Task task;
        std::vector<ScheduledTask> due;
        {
            std::unique_lock lock(mutex_);
            const uint64_t now = nowMs();
            for (auto it = scheduled_.begin(); it != scheduled_.end();) {
                if (it->nextRun <= now) {
                    due.push_back(*it);
                    it->nextRun = now + it->intervalMs;
                    ++it;
                } else {
                    ++it;
                }
            }
            signal_.wait_for(lock, std::chrono::milliseconds(50), [this] {
                return stopping_ || !high_.empty() || !normal_.empty();
            });
            if (stopping_ && high_.empty() && normal_.empty()) {
                return;
            }
            if (!high_.empty()) {
                task = std::move(high_.front());
                high_.pop_front();
            } else if (!normal_.empty()) {
                task = std::move(normal_.front());
                normal_.pop_front();
            }
        }

        for (auto& entry : due) {
            try {
                entry.task();
            } catch (const std::exception& error) {
                LUM_ERROR(kSubsystem, "scheduled task '%s' threw: %s", entry.name.c_str(), error.what());
            } catch (...) {
                LUM_ERROR(kSubsystem, "scheduled task '%s' threw an unknown exception", entry.name.c_str());
            }
        }

        if (task) {
            try {
                task();
            } catch (const std::exception& error) {
                LUM_ERROR(kSubsystem, "task threw: %s", error.what());
            } catch (...) {
                LUM_ERROR(kSubsystem, "task threw an unknown exception");
            }
            completed_.fetch_add(1);
            std::lock_guard lock(mutex_);
            if (active_ > 0) {
                --active_;
            }
        }
    }
}

void TaskManager::drain() {
    for (;;) {
        size_t outstanding = 0;
        {
            std::lock_guard lock(mutex_);
            outstanding = high_.size() + normal_.size() + active_;
        }
        if (outstanding == 0) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

} // namespace zephyr::core
