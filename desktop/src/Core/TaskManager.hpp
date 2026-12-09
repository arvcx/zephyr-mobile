#pragma once

// Small cooperative task pool.
//
// Long running engine work (world parsing, packet decoding, script execution,
// HTTP calls) is dispatched here so the UI thread only ever submits and drains.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Core/Error.hpp"

namespace zephyr::core {

enum class TaskPriority : uint8_t {
    Low = 0,
    Normal = 1,
    High = 2,
};

class TaskManager {
public:
    using Task = std::function<void()>;

    explicit TaskManager(size_t workerCount = 0);
    ~TaskManager();

    TaskManager(const TaskManager&) = delete;
    TaskManager& operator=(const TaskManager&) = delete;

    /// Starts the worker threads. Called once during application startup.
    void start();
    /// Stops accepting work, drains the queue and joins the workers.
    void shutdown();

    /// Submits work. Returns TASK_QUEUE_FULL when the queue is saturated.
    Status submit(Task task, TaskPriority priority = TaskPriority::Normal);

    /// Runs on the next worker iteration. Used to schedule recurring work.
    Status schedule(Task task, std::string_view name, uint64_t intervalMs);
    void unschedule(std::string_view name);

    [[nodiscard]] size_t pending() const;
    [[nodiscard]] size_t threadCount() const noexcept { return threads_.size(); }
    [[nodiscard]] bool running() const noexcept { return running_.load(); }
    [[nodiscard]] uint64_t completed() const noexcept { return completed_.load(); }

    /// Blocks until every queued task finished. Used by tests and shutdown.
    void drain();

private:
    void workerLoop();

    struct ScheduledTask {
        std::string name;
        Task task;
        uint64_t intervalMs = 0;
        uint64_t nextRun = 0;
    };

    mutable std::mutex mutex_;
    std::condition_variable signal_;
    std::deque<Task> normal_;
    std::deque<Task> high_;
    std::vector<ScheduledTask> scheduled_;
    std::vector<std::thread> threads_;
    size_t workerCount_ = 0;
    size_t active_ = 0;
    size_t maxQueue_ = 8192;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};
    std::atomic<uint64_t> completed_{0};
};

} // namespace zephyr::core
