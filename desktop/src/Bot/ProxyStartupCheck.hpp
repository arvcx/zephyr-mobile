#pragma once
#include "Bot/ProxyHealth.hpp"
#include "Network/Socks5.hpp"
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

namespace zephyr::bot {
// Process-local only: persisted health must never authorize a new process login.
class ProxyStartupCheck {
public:
    using Probe = std::function<ProxyCheckOutcome(const net::Socks5Options&)>;
    explicit ProxyStartupCheck(Probe probe = {});
    ProxyCheckOutcome check(const net::Socks5Options& options, bool* reused = nullptr);
    void record(const net::Socks5Options& options, const ProxyCheckOutcome& result);
private:
    struct Entry {
        bool running = false;
        size_t credentials = 0;
        uint64_t revision = 0;
        std::chrono::steady_clock::time_point expires{};
        ProxyCheckOutcome result;
        std::condition_variable ready;
    };
    Probe probe_;
    std::mutex mutex_;
    std::map<std::string, std::shared_ptr<Entry>> entries_;
};
}
