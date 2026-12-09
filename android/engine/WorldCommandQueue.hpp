#pragma once
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace zephyr::android {
// Single pending user request; the Bot worker owns execution.
class WorldCommandQueue {
public:
    bool submit(std::string_view world) {
        if (world.empty() || world.size() > 32) return false;
        for (unsigned char c : world) if (c < 0x20 || c > 0x7e) return false;
        std::lock_guard lock(mutex_);
        if (pending_ || result_ == 1) return false;
        pending_ = std::string(world);
        result_ = 1;
        return true;
    }
    std::optional<std::string> take() {
        std::lock_guard lock(mutex_);
        auto command = std::move(pending_);
        pending_.reset();
        return command;
    }
    void complete(int error) { std::lock_guard lock(mutex_); result_ = error ? 100 + error : 2; }
    void clear() { std::lock_guard lock(mutex_); pending_.reset(); result_ = 0; }
    int result() const { std::lock_guard lock(mutex_); return result_; }
private:
    mutable std::mutex mutex_;
    std::optional<std::string> pending_;
    int result_ = 0;
};
}
