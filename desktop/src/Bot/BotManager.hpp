#pragma once

// Bot manager: owns every bot instance and the shared services they need.
//
// The manager is the only entry point the UI (and Lua) uses to create, start and
// inspect bots, which keeps the UI free of engine details.

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "Bot/Bot.hpp"
#include "Bot/BotSettingsPreset.hpp"
#include "Bot/FleetState.hpp"
#include "Bot/ProxyPool.hpp"
#include "Bot/ProxyStartupCheck.hpp"
#include "Core/Config.hpp"
#include "Core/Error.hpp"
#include "Core/EventBus.hpp"
#include "Core/Features.hpp"
#include "Core/License.hpp"
#include "Core/Storage.hpp"
#include "Core/TaskManager.hpp"
#include "Game/Items/ItemDatabase.hpp"

namespace zephyr::bot {

struct ManagerStats {
    size_t total = 0;
    size_t online = 0;
    size_t inWorld = 0;
    size_t runningTasks = 0;
    /// Bytes every bot has sent to the game servers since launch, summed across
    /// the fleet. This is the "out traffic to Growtopia" number the dashboard
    /// shows; it is the ENet wire bytes, not the web-login bytes.
    uint64_t bytesSentTotal = 0;
    uint64_t ticks = 0;
    /// Login attempts the fleet made in the last hour, summed. The server counts
    /// logins per account, so a fleet behind one address that keeps retrying is
    /// the pattern that gets accounts taken; the Bots toolbar shows this figure
    /// so the budget is visible before another Start is pressed.
    uint32_t loginsLastHour = 0;
};

class BotManager {
public:
    BotManager(core::EventBus* bus, core::Config* config, const game::ItemDatabase* items,
               ProxyStartupCheck::Probe proxyProbe = {});
    ~BotManager();

    BotManager(const BotManager&) = delete;
    BotManager& operator=(const BotManager&) = delete;

    /// Creates a bot instance. Duplicate names are rejected.
    core::Result<uint32_t> create(const BotConfig& config);

    /// Creates a bot that logs in with a pre-obtained ltoken instead of a
    /// password: the token is stored in SecureStorage under the bot's own key and
    /// the config is pointed at it. This is the path a browser sign-in and a Lua
    /// `addBot` with a token both take, so the token never touches a config file
    /// and the two entry points cannot drift apart.
    ///
    /// `username` names the bot (Grow ID); an empty one is refused, because the
    /// stored token's key is derived from it and an anonymous token could not be
    /// re-found on restart.
    core::Result<uint32_t> createFromToken(std::string username, const std::string& ltoken,
                                           BotConfig config = {});
    core::Status remove(uint32_t botId);
    core::Status removeAll();

    /// The shared fleet registry, so the UI (and any caller) can read the fleet
    /// snapshot, toggle automation modules, and inspect claims.
    [[nodiscard]] const FleetHandle& fleet() const noexcept { return fleet_; }

    [[nodiscard]] Bot* find(uint32_t botId) const;
    [[nodiscard]] Bot* find(std::string_view name) const;
    [[nodiscard]] std::string botName(uint32_t botId) const;
    /// Default name for a token bot created without one: "token_bot", then
    /// "token_bot2", ... skipping names already taken (see BotManager.cpp).
    [[nodiscard]] std::string uniqueTokenBotName() const;
    [[nodiscard]] std::vector<Bot*> all() const;
    [[nodiscard]] size_t count() const;

    core::Status start(uint32_t botId);
    /// Share a completed manual diagnostic with the process-local login gate.
    void recordProxyCheck(const net::Socks5Options& options, const ProxyCheckOutcome& result);
    core::Status stop(uint32_t botId);
    core::Status stopAll();
    core::Status startAll();
    /// Refuses a fleet start that would put more than one account on this
    /// machine's own address at once. `startAll` and the UI's Start all both ask
    /// it, so the rule cannot drift between them, and the toolbar uses the same
    /// answer to disable the button and say why.
    ///
    /// `includePaused` is which fleet start is asking. `BotManager::startAll`
    /// skips a `start_paused` bot (that is what the flag means at launch), while
    /// the UI's Start all starts every bot including it -- so the count has to be
    /// the set that will actually log in, or a fleet of paused bots passes the
    /// guard and then logs in from one address.
    [[nodiscard]] core::Status preflightStartAll(bool includePaused = false) const;
    core::Status reconnect(uint32_t botId, bool automatic = false);

    /// Sets or clears the SOCKS5 proxy of an existing bot, live.
    ///
    /// An empty `host` is an explicit "go direct". That is a choice the user
    /// made, not a fallback: it is honoured, but no *failure* path ever reaches
    /// it (F-24), so a dead proxy still fails closed rather than quietly
    /// connecting from the real address.
    ///
    /// A bot that is online is reconnected. Which address a session leaves from
    /// is fixed when its ENet socket is created, so applying the settings without
    /// re-establishing would leave the bot talking through the old proxy while
    /// the UI reported the new one. A bot that is not online is only updated and
    /// picks the change up the next time it starts — this never *starts* a bot,
    /// because a button that says "apply" must not spend a login.
    ///
    /// `portText` is parsed and range-checked here rather than in the caller: the
    /// value becomes a `uint16_t`, and a caller that truncated "70000" itself
    /// would send the bot to port 4464 with nothing reporting it.
    ///
    /// The password goes to SecureStorage under the same key `save()` derives, so
    /// it survives a restart and never enters `bots.json`.
    core::Status setProxy(uint32_t botId, std::string host, std::string portText, std::string user,
                          std::string password);

    /// Warps one bot to another world. Thin on purpose: the checks that matter
    /// (online, not already there, paced) all live in Bot::warp, so the UI, the
    /// command and a Lua script all get the same refusal for the same reason.
    core::Status warp(uint32_t botId, std::string_view worldName, bool remember = true);

    /// Warps every bot to the same world, in id order.
    ///
    /// Sequentially and paced per bot, which is the point: warping a fleet on
    /// one tick is a burst of world loads from one account, and the login gate
    /// exists because that traffic pattern is what gets an account locked. Each
    /// bot is asked through Bot::warp, so one bot refusing (already there, or
    /// paced) does not stop the others — the result reports the first failure
    /// and the run continues.
    core::Status warpAll(std::string_view worldName);

    /// Starts the tick thread. Safe to call once.
    // -- proxy pool (PRD2 F-23) ---------------------------------------------
    /// The pool bots draw from. Owned here rather than globally because it holds
    /// SecureStorage credentials and the assignments, both of which are per
    /// installation.
    [[nodiscard]] ProxyPool& proxyPool() { return proxyPool_; }
    [[nodiscard]] const ProxyPool& proxyPool() const { return proxyPool_; }
    /// Loads the pool from config (`proxy.pool`) and SecureStorage. Safe to call
    /// more than once; a pool file that does not exist is not an error.
    void removeProxy(const std::string& host, uint16_t port, const std::string& user);
    core::Status loadProxyPool();
    /// Saves the pool to `proxy.pool`. Addresses only: passwords stay in
    /// SecureStorage.
    core::Status saveProxyPool() const;

    void startTicking();
    void stopTicking();
    void tickOnce();
    [[nodiscard]] std::optional<uint32_t> reconnectSecondsRemaining(uint32_t botId) const;

    [[nodiscard]] std::vector<BotSnapshot> snapshots() const;
    [[nodiscard]] ManagerStats stats() const;

    void setFeatures(const core::FeatureFlags* features) { features_ = features; }
    /// The license decides how many bots this install may run. Set once at
    /// startup, after the stored license has been verified; null means the app
    /// has no license at all, in which case only the config cap applies.
    void setLicense(const core::LicenseManager* license) { license_ = license; }
    void setSecureStorage(core::SecureStorage* storage);
    void setTaskManager(core::TaskManager* tasks) { tasks_ = tasks; }
    void setIdentityRefresh(std::function<void(bool)> refresh) { identityRefresh_=std::move(refresh); }

    /// Persists bot definitions to the storage tree.
    core::Status save() const;
    core::Status load();
    core::Status applySettingsPreset(const BotSettingsPreset& preset,
                                     const std::vector<uint32_t>& targets);
    /// Changes only Auto Collect on every saved/live bot. Persistence succeeds
    /// before the live settings are changed.
    enum class SharedSwitch { AutoCollect, IgnoreGems, IgnoreEssences, AutoReconnect };
    core::Status setSwitchForAll(SharedSwitch setting, bool enabled);
    core::Status setAutoCollectForAll(bool enabled) {
        return setSwitchForAll(SharedSwitch::AutoCollect, enabled);
    }

private:
    friend struct BotManagerTestAccess;
    core::Status checkProxyForLogin(const BotPtr& bot);
    /// Decrypts each token bot's stored credential once, so the duplicate-token
    /// check in create() does not pay that cost once per import line. The caller
    /// holds `mutex_`.
    void ensureTokenIdentities();

    core::Result<uint32_t> create(const BotConfig& config, std::string_view ltoken);
    void attach(Bot& bot);
    core::Result<BotPtr> prepareProxy(uint32_t botId, bool reconnecting = false);
    void tickReconnect(const BotPtr& bot, uint64_t now);
    void finishAutoReconnect(const BotPtr& bot);

    core::EventBus* bus_ = nullptr;
    core::Config* config_ = nullptr;
    const game::ItemDatabase* items_ = nullptr;
    const core::FeatureFlags* features_ = nullptr;
    const core::LicenseManager* license_ = nullptr;
    core::SecureStorage* secureStorage_ = nullptr;
    core::TaskManager* tasks_ = nullptr;

    struct ReconnectAttempt {
        uint64_t delayUntilMs = 0;
        uint64_t dueMs = 0;
        bool submitted = false;
    };
    mutable std::mutex reconnectMutex_;
    std::unordered_map<uint32_t, ReconnectAttempt> reconnectAttempts_;

    ProxyPool proxyPool_;
    ProxyStartupCheck startupChecks_;
    std::function<void(bool)> identityRefresh_;

    /// The shared fleet registry every bot is handed, so they can see each other.
    /// One instance for the whole manager, created eagerly.
    FleetHandle fleet_ = std::make_shared<FleetState>();

    mutable std::mutex mutex_;
    mutable std::mutex saveMutex_;
    std::vector<BotPtr> bots_;
    /// Bot id -> the identity of the token it was created with (`tokenIdentity`,
    /// so a bare ltoken and a full record for one account share a key). Erased by
    /// id rather than by identity, so a refreshed ltoken cannot leave an entry
    /// behind that rejects a re-import of the old one. Filled lazily by
    /// ensureTokenIdentities() and on every create() that carries a token.
    std::unordered_map<uint32_t, std::string> tokenIdentityByBot_;
    bool tokenIdentitiesLoaded_ = false;
    std::atomic<uint32_t> nextId_{1};
    std::thread ticker_;
    std::atomic<bool> ticking_{false};
    std::atomic<uint64_t> ticks_{0};
    std::atomic<bool> stopTicking_{false};
};

} // namespace zephyr::bot
