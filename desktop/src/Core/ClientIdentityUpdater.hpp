#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "Core/Config.hpp"
#include "Core/Error.hpp"

namespace zephyr::core {

// Process-local service. Call refresh on an existing task/login worker, never
// the render thread; restore verifies the cached envelope without networking.
class ClientIdentityUpdater {
public:
    using Fetch = std::function<Result<std::string>()>;
    ClientIdentityUpdater(Config& config, std::string configPath, std::string url,
                          Fetch fetch = {}, std::string publicKey = {});
    ClientIdentityUpdater(const ClientIdentityUpdater&) = delete;
    ClientIdentityUpdater& operator=(const ClientIdentityUpdater&) = delete;

    Status restore();
    Status refresh(bool force = false);

private:
    Result<std::string> fetchRemote() const;
    Status accept(std::string_view envelope, bool persist);
    void finish(const Status& result, bool network);

    using Clock = std::chrono::steady_clock;
    Config& config_;
    const std::string configPath_;
    const std::string url_;
    const Fetch fetch_;
    const std::string publicKey_;
    std::mutex mutex_;
    std::condition_variable ready_;
    bool inFlight_ = false;
    std::thread::id owner_;
    uint64_t generation_ = 0;
    uint64_t refreshGeneration_ = 0;
    Clock::time_point refreshCompleted_{};
    Clock::time_point nextRefresh_{};
    Clock::time_point nextForcedRefresh_{};
    Status lastResult_;
    Status lastRefreshResult_;
};

} // namespace zephyr::core
