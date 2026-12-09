#pragma once

// Single threaded poll based event loop.
//
// One Reactor is created per networking thread (each bot's session, and the
// login/dashboard HTTP work). Handlers must never block: the UI thread runs its
// own, separate pump.
//
//   reactor.watch(socket, onReadable, onWritable);
//   reactor.addTimer(50, 0, tick);
//   reactor.run();               // blocks until stop()
//
// Typical handler shape:
//
//   void onReadable(Socket& socket) {
//       std::array<uint8_t, 4096> buffer{};
//       auto read = socket.receive(buffer);
//       if (read.hasError()) { reactor.cancelAll(); return; }
//       if (read.value() == 0) { close(); return; }
//       forward(buffer.data(), read.value());
//   }

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Network/Socket.hpp"

namespace zephyr::net {

class Reactor {
public:
    using IoCallback = std::function<void(Socket&)>;
    using TimerCallback = std::function<void()>;
    using WatchId = uint64_t;
    using TimerId = uint64_t;

    Reactor();
    ~Reactor();

    Reactor(const Reactor&) = delete;
    Reactor& operator=(const Reactor&) = delete;

    /// Registers interest in a socket. Either callback may be null.
    WatchId watch(Socket* socket, IoCallback onReadable, IoCallback onWritable = nullptr);
    void update(WatchId id, IoCallback onReadable, IoCallback onWritable);
    void cancel(WatchId id);
    void cancelAll();

    /// Fires once after `delayMs`; with `intervalMs > 0` it repeats.
    TimerId addTimer(uint32_t delayMs, uint32_t intervalMs, TimerCallback callback);
    void cancelTimer(TimerId id);
    void cancelTimersWithPrefix(std::string_view prefix);

    /// Registers a periodic task addressed by name (cancelTimersWithPrefix).
    TimerId addNamedTimer(std::string_view name, uint32_t delayMs, uint32_t intervalMs,
                          TimerCallback callback);

    /// Runs until stop() is called. Executes on the calling thread.
    void run();

    /// Runs a single iteration. Returns false when the reactor should stop.
    bool poll(uint32_t timeoutMs = 50);

    void stop();
    /// Clears the stop flag so the same Reactor can be run() again afterwards.
    void reset() noexcept { stopping_.store(false); }
    [[nodiscard]] bool stopping() const noexcept { return stopping_.load(); }
    [[nodiscard]] bool running() const noexcept { return running_.load(); }
    [[nodiscard]] std::thread::id threadId() const noexcept { return threadId_; }
    /// Iterations executed, exposed for diagnostics and tests.
    [[nodiscard]] uint64_t iterations() const noexcept { return iterations_.load(); }
    [[nodiscard]] size_t watchCount() const;
    [[nodiscard]] size_t timerCount() const;

    /// Wakes a blocked run() loop, e.g. after cancel() from another thread.
    void wake();

private:
    struct Watch {
        WatchId id = 0;
        Socket* socket = nullptr;
        IoCallback onReadable;
        IoCallback onWritable;
        bool cancelled = false;
    };

    struct Timer {
        TimerId id = 0;
        std::string name;
        uint32_t intervalMs = 0;
        std::chrono::steady_clock::time_point nextRun;
        TimerCallback callback;
        bool cancelled = false;
    };

    void fireTimers();
    bool wakePipeReadPending();
    void drainWake();

    mutable std::mutex mutex_;
    std::vector<Watch> watches_;
    std::vector<Timer> timers_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> running_{false};
    /// Generation handshake between run() and stop(): a stop() issued while the
    /// loop thread is still starting up must not be cleared by run().
    std::atomic<uint64_t> startGeneration_{0};
    std::atomic<uint64_t> stopGeneration_{0};
    std::atomic<uint64_t> iterations_{0};
    WatchId nextWatchId_ = 1;
    TimerId nextTimerId_ = 1;
    std::thread::id threadId_{};

    void* wakeEvent_ = nullptr;   // HANDLE
};

} // namespace zephyr::net
