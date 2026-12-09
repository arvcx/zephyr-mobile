#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "Bot/Bot.hpp"
#include "Core/Storage.hpp"
#include "WorldCommandQueue.hpp"

namespace zephyr::android {

// The control methods and destructor must be called on the same non-UI thread.
// Storage, event bus and item database, if supplied, must outlive this object.
// Keep this object across attempts: Bot owns the refusal/cooldown state.
class FullBotSession final {
public:
    enum class State : int { Idle, Connecting, Online, Failed, Stopped };
    using Authorized = std::function<bool()>; // non-blocking, thread-safe and fail-closed

    FullBotSession(uint32_t id, bot::BotConfig config, core::SecureStorage& storage,
                   Authorized authorized, core::EventBus* bus = nullptr,
                   game::ItemDatabase* items = nullptr, Authorized automationAllowed = {});
    ~FullBotSession();
    FullBotSession(const FullBotSession&) = delete;
    FullBotSession& operator=(const FullBotSession&) = delete;

    // Returns false if an attempt is still running. No automatic retries.
    bool start();
    // Call only when stopped and the user changed credentials or settings.
    bool updateConfig(bot::BotConfig config);
    // Cancels an in-flight attempt and joins its worker; may block on network I/O.
    void stop();
    [[nodiscard]] State state() const noexcept { return state_.load(); }
    [[nodiscard]] int error() const noexcept { return error_.load(); }
    bool requestWarp(std::string_view world);
    bool requestFarm(bool start, int seedId);
    [[nodiscard]] int farmStatus() const noexcept { return farmStatus_.load(); }
    [[nodiscard]] int farmError() const noexcept { return farmError_.load(); }
    bool setAutoCollect(bool enabled);
    bool setCollectOptions(int range, bool ignoreGems, bool ignoreEssences, std::vector<uint16_t> blacklist);
    bool autoCollectActive() const { return bot_.hasBackgroundCollector(); }
    bool autoCollectEnabled() const { return bot_.autoFarmSettings().autoCollect; }
    [[nodiscard]] int warpResult() const { return warpCommands_.result(); }
    [[nodiscard]] bot::BotState botState() const noexcept;
    [[nodiscard]] std::string authenticatedLtoken() const;

private:
    bool allowed() const noexcept;
    void run() noexcept;
    core::Status preflight();

    bot::Bot bot_;
    WorldCommandQueue warpCommands_;
    struct FarmCommand { bool start; int seedId; };
    std::mutex farmMutex_;
    std::optional<FarmCommand> pendingFarm_;
    std::atomic<int> farmStatus_{0};
    std::atomic<int> farmError_{0};
    struct CollectOptions { int range; bool ignoreGems; bool ignoreEssences; std::vector<uint16_t> blacklist; };
    std::mutex collectMutex_;
    std::mutex collectUpdateMutex_;
    std::optional<CollectOptions> pendingCollectOptions_;
    core::SecureStorage& storage_;
    Authorized authorized_;
    Authorized automationAllowed_;
    std::thread worker_;
    std::atomic<bool> cancel_{false};
    std::atomic<bool> running_{false};
    std::atomic<State> state_{State::Idle};
    std::atomic<bot::BotState> lastBotState_{bot::BotState::Created};
    std::atomic<int> error_{0};
    mutable std::mutex tokenMutex_;
    std::string authenticatedToken_;
    std::mutex cleanupMutex_;
    std::mutex waitMutex_;
    std::condition_variable wake_;
};
} // namespace zephyr::android
