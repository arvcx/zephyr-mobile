#include "Bot/BotManager.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <random>

#include "Bot/ActionPacer.hpp"
#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Automation/CollectModule.hpp"
#include "Bot/Automation/SpreadModule.hpp"
#include "Bot/BotEvents.hpp"
#include "Bot/ProviderToken.hpp"
#include "Core/Json.hpp"
#include "Core/Logger.hpp"
#include "Core/SecurityIntegrity.hpp"
#include "Core/Storage.hpp"

namespace zephyr::bot {

namespace {

constexpr const char* kSubsystem = "bot.manager";
// Direct connections always ignore hosts-file overrides. This is hardcoded ON
// (2026-12-12, owner's request): most users do not know what the setting does,
// and a hosts entry left over from a proxy tool silently hijacks every direct
// login to the wrong address — which reads as "can't enter world". Proxy pool
// and per-bot SOCKS5 still take precedence (see prepareProxy); this only
// applies when a bot would otherwise connect direct.

bool isUnexpectedDisconnect(DisconnectReason reason) {
    return reason == DisconnectReason::NetworkError || reason == DisconnectReason::ServerClosed ||
           reason == DisconnectReason::SessionExpired;
}

uint64_t nowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

} // namespace

BotManager::BotManager(core::EventBus* bus, core::Config* config, const game::ItemDatabase* items,
                       ProxyStartupCheck::Probe proxyProbe)
    : bus_(bus), config_(config), items_(items), startupChecks_(std::move(proxyProbe)) {}

BotManager::~BotManager() {
    stopTicking();
    removeAll();
}

void BotManager::setSecureStorage(core::SecureStorage* storage) { secureStorage_ = storage; }

void BotManager::attach(Bot& bot) {
    bot.connection().setIdentityRefresh(identityRefresh_);
    bot.setEventBus(bus_);
    bot.setSecureStorage(secureStorage_);
    bot.setFeatures(features_);
    // Every bot sees the same fleet registry, and gets the native fleet-aware
    // automation modules. They are inert until the config enables them for this
    // bot, so attaching them all is free.
    bot.setFleet(fleet_);
    bot.addFleetModule(std::make_unique<CollectModule>());
    bot.addFleetModule(std::make_unique<SpreadModule>());
}

core::Result<uint32_t> BotManager::create(const BotConfig& config) {
    return create(config, {});
}

void BotManager::ensureTokenIdentities() {
    // Caller holds mutex_. A stored token's identity is only readable after
    // decrypting it, so this pass is paid once, lazily: doing it in load() would
    // charge every launch for a check only an import needs, and doing it per
    // create() would decrypt the whole fleet once per line of a paste.
    if (tokenIdentitiesLoaded_ || secureStorage_ == nullptr) return;
    tokenIdentitiesLoaded_ = true;
    for (const auto& bot : bots_) {
        const BotConfig config = bot->configSnapshot();
        if (config.ltokenKey.empty()) continue;
        const Result<std::string> stored = secureStorage_->load(config.ltokenKey);
        if (stored.hasError()) continue;
        tokenIdentityByBot_[bot->id()] = tokenIdentity(stored.value());
    }
}

core::Result<uint32_t> BotManager::create(const BotConfig& config, std::string_view ltoken) {
    // Functional gate, independent of the UI: a process that failed the
    // integrity check cannot create bots, whether or not the license gate was
    // patched to hide itself. Same fact, enforced where the work happens.
    if (core::SecurityIntegrity::tampered()) {
        return Error(ErrorCode::PERMISSION_DENIED, "this build failed its integrity check")
            .with("reason", core::SecurityIntegrity::reason());
    }
    if (features_ != nullptr && !features_->has(core::Feature::SingleBot)) {
        return Error(ErrorCode::PERMISSION_DENIED, "this edition does not include bots")
            .with("feature", "single_bot");
    }

    // Two independent caps, and the stricter one wins. bots.max_bots is the
    // user's own guard rail; the license cap is what they paid for, and it must
    // not be raised by editing the config file. A license with max_bots 0 means
    // unlimited, which is what a payload from before the field existed means.
    const int64_t configCap = config_ != nullptr ? config_->getInt("bots.max_bots", 16) : 16;
    const int64_t licenseCap =
        license_ != nullptr && license_->isActive() ? static_cast<int64_t>(license_->maxBots()) : 0;
    const int64_t maxBots = licenseCap > 0
                                ? std::min(configCap > 0 ? configCap : licenseCap, licenseCap)
                                : (configCap > 0 ? configCap : std::numeric_limits<int64_t>::max());
    std::unique_lock lock(mutex_);
    if (static_cast<int64_t>(bots_.size()) >= maxBots) {
        const bool licenseLimited = licenseCap > 0 && maxBots == licenseCap;
        return Error(licenseLimited ? ErrorCode::LICENSE_BOT_LIMIT_EXCEEDED
                                    : ErrorCode::PROXY_LIMIT_EXCEEDED,
                     licenseLimited ? "this license covers " + std::to_string(licenseCap) +
                                          " bot(s); ask the seller for more"
                                    : "bot limit reached")
            .with("limit", std::to_string(maxBots))
            .with("config_limit", std::to_string(configCap))
            .with("license_limit",
                  licenseCap > 0 ? std::to_string(licenseCap) : "unlimited");
    }
    for (const auto& existing : bots_) {
        const auto current = existing->configSnapshot();
        if (!config.name.empty() && current.name == config.name) {
            return Error(ErrorCode::BOT_EXISTS, "a bot with that name already exists")
                .with("name", config.name);
        }
        if (!ltoken.empty() && current.ltokenKey == config.ltokenKey) {
            return Error(ErrorCode::BOT_EXISTS, "a bot already uses this token credential key");
        }
    }

    // One account, one bot. Two bots holding the same token fight over the
    // session: whichever signs in last logs the other out, and the server sees a
    // login storm from one account. The key check above cannot catch this on its
    // own, because the credential key is derived from the bot's *name* -- the
    // same token pasted under a second label gets a second key. Compare the
    // token itself, through `tokenIdentity`, so the same account pasted once as
    // a bare ltoken and once as a full provider record is still one account.
    const std::string identity = ltoken.empty() ? std::string() : tokenIdentity(ltoken);
    if (!identity.empty()) {
        ensureTokenIdentities();
        for (const auto& [owner, known] : tokenIdentityByBot_) {
            if (known != identity) continue;
            return Error(ErrorCode::BOT_EXISTS, "another bot already uses this token")
                .with("bot_id", std::to_string(owner));
        }
    }

    const uint32_t id = nextId_.fetch_add(1);
    BotConfig effective = config;
    if (effective.name.empty()) {
        effective.name = effective.username.empty() ? ("bot-" + std::to_string(id)) : effective.username;
    }
    // One device identity per bot, for the whole life of the bot. Generated here
    // rather than inside the login so a bot that never logs in still has one to
    // save, and so a second login of the same bot reuses it.
    ensureClientIdentity(effective);

    if (config_ != nullptr) {
        // The global values are defaults, not overrides: a bot that carries its
        // own value keeps it. The auto-reconnect switch used to be a global
        // override, which silently undid the per-bot choice on every launch --
        // a bot the user had turned auto-reconnect off for came back on.
        effective.tickRateMs = static_cast<uint32_t>(
            config_->getInt("bots.tick_rate_ms", static_cast<int64_t>(effective.tickRateMs)));
        effective.connectTimeoutMs = static_cast<uint32_t>(config_->getInt(
            "network.connect_timeout_ms", static_cast<int64_t>(effective.connectTimeoutMs)));
        effective.reconnectMaxDelayMs = static_cast<uint32_t>(config_->getInt(
            "bots.reconnect_max_delay_ms", static_cast<int64_t>(effective.reconnectMaxDelayMs)));
        effective.pathfindingMaxNodes = static_cast<uint32_t>(config_->getInt(
            "bots.pathfinding_max_nodes", static_cast<int64_t>(effective.pathfindingMaxNodes)));
    }

    auto bot = std::make_shared<Bot>(id, effective, bus_, items_);
    attach(*bot);

    if (!ltoken.empty()) {
        const core::Status stored = secureStorage_->store(effective.ltokenKey, ltoken);
        if (!stored.isOk()) {
            lock.unlock();
            return stored.error();
        }
    }
    bots_.push_back(bot);
    if (!identity.empty()) {
        tokenIdentityByBot_[id] = identity;
    }
    lock.unlock();

    // Store the password in SecureStorage so the bot can retrieve it on start or
    // reconnect without needing the env var again. If the command provided it via
    // env var, it gets stored here; if it was loaded from disk, it stays there.
    if (secureStorage_ != nullptr && !effective.password.empty() &&
        !effective.credentialKey.empty()) {
        secureStorage_->store(effective.credentialKey, effective.password);
    }

    LUM_INFO(kSubsystem, "created bot %u '%s'", id, bot->name().c_str());
    if (bus_ != nullptr) {
        bus_->publish(std::make_shared<core::StatusEvent>("bot.created", bot->name()));
    }
    return id;
}

core::Result<uint32_t> BotManager::createFromToken(std::string username, const std::string& ltoken,
                                                   BotConfig config) {
    if (username.empty()) {
        return core::Error(core::ErrorCode::BOT_CREDENTIALS_MISSING,
                           "a token login needs the Grow ID to name the bot and key its token");
    }
    if (ltoken.empty()) {
        return core::Error(core::ErrorCode::BOT_CREDENTIALS_MISSING, "the ltoken is empty");
    }
    if (secureStorage_ == nullptr) {
        return core::Error(core::ErrorCode::BOT_CREDENTIALS_MISSING,
                           "no secure storage is available to hold the token");
    }

    config.username = std::move(username);
    if (config.name.empty()) {
        config.name = config.username;
    }
    if (config.credentialKey.empty()) {
        config.credentialKey = "bot." + config.username;
    }
    config.ltokenKey = "ltoken.bot." + config.username;
    // Auto-normalize on save: a messy provider record is stored canonical so
    // the next load/connect never has to guess its shape. Only unambiguous
    // provider shapes are touched — a 4-part TOKEN|RID|MAC|WK is also a valid
    // bare-ltoken bundle and keeps the ltoken login path (see
    // looksLikeProviderToken).
    std::string storedToken = ltoken;
    if (looksLikeProviderToken(storedToken)) {
        BotCredentials creds;
        creds.ltoken = storedToken;
        std::string note;
        if (normalizeProviderToken(creds, &note)) {
            if (creds.ltoken != storedToken) {
                LUM_INFO(kSubsystem, "auto-normalized provider record to canonical (%s)",
                         note.c_str());
            }
            storedToken = creds.ltoken;
        }
    }
    // The password is deliberately left empty: this bot signs in with the token.
    config.password.clear();
    return create(config, storedToken);
}

void BotManager::removeProxy(const std::string& host, uint16_t port, const std::string& user) {
    const auto matches = [&](const BotConfig& config) {
        return config.proxyHost == host && config.proxyPort == port && config.proxyUser == user;
    };
    std::vector<BotPtr> affected;
    {
        const std::lock_guard lock(mutex_);
        proxyPool_.remove(host, port, user);
        for (const auto& bot : bots_) {
            if (matches(bot->configSnapshot())) affected.push_back(bot);
        }
    }
    for (const auto& bot : affected) {
        if (!matches(bot->configSnapshot())) continue;
        static_cast<void>(bot->stop());
        {
            const std::lock_guard lock(reconnectMutex_);
            reconnectAttempts_.erase(bot->id());
        }
        if (matches(bot->configSnapshot())) bot->clearProxyAssignment();
    }
}

core::Status BotManager::loadProxyPool() {
    if (config_ == nullptr) {
        return Status::ok();
    }
    const core::Status status = proxyPool_.loadFromJson(config_->getValue("proxy.pool"));
    if (!status.isOk()) {
        return status;
    }
    const size_t size = proxyPool_.size();
    LUM_INFO(kSubsystem, "proxy pool: %zu entr%s (%s)", size, size == 1 ? "y" : "ies",
             toString(proxyPool_.mode()));
    return Status::ok();
}

core::Status BotManager::saveProxyPool() const {
    if (config_ == nullptr) {
        return Status::ok();
    }
    config_->set("proxy.pool", proxyPool_.toJson());
    return Status::ok();
}

core::Status BotManager::remove(uint32_t botId) {
    BotPtr removed;
    {
        std::lock_guard lock(mutex_);
        const auto it = std::find_if(bots_.begin(), bots_.end(),
                                     [botId](const BotPtr& bot) { return bot->id() == botId; });
        if (it == bots_.end()) {
            return Error(ErrorCode::BOT_NOT_FOUND, "no bot with that id").with("id", std::to_string(botId));
        }
        removed = *it;
        proxyPool_.release(botId);
        bots_.erase(it);
        tokenIdentityByBot_.erase(botId);
    }
    {
        const std::lock_guard lock(reconnectMutex_);
        reconnectAttempts_.erase(botId);
    }
    removed->stop(DisconnectReason::UserRequest);
    fleet_->erase(botId);
    LUM_INFO(kSubsystem, "removed bot %u", botId);
    return Status::ok();
}

core::Status BotManager::removeAll() {
    std::vector<BotPtr> bots;
    {
        std::lock_guard lock(mutex_);
        bots.swap(bots_);
        tokenIdentityByBot_.clear();
        for (const auto& bot : bots) proxyPool_.release(bot->id());
    }
    {
        const std::lock_guard lock(reconnectMutex_);
        for (const auto& bot : bots) reconnectAttempts_.erase(bot->id());
    }
    for (const auto& bot : bots) {
        bot->stop(DisconnectReason::UserRequest);
        fleet_->erase(bot->id());
    }
    return Status::ok();
}

Bot* BotManager::find(uint32_t botId) const {
    std::lock_guard lock(mutex_);
    for (const auto& bot : bots_) {
        if (bot->id() == botId) {
            return bot.get();
        }
    }
    return nullptr;
}

std::string BotManager::botName(uint32_t botId) const {
    const std::lock_guard lock(mutex_);
    for (const auto& bot : bots_) {
        if (bot->id() == botId) return bot->nameSnapshot();
    }
    return {};
}

Bot* BotManager::find(std::string_view name) const {
    std::lock_guard lock(mutex_);
    for (const auto& bot : bots_) {
        if (bot->name() == name) {
            return bot.get();
        }
    }
    return nullptr;
}

std::string BotManager::uniqueTokenBotName() const {
    // The default name for a token bot whose owner supplied none. The first is
    // "token_bot1", the next "token_bot2", and so on past every name already
    // in use — including names a user gave their own bots. Before the suffix a
    // second unnamed token bot also stole the first one's credential key
    // ("bot.token_bot"), which SecureStorage cannot distinguish.
    std::lock_guard lock(mutex_);
    for (uint32_t n = 1;; ++n) {
        const std::string candidate = "token_bot" + std::to_string(n);
        const std::string tokenKey = "ltoken.bot." + candidate;
        const bool taken = std::any_of(bots_.begin(), bots_.end(),
                                       [&](const BotPtr& bot) {
                                           const auto config = bot->configSnapshot();
                                           return config.name == candidate ||
                                                  config.username == candidate ||
                                                  config.ltokenKey == tokenKey;
                                       });
        if (!taken) {
            return candidate;
        }
    }
}

std::vector<Bot*> BotManager::all() const {
    std::lock_guard lock(mutex_);
    std::vector<Bot*> out;
    out.reserve(bots_.size());
    for (const auto& bot : bots_) {
        out.push_back(bot.get());
    }
    return out;
}

size_t BotManager::count() const {
    std::lock_guard lock(mutex_);
    return bots_.size();
}

core::Result<BotPtr> BotManager::prepareProxy(uint32_t botId, bool reconnecting) {
    const std::lock_guard lock(mutex_);
    const auto found = std::find_if(bots_.begin(), bots_.end(),
                                    [botId](const BotPtr& bot) { return bot->id() == botId; });
    if (found == bots_.end()) {
        return Error(ErrorCode::BOT_NOT_FOUND, "no bot with that id").with("id", std::to_string(botId));
    }
    const BotPtr& bot = *found;
    BotConfig config = bot->configSnapshot();
    if (!reconnecting && bot->connection().connected()) return bot;

    const bool directWithoutHosts = true; // hardcoded ON, see the note above
    const bool explicitProxy = config.hasProxy() && !config.proxyFromPool;
    const auto entries = proxyPool_.entries();
    if(entries.empty() && config.proxyFromPool && config.hasProxy())
        return Error(ErrorCode::PROXY_UNREACHABLE,"Saved proxy assignment has no pool entry; restore the pool or explicitly change this bot's route");
    if (directWithoutHosts && entries.empty() && config.proxyFromPool) {
        proxyPool_.release(botId);
        bot->clearProxyAssignment();
    }
    const bool ignoreHostsFile = directWithoutHosts && !explicitProxy && entries.empty();
    if (bot->connection().settings().ignoreHostsFile != ignoreHostsFile) {
        auto settings = bot->connection().settings();
        settings.ignoreHostsFile = ignoreHostsFile;
        bot->connection().applySettings(settings);
    }
    if (ignoreHostsFile) return bot;

    const auto configureDiscovery = [&] {
        // HTTP discovery may fall back to another proxy when the primary one
        // cannot reach growtopia1/growtopia2. A fallback has to be alive and not
        // known to be HTTP-broken; it does NOT have to have been tested, because
        // the periodic health check is gone and `httpOk` is only set by a manual
        // Test. Requiring it left a fresh pool with no fallback at all, which is
        // the opposite of what this exists for. Entries that answered the HTTP
        // probe are tried first, then the ones nobody has checked yet.
        std::vector<net::Socks5Options> tested;
        std::vector<net::Socks5Options> untested;
        for (const auto& entry : entries) {
            if (!entry.valid() || entry.isDown() ||
                (entry.host == config.proxyHost && entry.port == config.proxyPort &&
                 entry.user == config.proxyUser)) continue;
            if (entry.lastCheckUnix != 0 && !entry.httpOk) continue;
            net::Socks5Options route;
            route.host = entry.host;
            route.port = entry.port;
            route.username = entry.user;
            if (!route.username.empty()) {
                if (secureStorage_ == nullptr || entry.credentialKey.empty()) continue;
                const auto password = secureStorage_->load(entry.credentialKey);
                if (password.hasError()) continue;
                route.password = password.value();
            }
            if (entry.httpOk) {
                tested.push_back(std::move(route));
            } else {
                untested.push_back(std::move(route));
            }
        }
        for (auto& route : untested) {
            tested.push_back(std::move(route));
        }
        bot->connection().setDiscoveryFallbacks(std::move(tested));
    };
    if (config.hasProxy() && !config.proxyFromPool) {
        configureDiscovery();
        return bot;
    }
    if (config.proxyFromPool && std::any_of(entries.begin(), entries.end(), [&](const ProxyEntry& entry) {
            return !entry.isDown() && entry.host == config.proxyHost && entry.port == config.proxyPort &&
                   entry.user == config.proxyUser;
        })) {
        // The saved pairing is still valid, so it is kept rather than redrawn.
        // It is still recorded as a reservation: after a restart the table is
        // empty, and an unrecorded pairing is invisible to the capacity check in
        // assign(), so the next batch could overfill this endpoint.
        static_cast<void>(
            proxyPool_.reserve(botId, config.proxyHost, config.proxyPort, config.proxyUser));
        configureDiscovery();
        return bot;
    }
    if (config.proxyFromPool) {
        // A saved automatic assignment is valid only while its entry exists.
        proxyPool_.release(botId);
        bot->clearProxyAssignment();
        config = bot->configSnapshot();
    }
    if (entries.empty()) {
        configureDiscovery();
        return bot;
    }

    std::vector<std::string> endpoints;
    for (const BotPtr& other : bots_) {
        if (other == bot) continue;
        const BotConfig used = other->configSnapshot();
        if (used.hasProxy()) {
            endpoints.push_back(ProxyEntry::makeCredentialKey(used.proxyHost, used.proxyPort, ""));
        }
    }

    const auto assigned = proxyPool_.assign(botId, proxyPool_.mode(), endpoints);
    if (assigned.hasError()) return assigned.error();
    const ProxyEntry& proxy = assigned.value();
    config.proxyHost = proxy.host;
    config.proxyPort = proxy.port;
    config.proxyUser = proxy.user;
    config.proxyFromPool = true;
    config.proxyPassword.clear();
    if (secureStorage_ != nullptr && !proxy.credentialKey.empty()) {
        const auto password = secureStorage_->load(proxy.credentialKey);
        if (password.hasError()) {
            proxyPool_.release(botId);
            return password.error();
        }
        config.proxyPassword = password.value();
    }
    configureDiscovery();
    bot->updateConfig(std::move(config));
    return bot;
}

void BotManager::recordProxyCheck(const net::Socks5Options& options, const ProxyCheckOutcome& result) {
    startupChecks_.record(options, result);
}

core::Status BotManager::checkProxyForLogin(const BotPtr& bot) {
    const size_t limit=std::min<size_t>(proxyPool_.size()+1,8);
    for(size_t attempt=0;attempt<limit;++attempt) {
        if(bot->connection().stopRequested())return Error(ErrorCode::BOT_DISCONNECTED,"Proxy check cancelled");
        const auto config=bot->configSnapshot();
        if(!config.hasProxy())return Status::ok();
        net::Socks5Options options;options.host=config.proxyHost;options.port=config.proxyPort;
        options.username=config.proxyUser;options.password=config.proxyPassword;
        bool reused = false;
        const auto outcome=startupChecks_.check(options, &reused);
        bot->logGame(reused ? "Using recent proxy check." : "Assigned proxy startup check completed.");
        if(bot->connection().stopRequested())return Error(ErrorCode::BOT_DISCONNECTED,"Proxy check cancelled");
        const auto current=bot->configSnapshot();
        if(current.proxyHost!=config.proxyHost || current.proxyPort!=config.proxyPort ||
           current.proxyUser!=config.proxyUser || current.proxyPassword!=config.proxyPassword)
            return Error(ErrorCode::INVALID_ARGUMENT,"Proxy changed during its check; start again");
        if (!reused) proxyPool_.recordQuickCheck(outcome);
        if(outcome.tcpOk && outcome.udpOk)return Status::ok();
        bot->logGame("Proxy unavailable; checking the next pool entry before login.");
        if(proxyPool_.empty())return Error(ErrorCode::PROXY_UNREACHABLE,"Assigned proxy failed its startup check: "+outcome.detail);
        if(attempt+1==limit)break;
        proxyPool_.release(bot->id());
        bot->clearProxyAssignment();
        const auto next=prepareProxy(bot->id(),true);
        if(next.hasError())return next.error();
    }
    return Error(ErrorCode::PROXY_UNREACHABLE,"No checked proxy is available; login was not sent");
}

core::Status BotManager::start(uint32_t botId) {
    const auto bot = prepareProxy(botId);
    return bot.hasError() ? core::Status(bot.error()) : bot.value()->start({},[this,account=bot.value()]{return checkProxyForLogin(account);});
}

core::Status BotManager::setProxy(uint32_t botId, std::string host, std::string portText,
                                  std::string user, std::string password) {
    Bot* bot = find(botId);
    if (bot == nullptr) {
        return Error(ErrorCode::BOT_NOT_FOUND, "no bot with that id").with("id", std::to_string(botId));
    }

    uint16_t port = 0;
    if (!host.empty()) {
        const char* first = portText.data();
        const char* last = first + portText.size();
        const std::from_chars_result parsed = std::from_chars(first, last, port);
        if (parsed.ec != std::errc() || parsed.ptr != last || port == 0) {
            return Error(ErrorCode::INVALID_ARGUMENT, "a proxy needs a host and a port (1-65535)")
                .with("host", host)
                .with("port", portText);
        }
    }

    BotConfig updated = bot->configSnapshot();
    updated.proxyFromPool = false;
    updated.proxyHost = std::move(host);
    // An empty custom proxy returns this bot to automatic routing.
    updated.proxyPort = updated.proxyHost.empty() ? 0 : port;
    updated.proxyUser = updated.proxyHost.empty() ? std::string() : std::move(user);
    updated.proxyPassword = updated.proxyHost.empty() ? std::string() : std::move(password);

    // Written before the bot is told, so a reconnect that follows cannot land on
    // credentials that were never stored. The key matches BotManager::save()'s,
    // which is what makes the change survive a restart.
    if (!updated.proxyHost.empty() && !updated.proxyPassword.empty() &&
        secureStorage_ != nullptr) {
        const std::string key =
            "proxy." + (updated.credentialKey.empty() ? updated.name : updated.credentialKey);
        const core::Status stored = secureStorage_->store(key, updated.proxyPassword);
        if (!stored.isOk()) {
            return stored;
        }
    }

    const bool wasOnline = isOnline(bot->state());
    {
        const std::lock_guard lock(mutex_);
        proxyPool_.release(botId);
        bot->updateConfig(std::move(updated));
    }

    const core::Status saved = save();
    if (!saved.isOk()) {
        // The live bot is what the user is watching, so the change stands and the
        // failed write is reported rather than silently dropping the edit.
        LUM_WARN(kSubsystem, "bot %u: proxy applied but bots.json could not be written: %s", botId,
                 saved.error().toString().c_str());
    }

    if (!wasOnline) {
        return Status::ok();
    }
    LUM_INFO(kSubsystem, "bot %u: proxy changed, reconnecting so the session moves with it", botId);
    const core::Status reconnected = reconnect(botId);
    if (!reconnected.isOk()) {
        // The apply itself worked and is on disk; what failed is the session that
        // was supposed to move onto it. Reporting the bare reconnect error would
        // read as "the proxy was not applied", which is the opposite of the
        // truth, so the message states both facts.
        return Error(reconnected.error().code(),
                     "the proxy was changed and saved, but reconnecting failed: " +
                         reconnected.error().toString())
            .with("bot", std::to_string(botId));
    }
    return Status::ok();
}

core::Status BotManager::stop(uint32_t botId) {
    Bot* bot = find(botId);
    if (bot == nullptr) {
        return Error(ErrorCode::BOT_NOT_FOUND, "no bot with that id").with("id", std::to_string(botId));
    }
    return bot->stop();
}

core::Status BotManager::stopAll() {
    for (Bot* bot : all()) {
        static_cast<void>(bot->stop());
    }
    return Status::ok();
}

core::Status BotManager::preflightStartAll(bool includePaused) const {
    // A bot with no proxy leaves from this machine's address, and every account
    // that logs in from one IP in the same minute is the pattern the ban report
    // describes: on 2026-10-22 eight accounts were auto-banned from one address
    // with `proxy.pool.routing` "none", each within 0.4-2 s of spawning. One
    // message here costs nothing; starting them costs the accounts.
    //
    // With a pool, start() assigns a proxy or reports why it could not.
    const bool poolAvailable = !proxyPool_.empty();

    // `includePaused` is the caller's own set. `startAll` skips a paused bot and
    // passes false; the UI's Start all starts every bot and passes true, because
    // a paused bot it starts anyway is a login the count must include.
    //
    // A bot already online, or one already in a world, is not about to spend a
    // login and never counts.
    size_t direct = 0;
    for (Bot* bot : all()) {
        const BotConfig config = bot->configSnapshot();
        if ((!includePaused && config.startPaused) || bot->connection().connected() ||
            bot->state() == BotState::InWorld) {
            continue;
        }
        const bool explicitProxy = config.hasProxy() && !config.proxyFromPool;
        if(!poolAvailable && config.proxyFromPool && config.hasProxy())
            return Error(ErrorCode::PROXY_UNREACHABLE,"Saved proxy assignments need their pool restored before Start all");
        if (!explicitProxy && !poolAvailable && !config.hasProxy()) {
            ++direct;
        }
    }
    if (direct > 1) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "refusing to start " + std::to_string(direct) +
                         " bots with no proxy: they would log in from this machine's IP at once. "
                         "Give each bot a proxy, or start one at a time")
            .with("bots", std::to_string(direct));
    }
    return Status::ok();
}

core::Status BotManager::startAll() {
    const core::Status preflight = preflightStartAll(false);
    if (!preflight.isOk()) {
        LUM_WARN(kSubsystem, "%s", std::string(preflight.error().message()).c_str());
        return preflight;
    }
    core::Status result = Status::ok();
    for (Bot* bot : all()) {
        // `start_paused` means "do not auto-start on launch". Starting it here
        // anyway logged the account in on every process launch — four debug
        // runs in an hour soft-limited the test account — while the only
        // thing the flag actually gated was the tick, so the bot read as
        // paused while it had already burned a login.
        if (bot->config().startPaused) {
            continue;
        }
        core::Status status = start(bot->id());
        if (!status.isOk()) {
            result = status;
        }
    }
    return result;
}

core::Status BotManager::reconnect(uint32_t botId, bool automatic) {
    const auto bot = prepareProxy(botId, true);
    return bot.hasError() ? core::Status(bot.error()) : bot.value()->reconnect(automatic,[this,account=bot.value()]{return checkProxyForLogin(account);});
}

core::Status BotManager::warp(uint32_t botId, std::string_view worldName, bool remember) {
    Bot* bot = find(botId);
    if (bot == nullptr) {
        return Error(ErrorCode::BOT_NOT_FOUND, "no bot with that id").with("id", std::to_string(botId));
    }
    return bot->warp(worldName, remember);
}

core::Status BotManager::warpAll(std::string_view worldName) {
    core::Status firstFailure = Status::ok();
    size_t moved = 0;
    // all() is id-ordered and each bot is asked in turn rather than all at once.
    // The per-bot Warp clock does the actual spacing; this loop just refuses to
    // stack the requests.
    for (Bot* bot : all()) {
        if (bot == nullptr) {
            continue;
        }
        const core::Status status = bot->warp(worldName, true);
        if (status.isOk()) {
            ++moved;
        } else if (firstFailure.isOk()) {
            firstFailure = status;
        }
    }
    if (moved == 0 && !firstFailure.isOk()) {
        // Nothing moved and something failed: report the reason rather than a
        // bare success, which is what "warped 0 bots" would read as.
        return firstFailure;
    }
    return Status::ok();
}

void BotManager::startTicking() {
    bool expected = false;
    if (!ticking_.compare_exchange_strong(expected, true)) {
        return;
    }
    stopTicking_.store(false);
    const uint32_t interval = config_ != nullptr
                                  ? static_cast<uint32_t>(config_->getInt("bots.tick_rate_ms", 50))
                                  : 50;
    ticker_ = std::thread([this, interval] {
        while (!stopTicking_.load()) {
            tickOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(interval));
        }
    });
    LUM_INFO(kSubsystem, "bot tick loop started (%u ms)", interval);
}

void BotManager::stopTicking() {
    if (!ticking_.exchange(false)) {
        return;
    }
    stopTicking_.store(true);
    if (ticker_.joinable()) {
        ticker_.join();
    }
}

void BotManager::tickOnce() {
    const uint64_t now = nowMs();
    ticks_.fetch_add(1);
    std::vector<BotPtr> bots;
    {
        const std::lock_guard lock(mutex_);
        bots = bots_;
    }
    for (const BotPtr& bot : bots) {
        bot->tick(now);
        // A token bot is created under a placeholder ("token_bot", "token_bot2").
        // Once the server reports the account's real GrowID, the bot takes that
        // name: the table, logs and Lua all read the same name. Scoped to the
        // generated placeholder only -- a name the user typed is theirs. The
        // credential keys live in the persisted config (credential_key /
        // ltoken_key in bots.json), not under the name, so renaming orphans
        // nothing. Once-only by construction: after the rename the username
        // equals the GrowID and this never fires again.
        {
            const std::string real = bot->growId();
            const std::string placeholder = bot->config().username;
            if (!real.empty() && real != placeholder && bot->name() == placeholder &&
                placeholder.rfind("token_bot", 0) == 0 && find(real) == nullptr) {
                bot::BotConfig renamed = bot->config();
                renamed.username = real;
                renamed.name = real;
                bot->updateConfig(renamed);
                LUM_INFO(kSubsystem, "bot %u renamed '%s' -> '%s' (real account name)",
                         bot->id(), placeholder.c_str(), real.c_str());
                static_cast<void>(save());
            }
        }
        tickReconnect(bot, now);
    }
}

namespace {

uint64_t reconnectDelayMs(const BotConfig& config) {
    if (!config.autoReconnectRandomDelay) {
        return std::clamp(config.autoReconnectDelaySeconds, 5u, 300u) * 1000ull;
    }
    thread_local std::mt19937 generator(std::random_device{}());
    return std::uniform_int_distribution<uint64_t>(15, 25)(generator) * 1000ull;
}

/// Moves a place-and-break mask written for the old 3x3 grid onto the 5x5 one.
///
/// The old bit `row * 3 + col` sits with the bot in the middle, so the cell it
/// names is `row - 1` rows and `col - 1` columns away. On the 5x5 grid that
/// cell is `row + 1` rows and `col + 1` columns away, because the bot is the
/// middle of a five-wide grid.
uint32_t migratePlaceBreakMask3x3(uint16_t oldMask) {
    uint32_t moved = 0;
    for (int32_t row = 0; row < 3; ++row) {
        for (int32_t column = 0; column < 3; ++column) {
            if ((oldMask & (1u << (row * 3 + column))) == 0) {
                continue;
            }
            const uint32_t bit = 1u << ((row + 1) * 5 + (column + 1));
            if ((bit & BotConfig::kPlaceBreakCentreBit) != 0) {
                continue; // the bot's own tile
            }
            moved |= bit;
        }
    }
    return moved;
}

} // namespace

std::optional<uint32_t> BotManager::reconnectSecondsRemaining(uint32_t botId) const {
    const std::lock_guard lock(reconnectMutex_);
    const auto it = reconnectAttempts_.find(botId);
    if (it == reconnectAttempts_.end()) return std::nullopt;
    const uint64_t now = nowMs();
    const uint64_t remaining = it->second.dueMs > now ? it->second.dueMs - now : 0;
    return static_cast<uint32_t>((remaining + 999) / 1000);
}

void BotManager::tickReconnect(const BotPtr& bot, uint64_t now) {
    const uint32_t id = bot->id();
    const BotState state = bot->state();
    const bool lostSession = isUnexpectedDisconnect(bot->disconnectReason());
    const std::lock_guard lock(reconnectMutex_);
    const auto existing = reconnectAttempts_.find(id);
    if (existing != reconnectAttempts_.end() && existing->second.submitted) return;
    if (tasks_ == nullptr || (state != BotState::Error && state != BotState::Disconnected) ||
        (!lostSession && (state != BotState::Error || existing == reconnectAttempts_.end()))) {
        reconnectAttempts_.erase(id);
        return;
    }
    const BotConfig config = bot->configSnapshot();
    const auto notBefore = bot->automaticReconnectNotBefore();
    if (!config.autoReconnect || !notBefore) {
        reconnectAttempts_.erase(id);
        return;
    }

    auto [it, inserted] = reconnectAttempts_.try_emplace(id);
    ReconnectAttempt& attempt = it->second;
    if (inserted) attempt.delayUntilMs = now + reconnectDelayMs(config);
    attempt.dueMs = std::max(attempt.delayUntilMs, *notBefore);
    if (now < attempt.dueMs) return;

    attempt.submitted = true;
    const core::Status queued = tasks_->submit([this, bot] { finishAutoReconnect(bot); });
    if (!queued.isOk()) {
        attempt.submitted = false;
        attempt.delayUntilMs = now + reconnectDelayMs(config);
        attempt.dueMs = std::max(attempt.delayUntilMs, *notBefore);
    }
}

void BotManager::finishAutoReconnect(const BotPtr& bot) {
    const uint32_t id = bot->id();
    const BotState state = bot->state();
    const bool disconnectedByNetwork =
        state == BotState::Disconnected && isUnexpectedDisconnect(bot->disconnectReason());
    if (stopTicking_.load() || !bot->configSnapshot().autoReconnect ||
        (state != BotState::Error && !disconnectedByNetwork)) {
        const std::lock_guard lock(reconnectMutex_);
        reconnectAttempts_.erase(id);
        return;
    }

    const core::Status result = reconnect(id, true);
    const auto notBefore = bot->automaticReconnectNotBefore();
    const BotConfig config = bot->configSnapshot();
    const std::lock_guard lock(reconnectMutex_);
    const auto it = reconnectAttempts_.find(id);
    if (it == reconnectAttempts_.end()) return;
    const BotState after = bot->state();
    const bool stillOffline = after == BotState::Error ||
        (after == BotState::Disconnected && isUnexpectedDisconnect(bot->disconnectReason()));
    if (result.isOk() || !notBefore || !config.autoReconnect || !stillOffline ||
        result.error().code() == ErrorCode::BOT_CREDENTIALS_MISSING ||
        result.error().code() == ErrorCode::BOT_NOT_FOUND) {
        reconnectAttempts_.erase(it);
        return;
    }
    ReconnectAttempt& attempt = it->second;
    attempt.submitted = false;
    attempt.delayUntilMs = nowMs() + reconnectDelayMs(config);
    attempt.dueMs = std::max(attempt.delayUntilMs, *notBefore);
}

std::vector<BotSnapshot> BotManager::snapshots() const {
    std::vector<BotSnapshot> out;
    for (Bot* bot : all()) {
        out.push_back(bot->snapshot());
    }
    return out;
}

ManagerStats BotManager::stats() const {
    ManagerStats out;
    for (Bot* bot : all()) {
        ++out.total;
        if (bot->connection().connected()) {
            ++out.online;
        }
        if (bot->state() == BotState::InWorld) {
            ++out.inWorld;
        }
        if (bot->automation() != nullptr && !bot->automation()->idle()) {
            ++out.runningTasks;
        }
        out.bytesSentTotal += bot->connection().stats().bytesSent;
        out.loginsLastHour += bot->loginsLastHour();
    }
    out.ticks = ticks_.load();
    return out;
}


BotSettingsPreset BotSettingsPreset::fromConfig(const BotConfig& config) {
    return {Collect{config.autoFarm, config.collectRangeTiles}, config.autoTutorial,
            config.autoEnterPortal, config.autoAcceptLockAccess,
            Pacing{config.pacing, config.pnbPunchMs, config.pnbPlaceMs}};
}

bool BotSettingsPreset::empty() const {
    return !collect && !tutorial && !enterPortals && !acceptLockAccess && !pacing;
}

void BotSettingsPreset::applyTo(BotConfig& config) const {
    if (collect) {
        config.autoFarm = collect->settings;
        config.collectRangeTiles = collect->radius;
    }
    if (tutorial) config.autoTutorial = *tutorial;
    if (enterPortals) config.autoEnterPortal = *enterPortals;
    if (acceptLockAccess) config.autoAcceptLockAccess = *acceptLockAccess;
    if (pacing) {
        config.pacing = pacing->actions;
        config.pnbPunchMs = pacing->punchMs;
        config.pnbPlaceMs = pacing->placeMs;
    }
}

core::JsonValue BotSettingsPreset::toJson() const {
    auto root = core::JsonValue::object();
    root.set("version", int64_t{1});
    if (collect) {
        auto data = core::JsonValue::object();
        data.set("enabled", collect->settings.autoCollect);
        data.set("radius", static_cast<int64_t>(collect->radius));
        data.set("ignore_gems", collect->settings.ignoreGems);
        data.set("ignore_essences", collect->settings.ignoreEssences);
        auto items = core::JsonValue::array();
        for (uint16_t item : collect->settings.itemBlacklist) items.push(static_cast<int64_t>(item));
        data.set("blacklist", std::move(items));
        root.set("auto_collect", std::move(data));
    }
    if (tutorial) root.set("auto_tutorial", *tutorial);
    if (enterPortals) root.set("auto_enter_portals", *enterPortals);
    if (acceptLockAccess) root.set("auto_accept_lock_access", *acceptLockAccess);
    if (pacing) {
        auto data = ActionPacer::toJson(pacing->actions);
        data.set("pnb_punch_ms", static_cast<int64_t>(pacing->punchMs));
        data.set("pnb_place_ms", static_cast<int64_t>(pacing->placeMs));
        root.set("pacing", std::move(data));
    }
    return root;
}

core::Result<BotSettingsPreset> BotSettingsPreset::fromJson(const core::JsonValue& root) {
    using Json = core::JsonValue;
    const auto invalid = [](const std::string& field) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Invalid bot settings field: " + field);
    };
    const auto within = [](const Json& value, int64_t low, int64_t high) {
        return value.type() == Json::Type::Int && value.asInt() >= low && value.asInt() <= high;
    };
    if (!root.isObject() || !within(root["version"], 1, 1)) return invalid("version");
    BotSettingsPreset preset;
    for (const auto& [key, data] : root.asObject()) {
        if (key == "version") continue;
        if (key == "auto_collect") {
            if (!data.isObject() || data.asObject().size() != 5 ||
                !within(data["radius"], 1, BotConfig::kMaxCollectRangeTiles) ||
                !data["enabled"].isBool() || !data["ignore_gems"].isBool() ||
                !data["ignore_essences"].isBool() || !data["blacklist"].isArray() ||
                data["blacklist"].asArray().size() > 65536) return invalid(key);
            Collect collect{{data["enabled"].asBool(), data["ignore_gems"].asBool(),
                             data["ignore_essences"].asBool(), {}},
                            static_cast<int32_t>(data["radius"].asInt())};
            for (const auto& id : data["blacklist"].asArray()) {
                if (!within(id, 0, 65535)) return invalid("auto_collect.blacklist");
                collect.settings.itemBlacklist.push_back(static_cast<uint16_t>(id.asInt()));
            }
            preset.collect = std::move(collect);
        } else if (key == "pacing") {
            if (!data.isObject() || data.asObject().size() != 8 ||
                !within(data["walk_ms"], 0, 3000) || !within(data["tile_ms"], 0, 2000) ||
                !within(data["chat_ms"], 0, 5000) || !within(data["inventory_ms"], 0, 2000) ||
                !within(data["warp_ms"], 0, 30000) || !within(data["jitter_ms"], 0, 2000) ||
                !within(data["pnb_punch_ms"], 10, 60000) ||
                !within(data["pnb_place_ms"], 10, 60000)) return invalid(key);
            preset.pacing = Pacing{ActionPacer::settingsFromJson(data),
                static_cast<uint32_t>(data["pnb_punch_ms"].asInt()),
                static_cast<uint32_t>(data["pnb_place_ms"].asInt())};
        } else if (data.isBool() && key == "auto_tutorial") {
            preset.tutorial = data.asBool();
        } else if (data.isBool() && key == "auto_enter_portals") {
            preset.enterPortals = data.asBool();
        } else if (data.isBool() && key == "auto_accept_lock_access") {
            preset.acceptLockAccess = data.asBool();
        } else {
            return invalid(key);
        }
    }
    if (preset.empty()) return invalid("no settings selected");
    return preset;
}

static core::Status saveBotProfiles(const std::vector<BotConfig>& profiles);

core::Status BotManager::save() const {
    const std::lock_guard saveLock(saveMutex_);
    std::vector<BotConfig> profiles;
    {
        const std::lock_guard lock(mutex_);
        profiles.reserve(bots_.size());
        for (const auto& bot : bots_) profiles.push_back(bot->configSnapshot());
    }
    // Existing bots.json entries: their token lives in SecureStorage, not in
    // the file, so normalize there on save — a messy record written before
    // auto-normalize existed is rewritten canonical on the next save.
    if (secureStorage_ != nullptr) {
        for (const auto& cfg : profiles) {
            if (cfg.ltokenKey.empty()) continue;
            const auto loaded = secureStorage_->load(cfg.ltokenKey);
            if (loaded.hasError() || !looksLikeProviderToken(loaded.value())) continue;
            BotCredentials creds;
            creds.ltoken = loaded.value();
            std::string note;
            if (normalizeProviderToken(creds, &note) && creds.ltoken != loaded.value()) {
                LUM_INFO(kSubsystem, "auto-normalized provider record to canonical (%s)",
                         note.c_str());
                static_cast<void>(secureStorage_->store(cfg.ltokenKey, creds.ltoken));
            }
        }
    }
    return saveBotProfiles(profiles);
}

core::Status BotManager::applySettingsPreset(const BotSettingsPreset& preset,
                                            const std::vector<uint32_t>& targets) {
    const auto validated = BotSettingsPreset::fromJson(preset.toJson());
    if (validated.hasError()) return validated.error();
    if (targets.empty()) return Error(ErrorCode::INVALID_ARGUMENT, "Select at least one bot");
    const std::lock_guard saveLock(saveMutex_);
    const std::lock_guard lock(mutex_);
    std::vector<BotConfig> profiles;
    std::vector<Bot*> selected;
    profiles.reserve(bots_.size());
    for (const auto& bot : bots_) {
        auto& config = profiles.emplace_back(bot->configSnapshot());
        if (std::ranges::find(targets, bot->id()) != targets.end()) {
            preset.applyTo(config);
            selected.push_back(bot.get());
        }
    }
    if (selected.size() != targets.size()) {
        return Error(ErrorCode::BOT_NOT_FOUND, "A selected bot is no longer available");
    }

    const auto saved = saveBotProfiles(profiles);
    if (!saved.isOk()) return saved;
    for (auto* bot : selected) bot->applySettingsPreset(preset);
    return Status::ok();
}

core::Status BotManager::setSwitchForAll(SharedSwitch setting, bool enabled) {
    using Collection = BotConfig::AutoFarmSettings;
    bool Collection::*collection = nullptr;
    switch (setting) {
    case SharedSwitch::AutoCollect: collection = &Collection::autoCollect; break;
    case SharedSwitch::IgnoreGems: collection = &Collection::ignoreGems; break;
    case SharedSwitch::IgnoreEssences: collection = &Collection::ignoreEssences; break;
    case SharedSwitch::AutoReconnect: break;
    }

    const std::lock_guard saveLock(saveMutex_);
    const std::lock_guard lock(mutex_);
    std::vector<BotConfig> profiles;
    profiles.reserve(bots_.size());
    for (const auto& bot : bots_) {
        auto& config = profiles.emplace_back(bot->configSnapshot());
        if (collection != nullptr) config.autoFarm.*collection = enabled;
        else config.autoReconnect = enabled;
    }

    // Ponytail: persist every profile through the existing serializer; if this
    // ever becomes too expensive, add a targeted JSON patch that preserves the
    // same all-or-nothing persistence-before-live-update contract.
    const core::Status saved = saveBotProfiles(profiles);
    if (!saved.isOk()) return saved;

    for (const auto& bot : bots_) {
        if (collection != nullptr) bot->setCollectionSwitch(collection, enabled);
        else bot->setAutoReconnect(enabled);
    }
    return Status::ok();
}

static core::Status saveBotProfiles(const std::vector<BotConfig>& profiles) {
    core::JsonArray entries;
    for (const auto& config : profiles) {
        core::JsonValue entry = core::JsonValue::object();
        entry.set("name", config.name);
        entry.set("username", config.username);
        entry.set("world", config.world);
        entry.set("script", config.scriptName);
        entry.set("server_override", config.serverOverride);
        entry.set("auto_reconnect", config.autoReconnect);
        entry.set("auto_reconnect_delay_seconds", config.autoReconnectDelaySeconds);
        entry.set("auto_reconnect_random_delay", config.autoReconnectRandomDelay);
        entry.set("auto_reconnect_world", config.autoReconnectWorld);
        const auto activityJson = [](const BotConfig::ActivitySettings& settings) {
            auto value = core::JsonValue::object();
            value.set("action_delay_ms", settings.actionDelayMs);
            value.set("timeout_ms", settings.timeoutMs);
            value.set("max_turns", settings.maxTurns);
            value.set("max_consecutive_failures", settings.maxConsecutiveFailures);
            value.set("max_no_progress", settings.maxNoProgress);
            value.set("minimum_tool_stock", settings.minimumToolStock);
            return value;
        };
        entry.set("surgery_activity", activityJson(config.surgeryActivity));
        entry.set("crime_activity", activityJson(config.crimeActivity));
        entry.set("start_paused", config.startPaused);
        entry.set("max_ping_ms", static_cast<int64_t>(config.maxPingMs));
        entry.set("auto_leave_on_mod", config.autoLeaveOnMod);
        entry.set("auto_disconnect_mod_threshold", config.autoDisconnectModThreshold);
        // Play the tutorial when the server puts a fresh session in one. A
        // setting, not a task: whether it is running is session state, the same
        // rule as the farm and the chat spammer.
        entry.set("auto_tutorial", config.autoTutorial);
        entry.set("auto_accept_lock_access", config.autoAcceptLockAccess);
        entry.set("auto_enter_portal", config.autoEnterPortal);
        // The password is never written here: it lives in SecureStorage.
        entry.set("credential_key", config.credentialKey);
        // The SecureStorage key for a browser-obtained ltoken, not the token
        // itself. Empty when the bot uses the password handshake.
        entry.set("ltoken_key", config.ltokenKey);
        // The proxy host, port and user are not secret and are stored plainly so
        // a bot keeps its address across restarts. The password is not: it goes
        // to SecureStorage under its own key, the same way the bot's grow id
        // password does.
        entry.set("proxy_host", config.proxyHost);
        entry.set("proxy_from_pool", config.proxyFromPool);
        entry.set("proxy_port", static_cast<int64_t>(config.proxyPort));
        entry.set("proxy_user", config.proxyUser);
        // Pacing is per bot: a user who needs one bot slower must not have to
        // slow the rest of the fleet down.
        entry.set("pacing", ActionPacer::toJson(config.pacing));
        // Chat spammer content is per bot: the lines are the user's text, and a
        // global key would broadcast one bot's lines onto every other bot.
        // Whether it is running is not stored — opening the app must not start a
        // spam loop, the same reason `bots.auto_start` defaults to false.
        {
            core::JsonValue spam = core::JsonValue::object();
            spam.set("interval_ms", static_cast<int64_t>(config.chatSpam.intervalMs));
            spam.set("random_interval", config.chatSpam.randomInterval);
            core::JsonValue lines = core::JsonValue::array();
            for (const std::string& line : config.chatSpam.messages) {
                lines.push(line);
            }
            spam.set("messages", std::move(lines));
            entry.set("chat_spam", std::move(spam));
        }
        // Auto-collect radius in tiles, and the place-and-break cell mask.
        // Both are stored plainly: neither is a credential.
        entry.set("collect_range_tiles", static_cast<int64_t>(config.collectRangeTiles));
        // The AutoFarm switches. One object so the three travel together and a
        // fourth is additive; whether the farm is *running* is not stored, the
        // same rule as the chat spammer.
        {
            core::JsonValue farm = core::JsonValue::object();
            farm.set("auto_collect", config.autoFarm.autoCollect);
            farm.set("ignore_gems", config.autoFarm.ignoreGems);
            farm.set("ignore_essences", config.autoFarm.ignoreEssences);
            core::JsonValue blacklist = core::JsonValue::array();
            for (const uint16_t id : config.autoFarm.itemBlacklist) {
                blacklist.push(static_cast<int64_t>(id));
            }
            farm.set("collect_blacklist", std::move(blacklist));
            entry.set("auto_farm", std::move(farm));
        }
        // Auto-fishing: the bait to throw and the water tile to throw it at.
        // Whether the task is *running* is session state, the same rule as the
        // farm and the chat spammer.
        {
            core::JsonValue fish = core::JsonValue::object();
            fish.set("bait_item", static_cast<int64_t>(config.autoFish.baitItem));
            fish.set("fishing_rod_item", static_cast<int64_t>(config.autoFish.fishingRodItem));
            fish.set("tile_x", static_cast<int64_t>(config.autoFish.tileX));
            fish.set("tile_y", static_cast<int64_t>(config.autoFish.tileY));
            fish.set("keep_item", static_cast<int64_t>(config.autoFish.keepItem));
            fish.set("storage_world", config.autoFish.storageWorld);
            fish.set("stand_x", static_cast<int64_t>(config.autoFish.standX));
            fish.set("stand_y", static_cast<int64_t>(config.autoFish.standY));
            entry.set("auto_fish", std::move(fish));
        }
        {
            const auto& settings = config.autoGeiger;
            core::JsonValue geiger = core::JsonValue::object();
            geiger.set("hunt_world", settings.huntWorld);
            geiger.set("pickup_world", settings.pickupWorld);
            geiger.set("loot_world", settings.lootWorld);
            geiger.set("loot_item_ids", settings.lootItemIds);
            geiger.set("recharge_minutes", settings.rechargeMinutes);
            entry.set("auto_geiger", std::move(geiger));
        }
        {
            const auto& settings = config.autoGhost;
            core::JsonValue ghost = core::JsonValue::object();
            ghost.set("world", settings.world);
            ghost.set("target_count", settings.targetCount);
            ghost.set("max_misses", settings.maxMisses);
            ghost.set("shot_interval_ms", settings.shotIntervalMs);
            ghost.set("idle_timeout_seconds", settings.idleTimeoutSeconds);
            ghost.set("pickup_world", settings.pickupWorld);
            ghost.set("storage_world", settings.storageWorld);
            entry.set("auto_ghost", std::move(ghost));
        }
        // A 9-bit mask replaced the single-cell `place_break_x`/`place_break_y`
        // pair (and before that the one-number `place_break_up_tiles`). Both old
        // keys are still read on load so a bots.json written before this change
        // keeps its bot instead of resetting the selection.
        entry.set("place_break_mask", static_cast<int64_t>(config.placeBreakMask));
    entry.set("place_break_mask_version", static_cast<int64_t>(config.placeBreakMaskVersion));
    entry.set("dig_through_blocks", config.digThroughBlocks);
        // The block the place-and-break task puts on those cells, by item id.
        // Beside the mask because the two are one setting: a shape and what to
        // farm on it.
        entry.set("place_break_item", static_cast<int64_t>(config.placeBreakItem));
        entry.set("place_break_punch", config.placeBreakPunch);
        entry.set("place_break_place", config.placeBreakPlace);
        entry.set("chat_owner", config.chatOwner);
        entry.set("pnb_punch_ms", static_cast<int64_t>(config.pnbPunchMs));
        entry.set("pnb_place_ms", static_cast<int64_t>(config.pnbPlaceMs));
        // Auto-buy world lock: one switch, one gem floor and two warp targets.
        // Plain values, not credentials. An empty vending world means the
        // preset refuses; an empty drop world means drop where it was bought.
        entry.set("auto_buy_wl", config.autoBuyWl);
        entry.set("auto_buy_wl_gems", static_cast<int64_t>(config.autoBuyWlGems));
        entry.set("auto_buy_wl_vending_world", config.autoBuyWlVendingWorld);
        entry.set("auto_buy_wl_drop", config.autoBuyWlDrop);

        core::JsonValue autoBuyPack = core::JsonValue::object();
        autoBuyPack.set("enabled", config.autoBuyPack.enabled);
        autoBuyPack.set("pack", std::string(
            BotConfig::AutoBuyPackSettings::packStoreId(config.autoBuyPack.pack)));
        autoBuyPack.set("gems_limit", config.autoBuyPack.gemsLimit);
        autoBuyPack.set("storage_world", config.autoBuyPack.storageWorld);
        entry.set("auto_buy_pack", std::move(autoBuyPack));

        core::JsonValue autoWear = core::JsonValue::object();
        autoWear.set("enabled", config.autoWear.enabled);
        autoWear.set("item_id", static_cast<int64_t>(config.autoWear.itemId));
        autoWear.set("storage_world", config.autoWear.storageWorld);
        entry.set("auto_wear", std::move(autoWear));

        core::JsonValue cooking = core::JsonValue::object();
        cooking.set("recipe", config.cooking.recipe);
        cooking.set("heat", config.cooking.heat);
        cooking.set("seasoning", config.cooking.seasoning);
        cooking.set("repeat", config.cooking.repeat);
        cooking.set("max_cycles", config.cooking.maxCycles);
        cooking.set("output_world", config.cooking.outputWorld);
        cooking.set("world", config.cooking.world);
        cooking.set("storage_world", config.cooking.storageWorld);
        cooking.set("cook_x", config.cooking.cookX);
        cooking.set("cook_y", config.cooking.cookY);
        auto ovens = core::JsonValue::array();
        for (const auto& [x, y] : config.cooking.ovens) {
            auto oven = core::JsonValue::object();
            oven.set("x", x);
            oven.set("y", y);
            ovens.push(std::move(oven));
        }
        cooking.set("ovens", std::move(ovens));
        entry.set("cooking", std::move(cooking));
        // The auto-warp-loop world list. An array because the order is the
        // rotation order and the names are the user's own.
        {
            core::JsonValue worlds = core::JsonValue::array();
            for (const std::string& name : config.rotationWorlds) {
                worlds.push(name);
            }
            entry.set("rotation_worlds", std::move(worlds));
        }
        entry.set("rotation_home_world", config.rotationHomeWorld);
        entry.set("rotation_seed_storage_world", config.rotationSeedStorageWorld);
        entry.set("rotation_block_id", static_cast<int64_t>(config.rotationBlockId));
        entry.set("rotation_seed_id", static_cast<int64_t>(config.rotationSeedId));
        entry.set("rotation_farm_seconds", static_cast<int64_t>(config.rotationFarmSeconds));
        entry.set("rotation_home_seconds", static_cast<int64_t>(config.rotationHomeSeconds));
        entry.set("rotation_seed_drop_amount", static_cast<int64_t>(config.rotationSeedDropAmount));
        entry.set("rotation_seed_storage_threshold", static_cast<int64_t>(config.rotationSeedStorageThreshold));
        entry.set("rotation_rest_seconds", static_cast<int64_t>(config.rotationRestSeconds));
        entry.set("rotation_gem_limit", static_cast<int64_t>(config.rotationGemLimit));
        entry.set("rotation_ignore_plant", config.rotationIgnorePlant);
        entry.set("rotation_pnb_in_home", config.rotationPnbInHome);
        const auto& factory = config.factory;
        core::JsonValue factoryJson = core::JsonValue::object();
        factoryJson.set("world", factory.world);
        factoryJson.set("storage", factory.storage);
        factoryJson.set("seed", static_cast<int64_t>(factory.seed));
        factoryJson.set("left", factory.left);
        factoryJson.set("right", factory.right);
        factoryJson.set("floor_y", factory.floorY);
        factoryJson.set("break_x", factory.breakX);
        factoryJson.set("break_y", factory.breakY);
        factoryJson.set("grinder_x", factory.grinderX);
        factoryJson.set("grinder_y", factory.grinderY);
        factoryJson.set("drop_x", factory.dropX);
        factoryJson.set("drop_y", factory.dropY);
        factoryJson.set("threshold", static_cast<int64_t>(factory.threshold));
        entry.set("factory", std::move(factoryJson));
        const auto& plantHarvest = config.plantHarvest;
        core::JsonValue plantHarvestJson = core::JsonValue::object();
        core::JsonValue farmWorlds = core::JsonValue::array();
        for (const auto& farm : plantHarvest.farms) farmWorlds.push(farm);
        plantHarvestJson.set("farms", std::move(farmWorlds));
        plantHarvestJson.set("storage", plantHarvest.storage);
        plantHarvestJson.set("seed", static_cast<int64_t>(plantHarvest.seed));
        plantHarvestJson.set("splice", plantHarvest.splice);
        plantHarvestJson.set("splice_seed", static_cast<int64_t>(plantHarvest.spliceSeed));
        entry.set("plant_harvest", std::move(plantHarvestJson));
        const auto& malady = config.malady;
        core::JsonValue maladyJson = core::JsonValue::object();
        maladyJson.set("target", malady.target);
        maladyJson.set("world", malady.world);
        maladyJson.set("chat", malady.chat);
        maladyJson.set("x", malady.x);
        maladyJson.set("y", malady.y);
        maladyJson.set("other_x", malady.otherX);
        maladyJson.set("other_y", malady.otherY);
        entry.set("malady", std::move(maladyJson));
        // Which frames the bot's own wire view keeps. One object so the five
        // gates travel together and a sixth is additive; a missing object means
        // every gate keeps its default.
        {
            core::JsonValue wire = core::JsonValue::object();
            wire.set("variant_list", config.packetLog.variantList);
            wire.set("generic_text", config.packetLog.genericText);
            wire.set("game_message", config.packetLog.gameMessage);
            wire.set("update_packet", config.packetLog.updatePacket);
            wire.set("track_packet", config.packetLog.trackPacket);
            entry.set("wire_log", std::move(wire));
        }
        entry.set("proxy_credential_key", config.proxyHost.empty()
                                             ? std::string()
                                             : ("proxy." + (config.credentialKey.empty()
                                                                ? config.name
                                                                : config.credentialKey)));
        // The device identity this bot presents to the web handshake. Plain
        // values, not a credential: the client owns them, and the server only
        // compares them. Written so the *same* bot looks like the same machine
        // at its next login instead of a new one every session.
        entry.set("client_rid", config.clientRid);
        entry.set("client_mac", config.clientMac);
        entry.set("client_wk", config.clientWk);
        entry.set("client_protocol", static_cast<int64_t>(config.clientProtocol));
        entry.set("client_platform", static_cast<int64_t>(config.clientPlatform));
        entries.push_back(std::move(entry));
    }
    core::JsonValue root = core::JsonValue::object();
    root.set("bots", core::JsonValue::array(std::move(entries)));

    const core::Storage storage(core::Storage::defaultRoot());
    static_cast<void>(storage.ensureLayout());
    return storage.writeJson(storage.path("bots/bots.json"), root);
}

core::Status BotManager::load() {
    const core::Storage storage(core::Storage::defaultRoot());
    const std::string path = storage.path("bots/bots.json");
    if (!storage.exists(path)) {
        return Status::ok(); // nothing saved yet
    }
    Result<core::JsonValue> document = storage.readJson(path);
    if (document.hasError()) {
        return document.error();
    }
    const core::JsonValue& entries = document.value()["bots"];
    if (!entries.isArray()) {
        return Error(ErrorCode::CONFIG_LOAD_FAILED, "bot file has no 'bots' array").with("path", path);
    }

    bool identitiesMissing = false;
    bool staleProxyRemoved = false;
    const auto proxyEntries = proxyPool_.entries();
    for (const core::JsonValue& entry : entries.asArray()) {
        BotConfig config;
        config.name = entry.getString("name", "");
        config.username = entry.getString("username", "");
        config.world = entry.getString("world", "FARM");
        config.scriptName = entry.getString("script", "");
        config.serverOverride = entry.getString("server_override", "");
        config.credentialKey = entry.getString("credential_key", "");
        config.ltokenKey = entry.getString("ltoken_key", "");
        // A bots.json written before this existed has none of the three, and the
        // bot keeps the old behaviour (a fresh identity per login) until `create`
        // fills them; the identity generated there is saved by the migration pass
        // at the end of this loop.
        config.clientRid = entry.getString("client_rid", "");
        config.clientMac = entry.getString("client_mac", "");
        config.clientWk = entry.getString("client_wk", "");
        const auto clientProtocol = entry.getInt("client_protocol", 0);
        if (clientProtocol > 0 && clientProtocol <= std::numeric_limits<int32_t>::max()) {
            config.clientProtocol = static_cast<uint32_t>(clientProtocol);
        }
        const auto clientPlatform = entry.getInt("client_platform", 0);
        if (clientPlatform >= 0 && clientPlatform <= static_cast<int64_t>(ClientPlatform::MacOs)) {
            config.clientPlatform = static_cast<ClientPlatform>(clientPlatform);
        }
        if (config.clientRid.empty() || config.clientMac.empty() || config.clientWk.empty()) {
            identitiesMissing = true;
        }
        config.proxyHost = entry.getString("proxy_host", "");
        config.proxyFromPool = entry.getBool("proxy_from_pool", false);
        config.proxyPort = static_cast<uint16_t>(entry.getInt("proxy_port", 0));
        config.proxyUser = entry.getString("proxy_user", "");
        const bool staleProxy = config.proxyFromPool &&
            std::none_of(proxyEntries.begin(), proxyEntries.end(), [&](const ProxyEntry& proxy) {
                return proxy.host == config.proxyHost && proxy.port == config.proxyPort &&
                       proxy.user == config.proxyUser;
            });
        if (staleProxy && !proxyEntries.empty()) {
            config.proxyHost.clear();
            config.proxyPort = 0;
            config.proxyUser.clear();
            config.proxyFromPool = false;
            staleProxyRemoved = true;
        }
        config.autoReconnect = entry.getBool("auto_reconnect", true);
        config.autoReconnectRandomDelay = entry.getBool("auto_reconnect_random_delay", false);
        config.autoReconnectWorld = entry.getString("auto_reconnect_world", "");
        const auto loadActivity = [](const core::JsonValue& value) {
            BotConfig::ActivitySettings settings;
            settings.actionDelayMs = static_cast<uint32_t>(std::clamp<int64_t>(value.getInt("action_delay_ms", 1200), 200, 10000));
            settings.timeoutMs = static_cast<uint32_t>(std::clamp<int64_t>(value.getInt("timeout_ms", 10000), 3000, 60000));
            settings.maxTurns = static_cast<uint32_t>(std::clamp<int64_t>(value.getInt("max_turns", 128), 1, 1000));
            settings.maxConsecutiveFailures = static_cast<uint32_t>(std::clamp<int64_t>(value.getInt("max_consecutive_failures", 3), 1, 20));
            settings.maxNoProgress = static_cast<uint32_t>(std::clamp<int64_t>(value.getInt("max_no_progress", 4), 1, 20));
            settings.minimumToolStock = static_cast<uint32_t>(std::clamp<int64_t>(value.getInt("minimum_tool_stock", 1), 1, 200));
            return settings;
        };
        config.surgeryActivity = loadActivity(entry["surgery_activity"]);
        config.crimeActivity = loadActivity(entry["crime_activity"]);
        config.autoReconnectDelaySeconds = static_cast<uint32_t>(std::clamp<int64_t>(
            entry.getInt("auto_reconnect_delay_seconds", 10), 5, 300));
        config.startPaused = entry.getBool("start_paused", false);
        config.maxPingMs = static_cast<uint32_t>(std::clamp<int64_t>(
            entry.getInt("max_ping_ms", 0), 0, 60000));
        config.autoLeaveOnMod = entry.getBool("auto_leave_on_mod", false);
        config.autoDisconnectModThreshold = static_cast<uint32_t>(std::clamp<int64_t>(
            entry.getInt("auto_disconnect_mod_threshold", 0), 0, 64));
        config.autoTutorial = entry.getBool("auto_tutorial", false);
        config.autoAcceptLockAccess = entry.getBool("auto_accept_lock_access", false);
        config.autoEnterPortal = entry.getBool("auto_enter_portal", false);
        config.pacing = ActionPacer::settingsFromJson(entry["pacing"]);
        // The chat spammer. A missing object keeps the defaults, so an old
        // bots.json loads unchanged; the interval is clamped because a hand-edited
        // zero would otherwise mean "every tick".
        if (const core::JsonValue& spam = entry["chat_spam"]; spam.isObject()) {
            const int64_t interval =
                spam.getInt("interval_ms", static_cast<int64_t>(config.chatSpam.intervalMs));
            config.chatSpam.intervalMs = static_cast<uint32_t>(std::clamp<int64_t>(interval, 500, 60000));
            config.chatSpam.randomInterval = spam.getBool("random_interval", false);
            config.chatSpam.messages.clear();
            if (const core::JsonValue& lines = spam["messages"]; lines.isArray()) {
                for (const core::JsonValue& line : lines.asArray()) {
                    std::string text = line.asString();
                    // 200 is `Bot::say`'s own ceiling; a longer line would be
                    // refused at send time, so it is not worth keeping.
                    if (!text.empty() && text.size() <= 200) {
                        config.chatSpam.messages.push_back(std::move(text));
                    }
                }
            }
        }
        config.collectRangeTiles = static_cast<int32_t>(std::clamp<int64_t>(
            entry.getInt("collect_range_tiles", 5), 1, BotConfig::kMaxCollectRangeTiles));
        // The AutoFarm switches. A missing object keeps the defaults (collect
        // gems and essences, no auto-collect), so every bots.json written
        // before this existed loads unchanged.
        if (const core::JsonValue& farm = entry["auto_farm"]; farm.isObject()) {
            config.autoFarm.autoCollect = farm.getBool("auto_collect", false);
            config.autoFarm.ignoreGems = farm.getBool("ignore_gems", false);
            config.autoFarm.ignoreEssences = farm.getBool("ignore_essences", false);
            if (const core::JsonValue& blacklist = farm["collect_blacklist"]; blacklist.isArray()) {
                for (const core::JsonValue& id : blacklist.asArray()) {
                    const int64_t value = id.asInt(-1);
                    if (value > 0 && value <= 65535) {
                        config.autoFarm.itemBlacklist.push_back(static_cast<uint16_t>(value));
                    }
                }
            }
        }
        // Auto-fishing. A missing object leaves the task unconfigured (-1 tile,
        // no bait), which is what makes the preset say what it needs instead of
        // fishing at a tile nobody chose.
        if (const core::JsonValue& fish = entry["auto_fish"]; fish.isObject()) {
            const int64_t bait = fish.getInt("bait_item", 0);
            config.autoFish.baitItem =
                (bait > 0 && bait <= 0xFFFF) ? static_cast<uint16_t>(bait) : 0;
            const int64_t rod = fish.getInt("fishing_rod_item", 0);
            config.autoFish.fishingRodItem =
                (rod > 0 && rod <= 0xFFFF) ? static_cast<uint16_t>(rod) : 0;
            config.autoFish.tileX = static_cast<int32_t>(fish.getInt("tile_x", -1));
            config.autoFish.tileY = static_cast<int32_t>(fish.getInt("tile_y", -1));
            config.autoFish.keepItem = static_cast<uint16_t>(
                std::clamp<int64_t>(fish.getInt("keep_item", 0), 0, UINT16_MAX));
            config.autoFish.storageWorld = fish.getString("storage_world");
            config.autoFish.standX = static_cast<int32_t>(
                std::clamp<int64_t>(fish.getInt("stand_x", -1), -1, game::kMaxDimension - 1));
            config.autoFish.standY = static_cast<int32_t>(
                std::clamp<int64_t>(fish.getInt("stand_y", -1), -1, game::kMaxDimension - 1));
        }
        if (const auto& geiger = entry["auto_geiger"]; geiger.isObject()) {
            auto& settings = config.autoGeiger;
            settings.huntWorld = geiger.getString("hunt_world", "");
            settings.pickupWorld = geiger.getString("pickup_world", "");
            settings.lootWorld = geiger.getString("loot_world", "");
            settings.lootItemIds = geiger.getString("loot_item_ids", "");
            settings.rechargeMinutes = static_cast<int32_t>(
                std::clamp<int64_t>(geiger.getInt("recharge_minutes", 30), 1, 60));
        }
        if (const auto& ghost = entry["auto_ghost"]; ghost.isObject()) {
            auto& settings = config.autoGhost;
            settings.world = ghost.getString("world", "");
            settings.targetCount = static_cast<int32_t>(std::clamp<int64_t>(ghost.getInt("target_count", 0), 0, 100000));
            settings.maxMisses = static_cast<int32_t>(std::clamp<int64_t>(ghost.getInt("max_misses", 5), 1, 100));
            settings.shotIntervalMs = static_cast<int32_t>(std::clamp<int64_t>(ghost.getInt("shot_interval_ms", 250), 150, 2000));
            settings.idleTimeoutSeconds = static_cast<int32_t>(std::clamp<int64_t>(ghost.getInt("idle_timeout_seconds", 120), 10, 3600));
            settings.pickupWorld = ghost.getString("pickup_world", "");
            settings.storageWorld = ghost.getString("storage_world", "");
        }
        // The auto-warp-loop world list. Missing means empty, which is not an
        // error: the preset then says how many worlds it needs instead of the bot
        // failing to load.
        const auto plantHarvestJson = entry["plant_harvest"];
        if (plantHarvestJson.isObject()) {
            auto& plan = config.plantHarvest;
            const auto& farms = plantHarvestJson["farms"];
            if (farms.isArray()) {
                for (const auto& farm : farms.asArray()) {
                    if (farm.isString()) plan.farms.push_back(farm.asString());
                }
            } else if (auto farm = plantHarvestJson.getString("farm", ""); !farm.empty()) {
                plan.farms.push_back(std::move(farm));
            }
            plan.storage = plantHarvestJson.getString("storage", "");
            plan.seed = static_cast<uint16_t>(std::clamp<int64_t>(
                plantHarvestJson.getInt("seed", 0), 0, 65535));
            plan.splice = plantHarvestJson.getBool("splice", false);
            plan.spliceSeed = static_cast<uint16_t>(std::clamp<int64_t>(
                plantHarvestJson.getInt("splice_seed", 0), 0, 65535));
        }
        const auto factoryJson = entry["factory"];
        if (factoryJson.isObject()) {
            auto& factory = config.factory;
            factory.world = factoryJson.getString("world", "");
            factory.storage = factoryJson.getString("storage", "");
            factory.seed = static_cast<uint16_t>(std::clamp<int64_t>(factoryJson.getInt("seed", 0), 0, 65535));
            const auto coord = [&factoryJson](const char* key, int fallback = 0) {
                return static_cast<int32_t>(std::clamp<int64_t>(factoryJson.getInt(key, fallback), 0, 65535));
            };
            factory.left = coord("left");
            factory.right = coord("right");
            factory.floorY = coord("floor_y", 1);
            factory.breakX = coord("break_x");
            factory.breakY = coord("break_y");
            factory.grinderX = coord("grinder_x");
            factory.grinderY = coord("grinder_y");
            factory.dropX = coord("drop_x");
            factory.dropY = coord("drop_y");
            factory.threshold = static_cast<uint32_t>(std::clamp<int64_t>(factoryJson.getInt("threshold", 180), 180, 200));
        }
        const auto& maladyJson = entry["malady"];
        if (maladyJson.isObject()) {
            auto& malady = config.malady;
            malady.target = static_cast<int>(std::clamp<int64_t>(maladyJson.getInt("target", 0), 0, 10));
            malady.world = maladyJson.getString("world", "");
            malady.chat = maladyJson.getString("chat", "");
            const auto coord = [&maladyJson](const char* key, int fallback = 0) {
                return static_cast<int32_t>(std::clamp<int64_t>(maladyJson.getInt(key, fallback), 0, 65535));
            };
            malady.x = coord("x");
            malady.y = coord("y");
            malady.otherX = coord("other_x", 1);
            malady.otherY = coord("other_y");
        }
        config.rotationWorlds.clear();
        config.rotationHomeWorld = entry.getString("rotation_home_world", "");
        config.rotationSeedStorageWorld = entry.getString("rotation_seed_storage_world", "");
        config.rotationBlockId = static_cast<uint16_t>(std::clamp<int64_t>(
            entry.getInt("rotation_block_id", 0), 0, 65535));
        config.rotationSeedId = static_cast<uint16_t>(std::clamp<int64_t>(
            entry.getInt("rotation_seed_id", 0), 0, 65535));
        config.rotationFarmSeconds = static_cast<uint32_t>(std::clamp<int64_t>(
            entry.getInt("rotation_farm_seconds", 120), 30, 3600));
        config.rotationHomeSeconds = static_cast<uint32_t>(std::clamp<int64_t>(
            entry.getInt("rotation_home_seconds", 30), 10, 3600));
        config.rotationSeedDropAmount = static_cast<uint32_t>(std::clamp<int64_t>(
            entry.getInt("rotation_seed_drop_amount", 100), 1, 200));
        config.rotationSeedStorageThreshold = static_cast<uint32_t>(std::clamp<int64_t>(
            entry.getInt("rotation_seed_storage_threshold", 0), 0, 200));
        config.rotationRestSeconds = static_cast<uint32_t>(std::clamp<int64_t>(
            entry.getInt("rotation_rest_seconds", 0), 0, 3600));
        config.rotationGemLimit = static_cast<uint32_t>(std::clamp<int64_t>(
            entry.getInt("rotation_gem_limit", 0), 0, 1000000000));
        config.rotationIgnorePlant = entry.getBool("rotation_ignore_plant", false);
        config.rotationPnbInHome = entry.getBool("rotation_pnb_in_home", true);
        if (const core::JsonValue& worlds = entry["rotation_worlds"]; worlds.isArray()) {
            for (const core::JsonValue& name : worlds.asArray()) {
                const std::string text = name.asString();
                if (!text.empty()) {
                    config.rotationWorlds.push_back(text);
                }
            }
        }
        // The wire gates. A missing object leaves every default in place, so a
        // bots.json written before this existed loads unchanged.
        if (const core::JsonValue& wire = entry["wire_log"]; wire.isObject()) {
            config.packetLog.variantList = wire.getBool("variant_list", true);
            config.packetLog.genericText = wire.getBool("generic_text", true);
            config.packetLog.gameMessage = wire.getBool("game_message", true);
            config.packetLog.updatePacket = wire.getBool("update_packet", true);
            config.packetLog.trackPacket = wire.getBool("track_packet", true);
        }
        // The mask. Older files carry either a single cell (`place_break_x`/`_y`)
        // or the older still one-number `place_break_up_tiles` reach; both map to
        // one bit so an existing bot lands on a sensible selection rather than an
        // empty grid. A new file's key wins when present.
        //
        // The grid grew from 3x3 to 5x5 on 2026-11-10, and the bit numbers
        // moved with it: the old bit 0 was the tile directly above the bot and
        // is now two rows above. A file written before the change is therefore
        // moved over bit by bit, or the bot would farm a different row than the
        // one its owner picked.
        const int64_t storedMask = entry.getInt("place_break_mask", 0);
        const int64_t maskVersion = entry.getInt("place_break_mask_version", 0);
        uint32_t mask = 0;
        if (maskVersion >= 1) {
            mask = static_cast<uint32_t>(storedMask) & BotConfig::kPlaceBreakMaskBits;
        } else if (entry.contains("place_break_mask")) {
            mask = migratePlaceBreakMask3x3(static_cast<uint16_t>(storedMask));
        } else if (entry.contains("place_break_x") || entry.contains("place_break_y")) {
            const int32_t x = std::clamp(static_cast<int32_t>(entry.getInt("place_break_x", 1)), 0, 2);
            const int32_t y = std::clamp(static_cast<int32_t>(entry.getInt("place_break_y", 1)), 0, 2);
            mask = migratePlaceBreakMask3x3(static_cast<uint16_t>(1u << (y * 3 + x)));
        } else {
            const int32_t oldReach = std::clamp(static_cast<int32_t>(entry.getInt("place_break_up_tiles", 1)), 0, 2);
            mask = migratePlaceBreakMask3x3(static_cast<uint16_t>(1u << ((2 - oldReach) * 3 + 1)));
        }
        config.placeBreakMask = mask;
        config.placeBreakMaskVersion = 1;
        // Whether a click may break the block in the way. Off unless the file
        // says otherwise: a bot that hammers a tile the server refuses to
        // break looks like an attack to the anti-cheat.
        config.digThroughBlocks = entry.getBool("dig_through_blocks", false);
        // The block id. Zero when the file predates it or the user has not
        // chosen one, and the task refuses that rather than guessing an id.
        config.placeBreakItem = static_cast<uint16_t>(
            std::clamp<int64_t>(entry.getInt("place_break_item", 0), 0, 0xFFFF));
        const auto& pnbPunch = entry["place_break_punch"];
        const auto& pnbPlace = entry["place_break_place"];
        if (pnbPunch.isBool() || pnbPlace.isBool()) {
            config.placeBreakPunch = pnbPunch.isBool() ? pnbPunch.asBool() : true;
            config.placeBreakPlace = pnbPlace.isBool() ? pnbPlace.asBool() : true;
        } else if (entry.getBool("place_break_punch_only", false)) {
            // A profile written before the two switches existed: punch-only was
            // the whole of it.
            config.placeBreakPunch = true;
            config.placeBreakPlace = false;
        }
        config.chatOwner = entry.getString("chat_owner", "");
        config.pnbPunchMs = static_cast<uint32_t>(
            std::clamp<int64_t>(entry.getInt("pnb_punch_ms", 110), 10, 60000));
        config.pnbPlaceMs = static_cast<uint32_t>(
            std::clamp<int64_t>(entry.getInt("pnb_place_ms", 110), 10, 60000));
        // Auto-buy world lock. A missing key keeps the defaults (off, 2000
        // gems, no worlds), so every bots.json written before this existed
        // loads unchanged and the preset refuses for lack of a vending world.
        config.autoBuyWl = entry.getBool("auto_buy_wl", false);
        config.autoBuyWlGems = static_cast<uint64_t>(
            std::max<int64_t>(0, entry.getInt("auto_buy_wl_gems", 2000)));
        config.autoBuyWlVendingWorld = entry.getString("auto_buy_wl_vending_world", "");
        config.autoBuyWlDrop = entry.getString("auto_buy_wl_drop", "");

        if (const auto& cooking = entry["cooking"]; cooking.isObject()) {
            config.cooking.recipe = cooking.getString("recipe");
            config.cooking.heat = static_cast<int>(std::clamp<int64_t>(cooking.getInt("heat", 1), 1, 3));
            config.cooking.seasoning = cooking.getBool("seasoning", true);
            config.cooking.repeat = cooking.getBool("repeat", false);
            config.cooking.maxCycles = static_cast<uint32_t>(
                std::clamp<int64_t>(cooking.getInt("max_cycles", 0), 0, INT32_MAX));
            config.cooking.world = cooking.getString("world");
            config.cooking.storageWorld = cooking.getString("storage_world");
            config.cooking.outputWorld = cooking.getString("output_world");
            config.cooking.cookX = static_cast<int32_t>(
                std::clamp<int64_t>(cooking.getInt("cook_x", -1), -1, game::kMaxDimension - 1));
            config.cooking.cookY = static_cast<int32_t>(
                std::clamp<int64_t>(cooking.getInt("cook_y", -1), -1, game::kMaxDimension - 1));
            for (const auto& oven : cooking["ovens"].asArray()) {
                if (config.cooking.ovens.size() >= BotConfig::CookingSettings::kMaxOvens) break;
                const auto x = oven.getInt("x", -1);
                const auto y = oven.getInt("y", -1);
                if (x < 0 || y < 0 || x >= game::kMaxDimension || y >= game::kMaxDimension) continue;
                const auto position = std::pair{static_cast<int32_t>(x), static_cast<int32_t>(y)};
                if (std::ranges::find(config.cooking.ovens, position) == config.cooking.ovens.end())
                    config.cooking.ovens.push_back(position);
            }
        }
        if (const auto& pack = entry["auto_buy_pack"]; pack.isObject()) {
            using PackSettings = BotConfig::AutoBuyPackSettings;
            config.autoBuyPack.enabled = pack.getBool("enabled", false);
            config.autoBuyPack.pack = PackSettings::packFromStoreId(pack.getString("pack", "world_lock"));
            const int minimumGems = PackSettings::packInfo(config.autoBuyPack.pack).price;
            config.autoBuyPack.gemsLimit = static_cast<int>(std::clamp<int64_t>(
                pack.getInt("gems_limit", minimumGems), minimumGems, std::numeric_limits<int>::max()));
            config.autoBuyPack.storageWorld = pack.getString("storage_world", "");
        }
        if (const auto& wear = entry["auto_wear"]; wear.isObject()) {
            config.autoWear.enabled = wear.getBool("enabled", false);
            config.autoWear.itemId = static_cast<uint32_t>(std::clamp<int64_t>(
                wear.getInt("item_id", 0), 0, 0xFFFF));
            config.autoWear.storageWorld = wear.getString("storage_world", "");
        }

        // The proxy password lives in SecureStorage under its own key, so it is
        // never in bots.json. A missing entry is not an error: a bot with a proxy
        // that needs no password, or one whose store was cleared, still loads and
        // simply fails authentication at connect time with a message saying so.
        const std::string proxyKey = entry.getString("proxy_credential_key", "");
        if (config.hasProxy() && !proxyKey.empty() && secureStorage_ != nullptr) {
            Result<std::string> proxyPassword = secureStorage_->load(proxyKey);
            if (!proxyPassword.hasError()) {
                config.proxyPassword = proxyPassword.value();
            } else {
                LUM_WARN(kSubsystem,
                         "bot '%s' has a proxy but no stored proxy password; it will fail to "
                         "authenticate until one is entered",
                         config.name.c_str());
            }
        }

        Result<uint32_t> created = create(config);
        if (created.hasError()) {
            LUM_WARN(kSubsystem, "skipping stored bot '%s': %s", config.name.c_str(),
                     created.error().toString().c_str());
        }
    }
    if (identitiesMissing || staleProxyRemoved) {
        // `create` generated the missing identities; write them once so the next
        // launch reuses them instead of minting a new set per start. A failure is
        // not fatal: the bots still run, they just keep the old behaviour.
        const core::Status saved = save();
        if (!saved.isOk()) {
            LUM_WARN(kSubsystem, "updated bot profiles could not be saved: %s",
                     saved.error().toString().c_str());
        }
    }
    return Status::ok();
}

} // namespace zephyr::bot
