#include "FullBotSession.hpp"
#include "TokenRecovery.hpp"

#include <algorithm>
#include <chrono>
#include <utility>
#include "Bot/ProxyHealth.hpp"
#include "Bot/Automation/Presets.hpp"

namespace zephyr::android {
namespace {
uint64_t monotonicMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
core::Status stopped() {
    return core::Error(core::ErrorCode::BOT_DISCONNECTED, "Login stopped");
}
core::Status unauthorized() {
    return core::Error(core::ErrorCode::LICENSE_NOT_ACTIVATED, "License unavailable");
}
}

FullBotSession::FullBotSession(uint32_t id, bot::BotConfig config, core::SecureStorage& storage,
                               Authorized authorized, core::EventBus* bus, game::ItemDatabase* items,
                               Authorized automationAllowed)
    : bot_(id, std::move(config), bus, items), storage_(storage), authorized_(std::move(authorized)),
      automationAllowed_(std::move(automationAllowed)) {
    bot_.setSecureStorage(&storage);
}

FullBotSession::~FullBotSession() {
    stop();
    std::lock_guard lock(tokenMutex_);
    std::fill(authenticatedToken_.begin(), authenticatedToken_.end(), '\0');
}

bool FullBotSession::allowed() const noexcept {
    try { return authorized_ && authorized_(); } catch (...) { return false; }
}

bool FullBotSession::updateConfig(bot::BotConfig config) {
    if (running_.load()) return false;
    if (worker_.joinable()) worker_.join();
    bot_.updateConfig(std::move(config));
    return true;
}

bool FullBotSession::start() {
    if (running_.load()) return false;
    if (worker_.joinable()) worker_.join();
    cancel_.store(false);
    warpCommands_.clear();
    { std::lock_guard lock(farmMutex_); pendingFarm_.reset(); }
    farmStatus_.store(0); farmError_.store(0);
    error_.store(0);
    {
        std::lock_guard lock(tokenMutex_);
        std::fill(authenticatedToken_.begin(), authenticatedToken_.end(), '\0');
        authenticatedToken_.clear();
    }
    lastBotState_.store(bot_.state());
    state_.store(State::Connecting);
    running_.store(true);
    try { worker_ = std::thread(&FullBotSession::run, this); }
    catch (...) {
        running_.store(false);
        error_.store(static_cast<int>(core::ErrorCode::UNKNOWN));
        state_.store(State::Failed);
        return false;
    }
    return true;
}

void FullBotSession::stop() {
    cancel_.store(true);
    wake_.notify_all();
    // This only requests cancellation while connect is in flight; Bot performs
    // its full cleanup on the owning worker after start returns.
    {
        std::lock_guard lock(cleanupMutex_);
        if (running_.load()) bot_.connection().stop();
    }
    if (worker_.joinable()) worker_.join();
    warpCommands_.clear();
    { std::lock_guard lock(farmMutex_); pendingFarm_.reset(); }
    farmStatus_.store(0);
    state_.store(State::Stopped);
}

bool FullBotSession::setCollectOptions(int range, bool ignoreGems, bool ignoreEssences, std::vector<uint16_t> blacklist) {
    if (range < 1 || range > bot::BotConfig::kMaxCollectRangeTiles || blacklist.size() > 256 ||
        std::find(blacklist.begin(), blacklist.end(), 0) != blacklist.end()) return false;
    std::lock_guard lock(collectMutex_);
    pendingCollectOptions_ = CollectOptions{range, ignoreGems, ignoreEssences, std::move(blacklist)};
    return true;
}

bool FullBotSession::setAutoCollect(bool enabled) {
    std::lock_guard updateLock(collectUpdateMutex_);
    if (enabled) {
        try {
            if (!automationAllowed_ || !automationAllowed_()) {
                bot_.setCollectionSwitch(&bot::BotConfig::AutoFarmSettings::autoCollect, false);
                return false;
            }
        } catch (...) {
            bot_.setCollectionSwitch(&bot::BotConfig::AutoFarmSettings::autoCollect, false);
            return false;
        }
    }
    bot_.setCollectionSwitch(&bot::BotConfig::AutoFarmSettings::autoCollect, enabled);
    return true;
}

bool FullBotSession::requestFarm(bool start, int seedId) {
    if (state_.load() != State::Online || cancel_.load()) return false;
    if (start && (seedId < 1 || seedId > 65535 || bot_.state() != bot::BotState::InWorld)) return false;
    std::lock_guard lock(farmMutex_);
    if (pendingFarm_ || (start && (farmStatus_.load() == 1 || farmStatus_.load() == 2 || farmStatus_.load() == 3))) return false;
    pendingFarm_ = FarmCommand{start, seedId};
    farmStatus_.store(start ? 1 : 3);
    farmError_.store(0);
    return true;
}

bool FullBotSession::requestWarp(std::string_view world) {
    if (state_.load() != State::Online || cancel_.load()) return false;
    return warpCommands_.submit(world);
}

bot::BotState FullBotSession::botState() const noexcept {
    return state_.load() == State::Failed ? lastBotState_.load() : bot_.state();
}

std::string FullBotSession::authenticatedLtoken() const {
    std::lock_guard lock(tokenMutex_);
    return authenticatedToken_;
}

core::Status FullBotSession::preflight() {
    if (cancel_.load()) return stopped();
    if (!allowed()) return unauthorized();
    // Supplying a preflight overrides Bot's default, so retain its SOCKS check.
    const auto config = bot_.configSnapshot();
    if (config.hasProxy()) {
        bot::ProxyEntry proxy;
        proxy.host = config.proxyHost;
        proxy.port = config.proxyPort;
        proxy.user = config.proxyUser;
        const auto checked = bot::checkProxyFast(proxy, config.proxyPassword);
        if (cancel_.load()) return stopped();
        if (!checked.tcpOk || !checked.udpOk)
            return core::Error(core::ErrorCode::PROXY_UNREACHABLE, "Proxy startup check failed");
    }
    if (cancel_.load()) return stopped();
    return allowed() ? core::Status::ok() : unauthorized();
}

void FullBotSession::run() noexcept {
    try {
        const auto config = bot_.configSnapshot();
        std::string original;
        if (!config.ltokenKey.empty()) {
            const auto stored = storage_.load(config.ltokenKey);
            if (stored.hasValue()) original = stored.value();
        }
        const auto result = bot_.start({}, [this] { return preflight(); });
        std::string token = bot_.connection().authenticatedLtoken();
        // start() can return success after honoring a late Stop, before Bot has
        // persisted the accepted session token. The stopped connection no longer
        // has a reactor, so its session token is stable on this worker.
        if (token.empty() && result.isOk() && cancel_.load() && !config.ltokenKey.empty()) {
            token = bot_.connection().session().token;
            token = packRenewedToken(token, original, config.clientRid, config.clientMac, config.clientWk);
        }
        // Stop can clear the connection immediately after the server rotates a
        // token. Bot stores the refreshed bare token before start() returns;
        // recover it and retain the identity used by the original packed token.
        if (token.empty() && !config.ltokenKey.empty()) {
            const auto refreshed = storage_.load(config.ltokenKey);
            if (refreshed.hasValue() && !refreshed.value().empty() && refreshed.value() != original) {
                token = packRenewedToken(refreshed.value(), original,
                                         config.clientRid, config.clientMac, config.clientWk);
            }
        }
        if (!token.empty()) {
            std::lock_guard lock(tokenMutex_);
            authenticatedToken_ = token;
        }
        std::fill(token.begin(), token.end(), '\0');
        std::fill(original.begin(), original.end(), '\0');
        if (!result.isOk()) {
            lastBotState_.store(bot_.state());
            error_.store(static_cast<int>(result.error().code()));
            state_.store(cancel_.load() ? State::Stopped : State::Failed);
        } else if (!cancel_.load()) {
            state_.store(State::Online);
            while (!cancel_.load()) {
                if (!allowed()) {
                    error_.store(static_cast<int>(core::ErrorCode::LICENSE_NOT_ACTIVATED));
                    state_.store(State::Failed);
                    break;
                }
                std::optional<CollectOptions> options;
                {
                    std::lock_guard lock(collectMutex_);
                    options = std::move(pendingCollectOptions_);
                    pendingCollectOptions_.reset();
                }
                if (options) {
                    std::lock_guard updateLock(collectUpdateMutex_);
                    bot_.setCollectRangeTiles(options->range);
                    auto settings = bot_.autoFarmSettings();
                    settings.ignoreGems = options->ignoreGems;
                    settings.ignoreEssences = options->ignoreEssences;
                    settings.itemBlacklist = std::move(options->blacklist);
                    bot_.setAutoFarmSettings(settings);
                }
                if (bot_.autoFarmSettings().autoCollect) {
                    bool permitted = false;
                    try { permitted = automationAllowed_ && automationAllowed_(); } catch (...) {}
                    if (!permitted) setAutoCollect(false);
                }
                std::optional<FarmCommand> farm;
                { std::lock_guard lock(farmMutex_); farm = std::move(pendingFarm_); pendingFarm_.reset(); }
                if (farm && !cancel_.load()) {
                    auto* automation = bot_.automation();
                    bool permitted = false;
                    try { permitted = automationAllowed_ && automationAllowed_(); } catch (...) {}
                    if (!farm->start) {
                        if (automation && automation->hasTaskNamed("auto-farm"))
                            static_cast<void>(automation->cancelTaskNamed("auto-farm"));
                        farmStatus_.store(0);
                    } else if (!permitted || !automation || bot_.state() != bot::BotState::InWorld || !automation->idle()) {
                        farmError_.store(static_cast<int>(!permitted ? core::ErrorCode::LICENSE_EDITION_MISMATCH : core::ErrorCode::BOT_INVALID_STATE));
                        farmStatus_.store(4);
                    } else {
                        bot::FarmProfile profile;
                        profile.world.clear();
                        profile.plantItem = static_cast<uint16_t>(farm->seedId);
                        profile.targetItem = profile.plantItem;
                        const auto queued = automation->enqueue(std::make_shared<bot::AutoFarmTask>(profile), 1);
                        farmError_.store(queued.isOk() ? 0 : static_cast<int>(queued.error().code()));
                        farmStatus_.store(queued.isOk() ? 2 : 4);
                    }
                }
                if (farmStatus_.load() == 2) {
                    bool permitted = false;
                    try { permitted = automationAllowed_ && automationAllowed_(); } catch (...) {}
                    auto* automation = bot_.automation();
                    if (!permitted && automation && automation->hasTaskNamed("auto-farm")) {
                        static_cast<void>(automation->cancelTaskNamed("auto-farm"));
                        farmError_.store(static_cast<int>(core::ErrorCode::LICENSE_EDITION_MISMATCH));
                        farmStatus_.store(4);
                    } else if (!automation || !automation->hasTaskNamed("auto-farm")) {
                        farmStatus_.store(4);
                    }
                }
                if (auto world = warpCommands_.take()) {
                    if (cancel_.load() || !allowed()) break;
                    const auto result = bot_.warp(*world, false);
                    warpCommands_.complete(result.isOk() ? 0 : static_cast<int>(result.error().code()));
                }
                bot_.tick(monotonicMs());
                if (!bot::isOnline(bot_.state())) {
                    lastBotState_.store(bot_.state());
                    error_.store(static_cast<int>(core::ErrorCode::BOT_DISCONNECTED));
                    state_.store(State::Failed);
                    break;
                }
                std::unique_lock lock(waitMutex_);
                wake_.wait_for(lock, std::chrono::milliseconds(50), [this] { return cancel_.load(); });
            }
        }
        if (cancel_.load() || state_.load() == State::Failed) {
            const auto previous = bot_.state();
            std::lock_guard lock(cleanupMutex_);
            static_cast<void>(bot_.stop());
            if (cancel_.load()) state_.store(State::Stopped);
            else {
                // stop() clears the live socket but also changes Banned to
                // Disconnected; preserve the refusal state and its hold.
                if (previous == bot::BotState::Banned || previous == bot::BotState::Error) {
                    lastBotState_.store(previous);
                    bot_.setState(previous);
                } else {
                    lastBotState_.store(bot::BotState::Disconnected);
                }
            }
        }
    } catch (...) {
        error_.store(static_cast<int>(core::ErrorCode::UNKNOWN));
        state_.store(cancel_.load() ? State::Stopped : State::Failed);
        try { std::lock_guard lock(cleanupMutex_); static_cast<void>(bot_.stop()); } catch (...) {}
    }
    running_.store(false);
}
} // namespace zephyr::android
