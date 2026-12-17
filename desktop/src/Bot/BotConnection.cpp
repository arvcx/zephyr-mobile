#include "Bot/BotConnection.hpp"

#include <algorithm>
#include <cctype>
#include <array>
#include <cstdarg>
#include <exception>
#include <mutex>
#include <string_view>
#include <vector>

#include "Bot/Bot.hpp"
#include "Bot/BotEvents.hpp"
#include "Bot/GrowtopiaAuthenticator.hpp"
#include "Bot/LoginGate.hpp"
#include "Bot/ProviderToken.hpp"
#include "Core/Logger.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"
#include "Game/Net/ClientIdentityProfile.hpp"
#include "Network/ENetEventWrapper.hpp"
#include "Network/Socks5.hpp"
#include "Protocol/GameUpdatePacket.hpp"
#include "Protocol/Serialization.hpp"
#include "Protocol/VariantList.hpp"

namespace zephyr::bot {

namespace {

constexpr const char* kSubsystem = "bot.connection";
constexpr size_t kMaxPendingWrite = 8u * 1024u * 1024u;
/// Frames kept from the login phase for the reactor to dispatch. The login
/// window sees a handful at most (the bag, a spawn, a State); the cap only
/// exists so a misbehaving server cannot grow the buffer without bound.
constexpr size_t kMaxLoginBacklog = 64;

/// Every connection whose reactor is running, for the crash path only. A plain
/// vector behind its own mutex: the connect/stop paths touch it once per
/// session, and the crash handler takes it with try_lock.
std::mutex g_liveMutex;
std::vector<BotConnection*> g_liveConnections;
std::mutex g_versionProbeMutex;

void registerLive(BotConnection* connection) {
    const std::lock_guard lock(g_liveMutex);
    if (std::find(g_liveConnections.begin(), g_liveConnections.end(), connection) ==
        g_liveConnections.end()) {
        g_liveConnections.push_back(connection);
    }
}

void unregisterLive(BotConnection* connection) {
    const std::lock_guard lock(g_liveMutex);
    g_liveConnections.erase(
        std::remove(g_liveConnections.begin(), g_liveConnections.end(), connection),
        g_liveConnections.end());
}

} // namespace

LoginGate& sharedLoginGate() {
    // Function-local static so the gate's construction order does not matter:
    // a bot can be created from a test before anything else in the engine has
    // been touched, and a namespace-scope object would be initialised on first
    // pass in a way that is easy to get wrong from a static initialiser.
    static LoginGate gate;
    return gate;
}

namespace {

/// Holds one login-gate turn for the length of a `connect()` attempt and hands
/// the outcome back on every exit path, early returns included.
///
/// `acquire()` sets the gate busy and only `report()` clears it, so a path that
/// returns without reporting leaves every later login waiting forever on a turn
/// that can never come back. Only the password branch used to report, and the
/// provider and ltoken branches each return from their own body -- so one token
/// or Google login (success or failure) was enough to strand the gate, and with
/// it every later Start.
class LoginGateTurn {
public:
    LoginGateTurn(game::LoginFailure& failure, std::string lane)
        : failure_(failure), lane_(std::move(lane)) {}
    ~LoginGateTurn() { sharedLoginGate().report(lane_, failure_); }
    LoginGateTurn(const LoginGateTurn&) = delete;
    LoginGateTurn& operator=(const LoginGateTurn&) = delete;
    LoginGateTurn(LoginGateTurn&&) = delete;
    LoginGateTurn& operator=(LoginGateTurn&&) = delete;

private:
    game::LoginFailure& failure_;
    std::string lane_;
};

/// The gate lane this session logs in through: its proxy's exit address, or
/// the shared "direct" lane when there is no proxy. Bots behind different
/// proxies race in parallel; bots that share an address (or both go direct)
/// still serialise, because the server counts one burst per IP.
std::string loginGateLaneOf(const ConnectionSettings& settings) {
    if (!settings.useSocks5 || settings.socks5.host.empty()) {
        return {};
    }
    return settings.socks5.host + ":" + std::to_string(settings.socks5.port) + ":" +
           settings.socks5.username;
}

} // namespace

BotConnection::BotConnection(Bot* owner, uint32_t botId)
    : owner_(owner), botId_(botId), settings_(ConnectionSettings{}) {}

BotConnection::~BotConnection() { stop(); }

void BotConnection::setDiscoveryFallbacks(std::vector<net::Socks5Options> routes) {
    const std::lock_guard lock(discoveryMutex_);
    discoveryFallbacks_ = std::move(routes);
    discoveryFailover_ = true;
}

std::string BotConnection::discoveryRoute() const {
    const std::lock_guard lock(discoveryMutex_);
    return discoveryRoute_;
}

void BotConnection::applySettings(const ConnectionSettings& settings) {
    settings_ = settings;
    reconnectDelayMs_.store(settings.reconnectDelayMs);
}


ConnectionStats BotConnection::stats() const {
    ConnectionStats out;
    out.packetsSent = packetsSent_.load();
    out.packetsReceived = packetsReceived_.load();
    out.bytesSent = bytesSent_.load();
    out.bytesReceived = bytesReceived_.load();
    out.reconnects = reconnects_.load();
    out.pingMs = pingMs_.load();
    out.serverHost = session_.serverHost;
    out.serverPort = session_.serverPort;
    return out;
}

game::LoginCooldown BotConnection::refusalCooldown() const {
    const std::lock_guard lock(refusalMutex_);
    return lastRefusal_;
}

void BotConnection::clearRefusalCooldown() {
    const std::lock_guard lock(refusalMutex_);
    lastRefusal_ = game::LoginCooldown{};
}

void BotConnection::publishError(const core::Error& error) {
    {
        std::lock_guard lock(mutex_);
        lastError_ = error;
    }
    log(core::LogLevel::Warn, "bot %u: %s", botId_, error.toString().c_str());
    if (bus_ != nullptr) {
        bus_->publish(std::make_shared<BotErrorEvent>(botId_,
                                                       owner_ != nullptr ? owner_->name() : "",
                                                       error));
    }
}

void BotConnection::log(core::LogLevel level, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const std::string message = core::detail::formatMessageV(fmt, args);
    va_end(args);

    if (logSink_) {
        logSink_(level, message);
        return;
    }
    // No owner: a connection exercised on its own. Keep the message visible.
    switch (level) {
    case core::LogLevel::Trace: LUM_TRACE(kSubsystem, "%s", message.c_str()); break;
    case core::LogLevel::Debug: LUM_DEBUG(kSubsystem, "%s", message.c_str()); break;
    case core::LogLevel::Info: LUM_INFO(kSubsystem, "%s", message.c_str()); break;
    case core::LogLevel::Warn: LUM_WARN(kSubsystem, "%s", message.c_str()); break;
    case core::LogLevel::Error: LUM_ERROR(kSubsystem, "%s", message.c_str()); break;
    case core::LogLevel::Fatal: LUM_FATAL(kSubsystem, "%s", message.c_str()); break;
    case core::LogLevel::Off: break;
    }
}

void BotConnection::console(const char* fmt, ...) {
    if (!consoleSink_) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    const std::string message = core::detail::formatMessageV(fmt, args);
    va_end(args);
    consoleSink_(core::LogLevel::Info, message);
}

core::Status BotConnection::connect(const BotCredentials& credentials) {
    if (!stopRequested_.load() && identityRefresh_) identityRefresh_(false);
    core::Status status = connectOnce(credentials);
    if (status.isOk()) {
        return status;
    }
    // A stop ended the attempt. Retrying would open a session the user just
    // cancelled, and the version-adoption path would spend a second handshake
    // to do it.
    if (status.error().code() == ErrorCode::BOT_DISCONNECTED) {
        return status;
    }
    // The server named a required client update ("Download Latest Version").
    // The version is not a field on the game socket: it travels in server_data,
    // the dashboard form and the klv, so the whole handshake has to be redone
    // with the current build. That is what this second attempt is, and it
    // happens once -- a retry that also fails falls through to the caller's
    // cooldown instead of hammering the login endpoints.
    if (!adoptTheVersionTheServerDemands()) {
        return status;
    }
    return connectOnce(credentials);
}

bool BotConnection::adoptTheVersionTheServerDemands() {
    if (refusalCooldown().kind != "update_required") {
        return false;
    }
    if (stopRequested_.load()) return false;
    if (identityRefresh_) identityRefresh_(true);
    const std::lock_guard lock(g_versionProbeMutex);
    if (stopRequested_.load()) return false;
    auto current = game::growtopiaConstants();
    if (current.gameVersion != sessionClient_.gameVersion || current.protocol != sessionClient_.protocol ||
        current.redirectProtocol != sessionClient_.redirectProtocol || current.greetingFields != sessionClient_.greetingFields) return true;
    GrowtopiaAuthenticator probe(current);
    probe.setIgnoreHostsFile(settings_.ignoreHostsFile);
    if (settings_.useSocks5) {
        probe.setProxy(settings_.socks5);
    }
    core::Result<std::string> latest = probe.fetchLatestGameVersion();
    if (latest.hasError()) {
        log(core::LogLevel::Warn,
            "bot %u: the server demands an update and the current build could not be read: %s",
            botId_, latest.error().toString().c_str());
        return false;
    }
    if (latest.value() == current.gameVersion) {
        // The store and the server disagree: nothing here can fix it, and
        // retrying the same version would be a login storm for no reason.
        log(core::LogLevel::Warn,
            "bot %u: the server demands an update but the store still publishes %s",
            botId_, current.gameVersion.c_str());
        return false;
    }
    log(core::LogLevel::Warn, "bot %u: the server demands an update; switching client %s -> %s",
        botId_, current.gameVersion.c_str(), latest.value().c_str());
    return game::adoptDiscoveredGameVersion(latest.value());
}

core::Status BotConnection::connectOnce(const BotCredentials& credentials) {
    connecting_.store(true);
    connected_.store(false);
    // A mutable copy: the seller/KaepStore flow (2026-11-05c) stamps the
    // record's platform with the claim its token validated under, and the
    // greeting plus the door read it from here. The caller's credentials are
    // not touched.
    BotCredentials mutableCredentials = credentials;
    // Defense in depth: re-normalize a provider record before validateProviderToken
    // so a messy stored shape cannot reach the seller/legacy flows unparsed.
    // Note carries shape labels only, never token bytes.
    if (mutableCredentials.isProvider()) {
        std::string note;
        if (normalizeProviderToken(mutableCredentials, &note) && note != "already canonical") {
            log(core::LogLevel::Info,
                "bot %u auto-normalized provider record to canonical (%s)", botId_, note.c_str());
        }
    }
    // `stopRequested_` is NOT cleared here. Bot::start() clears it once, before
    // the login is queued: clearing it at the top of this function erased a Stop
    // pressed while the attempt waited its turn at the shared gate (up to a 60 s
    // soft block), so the bot went on to log in for a user who had stopped it.
    // A fresh attempt: any cooldown carried from the previous one is stale, and
    // a stale non-zero value would make the next failure wait for the wrong
    // reason.
    clearRefusalCooldown();

    // 0. Take a turn at the shared login gate, in this session's lane.
    //
    //    Fifty bots each retrying on their own schedule is the traffic pattern
    //    that gets an account soft-blocked, and a soft block retried becomes a
    //    24 hour hard lock on the account. The gate serialises the web logins
    //    and paces them; see Bot/LoginGate.hpp. One gate per process, lane per
    //    exit address: two bots behind different proxies race in parallel
    //    (different IPs), while bots sharing one address -- or both direct --
    //    still take turns in one lane.
    const std::string gateLane = loginGateLaneOf(settings_);
    const LoginGateDecision decision =
        sharedLoginGate().acquire(gateLane, [this] { return stopRequested_.load(); });
    if (decision == LoginGateDecision::Cancelled) {
        connecting_.store(false);
        return Error(ErrorCode::BOT_DISCONNECTED, "connection stopped while waiting to log in");
    }
    if (decision == LoginGateDecision::RefuseExhausted ||
        decision == LoginGateDecision::RefuseSoftBlocked ||
        decision == LoginGateDecision::RefuseFatal) {
        connecting_.store(false);
        if (decision == LoginGateDecision::RefuseSoftBlocked) {
            // acquire() can refuse before a network attempt starts. Preserve a
            // real refusal cooldown for Bot::start(); otherwise there is no
            // game-server message to classify and the UI falls back to its 5 s
            // generic retry, defeating the gate's mandatory 60 s soft-block
            // pause and risking the account's 24 hour lock.
            const std::lock_guard lock(refusalMutex_);
            lastRefusal_.kind = "rate_limited";
            lastRefusal_.seconds = game::kRateLimitBackoffSeconds;
            lastRefusal_.stop = false;
            lastRefusal_.reason = "the account is soft blocked; wait before trying again";
            lastRefusal_.detail = "the login gate refused this attempt to protect the account";
        }
        const Error refused = Error(ErrorCode::BOT_LOGIN_FAILED,
                                    decision == LoginGateDecision::RefuseSoftBlocked
                                        ? "the account is rate limited; it needs time, not retries"
                                        : "too many failed logins; the account is not being retried")
                                  .with("decision", toString(decision));
        publishError(refused);
        return Status(refused);
    }
    // The turn is taken; `failure` is what the attempt reports back, and the
    // guard releases the gate however this function returns. It starts at
    // `Other` on purpose: a failure path that forgets to classify itself then
    // costs a backoff slot instead of resetting the gate. Only a completed
    // login and a user stop report `None`; the password branch overwrites this
    // with the page's own classification.
    game::LoginFailure failure = game::LoginFailure::Other;
    const LoginGateTurn gateTurn(failure, gateLane);

    // 1. The web handshake. Growtopia does not accept credentials on the game
    //    socket: the client authenticates through four web endpoints first and
    //    the game server only ever sees the ltoken they produce. See
    //    Game/Net/GrowtopiaLogin.hpp and AGENTS.md 5.9.
    //
    //    This replaces the old flow, which opened a raw TCP socket to a guessed
    //    login port and posted an invented user/pass/mac packet that the real
    //    server refuses.
    if (owner_ != nullptr && !stopRequested_.load()) {
        owner_->setState(BotState::GettingServerAddress);
    }
    console("Getting Server Address...");
    sessionClient_ = game::growtopiaConstants();
    if (credentials.protocolOverride != 0) {
        sessionClient_.protocol = credentials.protocolOverride;
        sessionClient_.redirectProtocol = credentials.protocolOverride;
    }
    if (!credentials.isProvider()) {
        if (const auto platformId = clientPlatformId(credentials.platform); !platformId.empty()) {
            sessionClient_.webPlatformIds = platformId;
        }
    }
    GrowtopiaAuthenticator authenticator(sessionClient_);
    authenticator.setIgnoreHostsFile(settings_.ignoreHostsFile);
    authenticator.setProgress([this](const std::string& step) {
        log(core::LogLevel::Debug, "bot %u login: %s", botId_, step.c_str());
    });
    // The web steps go through the same proxy as the game socket. Routing only
    // the ENet side would leave the account's real IP in Ubisoft's web logs
    // while the game traffic appeared to come from the proxy (PRD2 5.3).
    if (settings_.useSocks5) {
        authenticator.setProxy(settings_.socks5);
    }
    {
        const std::lock_guard lock(discoveryMutex_);
        discoveryRoute_.clear();
        if (discoveryFailover_) authenticator.setDiscoveryFallbacks(discoveryFallbacks_);
    }
    authenticator.setDiscoveryRouteSink([this](std::string route) {
        const std::lock_guard lock(discoveryMutex_);
        discoveryRoute_ = std::move(route);
    });
    // This bot's own device identity, when it has one. The dashboard, the
    // checktoken form and the logon all echo rid/mac/wk and the server compares
    // them across a session, so a bot that reuses one identity is the client it
    // claims to be rather than a new machine at every login.
    if (!credentials.rid.empty() && !credentials.mac.empty()) {
        authenticator.setIdentity(credentials.rid, credentials.mac, credentials.wk);
    }

    game::GameCredentials handshake;
    if (credentials.isProvider()) {
        // A provider record is a refresh token, not a session token: it has to be
        // exchanged through checktoken with the provider device identity before
        // ENet will accept it. The token fetch and the ENet logon must egress from
        // the same IP (the token is bound to the minting IP), which is why the
        // authenticator and the game socket share the same proxy settings.
        Result<game::ServerData> serverData = authenticator.fetchServerDataWithFallback();
        if (serverData.hasError()) {
            connecting_.store(false);
            publishError(serverData.error());
            return serverData.error();
        }
        if (!serverData.value().usable()) {
            connecting_.store(false);
            const Error unusable = Error(ErrorCode::BOT_LOGIN_FAILED,
                                         "the server data handshake returned no usable server");
            publishError(unusable);
            return Status(unusable);
        }
        handshake.meta = serverData.value().meta;
        handshake.server = serverData.value().server;
        handshake.port = serverData.value().port;
        std::string aid;
        Result<std::string> session =
            authenticator.validateProviderToken(mutableCredentials.provider, serverData.value().meta, aid);
        if (session.hasError()) {
            // A provider refresh token is not an ENet session token. Sending
            // it directly after a non-JSON checktoken response has never
            // succeeded in the observed sessions and spends a login attempt.
            connecting_.store(false);
            publishError(session.error());
            return session.error();
        }
        handshake.ltoken = session.value();
        log(core::LogLevel::Info,
            "bot %u provider token validated into a session ltoken", botId_);
    } else if (credentials.tokenOnly()) {
        // A browser sign-in (the Google flow) already produced the ltoken, so the
        // password handshake is skipped. server_data is still fetched: the ENet
        // socket needs a host and port, and only the server reports those. The
        // gate is still taken, because the ENet login spends a login attempt
        // against the account and its IP whatever minted the token.
        Result<game::ServerData> serverData = authenticator.fetchServerDataWithFallback();
        if (serverData.hasError()) {
            connecting_.store(false);
            publishError(serverData.error());
            return serverData.error();
        }
        if (!serverData.value().usable()) {
            connecting_.store(false);
            const Error unusable = Error(ErrorCode::BOT_LOGIN_FAILED,
                                         "the server data handshake returned no usable server");
            publishError(unusable);
            return Status(unusable);
        }
        handshake.ltoken = credentials.ltoken;
        handshake.meta = serverData.value().meta;
        handshake.server = serverData.value().server;
        handshake.port = serverData.value().port;

        // The token may be a bare ltoken (the Google flow) or the four-field
        // `token|rid|mac|wk` an exported token carries. Split it: the identity
        // fields are handed to the authenticator so the checktoken form echoes
        // the values the token was issued with, and only the bare token is
        // refreshed and put on the wire. A bare token leaves the authenticator to
        // generate its own identity, which is what the Google flow has always
        // done.
        std::string bareToken = credentials.ltoken;
        const size_t firstPipe = credentials.ltoken.find('|');
        if (firstPipe != std::string::npos) {
            std::string_view rest(credentials.ltoken);
            bareToken = std::string(rest.substr(0, firstPipe));
            rest.remove_prefix(firstPipe + 1);
            const size_t secondPipe = rest.find('|');
            std::string rid;
            std::string mac;
            std::string wk;
            if (secondPipe != std::string_view::npos) {
                rid = std::string(rest.substr(0, secondPipe));
                rest.remove_prefix(secondPipe + 1);
                const size_t thirdPipe = rest.find('|');
                if (thirdPipe != std::string_view::npos) {
                    mac = std::string(rest.substr(0, thirdPipe));
                    wk = std::string(rest.substr(thirdPipe + 1));
                } else {
                    mac = std::string(rest);
                }
            }
            if (!rid.empty() && !mac.empty()) {
                authenticator.setIdentity(rid, mac, wk);
                log(core::LogLevel::Debug,
                    "bot %u token carries rid/mac/wk; using them for the refresh", botId_);
            }
        }

        // A stored ltoken goes stale: Growtopia hands out short-lived,
        // effectively single-use tokens, so reusing one draws "Login token is
        // invalid" from the game server. Try a checktoken refresh first. A
        // refresh the server answered without a new token means this token is
        // dead and the attempt fails fast below; only a refresh that never
        // reached the server falls back to the stored token.
        Result<std::string> refreshed = authenticator.refreshToken(bareToken, serverData.value().meta);
        if (refreshed.hasValue() && !refreshed.value().empty()) {
            handshake.ltoken = refreshed.value();
            log(core::LogLevel::Info, "bot %u refreshed the stored ltoken", botId_);
        } else if (refreshed.hasError() &&
                   refreshFailureIsTerminal(refreshed.error().toString())) {
            // The server answered and still gave back no new token: this token
            // is dead. Sending it on ENet earns a refusal and a strike for
            // nothing, so the attempt ends here and the user is told to get a
            // fresh token instead of spending another login.
            connecting_.store(false);
            publishError(refreshed.error());
            return refreshed.error();
        } else {
            // The refresh never reached the server (network error). The stored
            // token may still be fresh, so try it rather than giving up.
            handshake.ltoken = bareToken;
            log(core::LogLevel::Debug, "bot %u could not refresh the stored ltoken: %s", botId_,
                refreshed.hasError() ? refreshed.error().toString().c_str() : "empty reply");
        }
    } else {
        Result<game::GameCredentials> credentialsResult =
            authenticator.authenticate(credentials.username, credentials.password, failure);
        // The outcome is handed to the gate by `gateTurn` when this returns,
        // whichever branch it returns from.
        if (credentialsResult.hasError()) {
            connecting_.store(false);
            publishError(credentialsResult.error());
            return credentialsResult.error();
        }
        handshake = credentialsResult.value();
    }
    session_.token = handshake.ltoken;
    session_.serverHost = handshake.server;
    session_.serverPort = handshake.port;
    meta_ = handshake.meta;

    // The identity the web steps actually presented, kept for the redirect. A
    // bare ltoken has no rid/mac/wk to split, and minting a fresh set at the
    // door (what `applyRedirectIdentity` used to do) made the second hop of one
    // login present a different device than the checktoken form one hop
    // earlier. Assigned unconditionally: an authenticator that somehow has no
    // identity must clear the previous session's, not inherit it.
    {
        const GrowtopiaAuthenticator::SessionIdentity identity = authenticator.identity();
        sessionRid_ = identity.rid;
        sessionMac_ = identity.mac;
        sessionWk_ = identity.wk;
        sessionHash2_ = identity.hash2;
    }

    // The ltoken from the checktoken step is `token|rid|mac|wk`. It is sent
    // whole on the login, and split for a redirect, so both forms have to work.
    log(core::LogLevel::Debug, "bot %u web handshake done: %s:%u, ltoken is %s", botId_,
        session_.serverHost.c_str(), static_cast<unsigned>(session_.serverPort),
        session_.token.find('|') == std::string::npos ? "a bare token" : "token|rid|mac|wk");

    if (!credentials.serverOverride.empty()) {
        Result<net::Endpoint> override = net::parseEndpoint(credentials.serverOverride, 0);
        if (!override.hasError() && !override.value().host.empty()) {
            session_.serverHost = override.value().host;
            session_.serverPort =
                override.value().port != 0 ? override.value().port : handshake.port;
        }
    }

    // 2. ENet to the server the handshake named. Two channels, as the client uses.
    //
    //    The SOCKS5 path wraps datagrams inside ENet, using the Growtopia ENet
    //    transport adapted from zKevz/enet-socks5. The TCP association remains
    //    open for the lifetime of the ENet socket.
    if (owner_ != nullptr && !stopRequested_.load()) {
        owner_->setState(BotState::ConnectingGameServer);
    }
    console("Located server, connecting...");
    net::Endpoint gameEndpoint{session_.serverHost, session_.serverPort};
    if (!settings_.useSocks5) {
        // Said out loud on every connect: "why is my IP on Growtopia's side" is
        // the one question this line answers, and its absence used to be the
        // only evidence that a session was direct.
        log(core::LogLevel::Info, "bot %u connecting direct: no proxy on this session", botId_);
    }
    gameSocket_.setSocks5Proxy(settings_.useSocks5
                                  ? std::optional<net::Socks5Options>(settings_.socks5)
                                  : std::nullopt);

    net::SocketOptions socketOptions;
    socketOptions.connectTimeoutMs = settings_.connectTimeoutMs;
    socketOptions.ignoreHostsFile = settings_.ignoreHostsFile;
    core::Status gameStatus = gameSocket_.connect(gameEndpoint, socketOptions);
    if (!gameStatus.isOk()) {
        connecting_.store(false);
        gameSocket_.close();
        publishError(gameStatus.error());
        return gameStatus;
    }
    log(core::LogLevel::Info, "bot %u connected to game server %s:%u", botId_,
        session_.serverHost.c_str(), static_cast<unsigned>(session_.serverPort));

    // A stop pressed during the web handshake or the ENet connect arrives here.
    // Bail before the login packet rather than opening an authenticated session
    // the user just cancelled.
    if (stopRequested_.load()) {
        connecting_.store(false);
        gameSocket_.close();
        // Stopped by the user: nothing was refused, so the gate learns nothing
        // and must not pace the next Start for it.
        failure = game::LoginFailure::None;
        return Error(ErrorCode::BOT_DISCONNECTED, "connection stopped before login");
    }

    // 3. The login packet, which carries the ltoken and nothing else the server
    //    cannot verify. The old packet carried a locally hashed password.
    if (owner_ != nullptr && !stopRequested_.load()) {
        owner_->setState(BotState::Authenticating);
    }
    core::Status loginStatus = core::Status::ok();
    try {
        loginStatus = performLogin(mutableCredentials);
    } catch (const std::exception& e) {
        log(core::LogLevel::Error, "bot %u performLogin threw exception: %s", botId_, e.what());
        loginStatus = core::Error(core::ErrorCode::BOT_LOGIN_FAILED,
                                  std::string("performLogin threw: ") + e.what());
    } catch (...) {
        log(core::LogLevel::Error, "bot %u performLogin threw unknown exception", botId_);
        loginStatus = core::Error(core::ErrorCode::BOT_LOGIN_FAILED, "performLogin threw unknown exception");
    }
    if (!loginStatus.isOk()) {
        connecting_.store(false);
        gameSocket_.close();
        // A stop is the user's decision, not a refusal: report `None` so the
        // gate spends nothing. Everything else is classified from the refusal
        // this attempt recorded, or from the password branch's own verdict.
        failure = loginStatus.error().code() == ErrorCode::BOT_DISCONNECTED
                      ? game::LoginFailure::None
                      : gateFailureFor(failure, refusalCooldown());
        return loginStatus;
    }

    {
        const std::lock_guard lock(mutex_);
        authenticatedLtoken_ = formatLtoken(session_.token, sessionRid_, sessionMac_, sessionWk_);
    }
    connecting_.store(false);
    connected_.store(true);
    if (bus_ != nullptr) {
        bus_->publishDeferred(std::make_shared<ClientIdentityConfirmedEvent>(
            sessionClient_.gameVersion, sessionClient_.protocol, sessionClient_.redirectProtocol));
    }
    // The latency counter starts with the session: the server stamps its
    // PingRequest with its own elapsed time and the reply carries ours.
    sessionStartTicks_.store(
        std::chrono::steady_clock::now().time_since_epoch().count());
    pingMs_.store(0);
    // The one outcome that proves the account and the address are fine: it
    // clears the gate's failure streak.
    failure = game::LoginFailure::None;
    log(core::LogLevel::Info, "bot %u online as '%s' (net id %d)", botId_, session_.username.c_str(),
        owner_ != nullptr ? owner_->localPlayerNetId() : 0);
    return Status::ok();
}

namespace {

/// Appends `key|value\n`. Every field in both login packets is a line, and a
/// missing newline is a truncated field rather than a parse error, so this is
/// worth having as one function rather than twenty `push_str` calls.
void appendField(std::string& out, std::string_view key, std::string_view value) {
    out.append(key);
    out.push_back('|');
    out.append(value);
    out.push_back('\n');
}

void appendField(std::string& out, std::string_view key, int64_t value) {
    appendField(out, key, std::to_string(value));
}

std::string_view trim(std::string_view text) {
    const auto isSpace = [](char c) { return c == '\r' || c == '\n' || c == ' ' || c == '\t'; };
    while (!text.empty() && isSpace(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && isSpace(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

/// True for the markers the game uses to refuse a login, matched
/// case-insensitively on Text/GameMessage and OnConsoleMessage payloads. Both
/// interpretations exist in the wild ("Invalid GrowID", "logon_fail|..."), so
/// both are checked. Everything else during login is pending, not a refusal.
bool isRefusalText(std::string_view text) {
    std::string lower;
    lower.reserve(text.size());
    for (const char ch : text) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return lower.find("logon_fail") != std::string::npos ||
           lower.find("fail to login") != std::string::npos ||
           lower.find("invalid grow") != std::string::npos ||
           lower.find("invalid credentials") != std::string::npos ||
           lower.find("token is invalid") != std::string::npos ||
           lower.find("invalid token") != std::string::npos ||
           // The account-state refusals. Growtopia says "this account is
           // currently banned" / "...suspended" / "...disabled"; all three mean
           // the same thing and none is retryable. Without these the refusal is
           // only caught by the generic logon_fail on the next line, which costs
           // one extra round trip and loses the server's own message.
           lower.find("banned") != std::string::npos ||
           lower.find("suspended") != std::string::npos ||
           lower.find("account is disabled") != std::string::npos;
}

} // namespace

bool BotConnection::refreshFailureIsTerminal(std::string_view errorText) {
    return errorText.find("could not be read") != std::string_view::npos ||
           errorText.find("declined to refresh") != std::string_view::npos ||
           errorText.find("carried no token") != std::string_view::npos;
}

std::string BotConnection::formatLtoken(std::string_view token, std::string_view rid,
                                        std::string_view mac, std::string_view wk) {
    const auto validField = [](std::string_view field) {
        return !field.empty() && std::all_of(field.begin(), field.end(), [](unsigned char c) {
            return c > 0x20 && c < 0x7F && c != '|';
        });
    };
    if (const auto separator = token.find('|'); separator != std::string_view::npos) {
        std::string_view remaining = token;
        for (int field = 0; field < 3; ++field) {
            const auto split = remaining.find('|');
            if (split == std::string_view::npos || !validField(remaining.substr(0, split))) return {};
            remaining.remove_prefix(split + 1);
        }
        return validField(remaining) ? std::string(token) : std::string{};
    }
    if (!validField(token) || !validField(rid) || !validField(mac) || !validField(wk)) return {};
    return std::string(token) + '|' + std::string(rid) + '|' + std::string(mac) + '|' + std::string(wk);
}

std::string BotConnection::authenticatedLtoken() const {
    const std::lock_guard lock(mutex_);
    return connected_.load() && !stopRequested_.load() ? authenticatedLtoken_ : std::string{};
}

BotConnection::RedirectIdentity BotConnection::redirectIdentityFor(std::string_view ltoken,
                                                                   std::string_view sessionRid,
                                                                   std::string_view sessionMac,
                                                                   std::string_view sessionWk,
                                                                   int32_t sessionHash2) {
    RedirectIdentity out;

    // The checktoken step hands back `token|rid|mac|wk` as one string. The
    // redirect has to echo the same four values, so they are split back out
    // rather than regenerated: the server remembers the ones it was given.
    std::string_view rest = ltoken;
    const size_t first = rest.find('|');
    if (first != std::string_view::npos) {
        rest.remove_prefix(first + 1);
        const size_t second = rest.find('|');
        if (second != std::string_view::npos) {
            out.rid = std::string(rest.substr(0, second));
            rest.remove_prefix(second + 1);
            const size_t third = rest.find('|');
            if (third != std::string_view::npos) {
                out.mac = std::string(rest.substr(0, third));
                out.wk = std::string(rest.substr(third + 1));
            }
        }
    }

    if (out.rid.empty() || out.mac.empty() || out.wk.empty()) {
        // The token was not in the pipe form, so there is no identity on it to
        // echo. Reuse the one the web handshake presented -- the bot's stored
        // device, or the one checktoken generated -- before minting a new one:
        // a redirect that names a different machine than the form one hop
        // earlier is exactly the device churn a login is refused for.
        out.rid = std::string(sessionRid);
        out.mac = std::string(sessionMac);
        out.wk = std::string(sessionWk);
    }
    if (out.rid.empty() || out.mac.empty() || out.wk.empty()) {
        // Nothing established at all (a redirect with no web handshake behind
        // it): generate once so the packet is well formed.
        out.rid = game::generateRid();
        out.mac = game::randomMac();
        out.wk = game::randomHex(32);
    }
    out.hash = game::growtopiaHash(out.mac + "RT");
    // `hash2` is per session telemetry the server does not validate, but a
    // real client echoes the one it opened the session with rather than
    // rolling a new value at the door.
    out.hash2 = sessionHash2 != 0 ? sessionHash2
                                  : game::growtopiaHash(game::randomHex(16) + "RT");
    return out;
}

void BotConnection::applyRedirectIdentity(PendingRedirect& redirect) const {
    redirect.ltoken = session_.token;
    redirect.meta = meta_;
    redirect.country = "us";
    redirect.platformIds =
        sessionPlatformIds_.empty() ? sessionClient_.redirectPlatformIds : sessionPlatformIds_;
    redirect.deviceVersion = sessionDeviceVersion_.empty() ? std::string("0") : sessionDeviceVersion_;

    const RedirectIdentity identity =
        redirectIdentityFor(session_.token, sessionRid_, sessionMac_, sessionWk_, sessionHash2_);
    redirect.rid = identity.rid;
    redirect.mac = identity.mac;
    redirect.wk = identity.wk;
    redirect.hash = identity.hash;
    redirect.hash2 = identity.hash2;
}

bool BotConnection::handleSendToServer(const protocol::VariantList& data) {
    // Variant 0 is the function name, so the arguments are 1 to 6. The
    // login-phase redirect carries all six, but the redirect that answers a
    // world join stops at lmode (variant 5) and omits tankIdName: the live
    // capture for joining GM1AL had exactly six entries. Requiring seven here
    // rejected that redirect as malformed, so a world join that the server
    // answered with a redirect could never be followed. Only variants 1..5 are
    // load bearing; tankIdName (6) is optional.
    if (data.size() < 6) {
        const Error bad = Error(ErrorCode::BOT_LOGIN_FAILED,
                                "the redirect call arrived with too few arguments")
                              .with("variants", std::to_string(data.size()));
        publishError(bad);
        return false;
    }
    const auto port = static_cast<uint16_t>(data.at(1).asInt());
    const auto token = data.at(2).asInt();
    const auto user = data.at(3).asInt();
    const std::string serverField = data.at(4).asString();
    const auto lmode = data.at(5).asInt();
    const std::string tankIdName = data.size() > 6 ? data.at(6).asString() : std::string();

    // server is "host|door_id|uuid". The uuid is frequently the literal -1,
    // which means "you have none", not that the value is -1.
    std::string host;
    std::string doorId;
    std::string uuid;
    const size_t firstBar = serverField.find('|');
    if (firstBar == std::string::npos) {
        host = std::string(trim(serverField));
    } else {
        host = std::string(trim(std::string_view(serverField).substr(0, firstBar)));
        const size_t secondBar = serverField.find('|', firstBar + 1);
        if (secondBar == std::string::npos) {
            doorId = std::string(trim(std::string_view(serverField).substr(firstBar + 1)));
        } else {
            doorId =
                std::string(trim(std::string_view(serverField).substr(firstBar + 1, secondBar - firstBar - 1)));
            uuid = std::string(trim(std::string_view(serverField).substr(secondBar + 1)));
        }
    }
    if (uuid == "-1") {
        uuid.clear();
    }
    // Same rule for the uuid: an absent one means reuse.
    if (uuid.empty()) {
        uuid = lastRedirectUuid_;
    } else {
        lastRedirectUuid_ = uuid;
    }

    if (host.empty() || port == 0) {
        // Without an address there is nothing to move to, and guessing one is
        // what produced a bot that silently talked to the wrong machine before.
        const Error bad = Error(ErrorCode::BOT_LOGIN_FAILED,
                                "the redirect named no host to move to");
        publishError(bad);
        return false;
    }

    PendingRedirect redirect;
    redirect.server = host;
    redirect.port = port;
    // A negative token means "reuse the one you already have", which the server
    // sends on a later hop. The thing to reuse is the previous *redirect*
    // token, not the ltoken: those are different values and the ltoken is the
    // whole `token|rid|mac|wk` pipe string, so falling back to it sent a
    // 20 field packet with a nonsense token and the door refused it. With no
    // previous token the reference sends the negative number as-is.
    if (token >= 0) {
        redirect.token = std::to_string(token);
        lastRedirectToken_ = redirect.token;
    } else {
        redirect.token = lastRedirectToken_.empty() ? std::to_string(token) : lastRedirectToken_;
    }
    redirect.user = std::to_string(user);
    redirect.doorId = doorId;
    redirect.uuid = uuid;
    redirect.lmode = lmode;
    redirect.tankIdName = tankIdName;
    applyRedirectIdentity(redirect);
    pendingRedirect_ = redirect;
    return true;
}

std::string BotConnection::buildLoginGreeting(std::string_view protocol, std::string_view token,
                                              std::string_view platformIds,
                                              std::string_view gameVersion,
                                              std::string_view deviceVersion, bool mobile,
                                              std::span<const std::pair<std::string,std::string>> fields) {
    std::string greeting;
    greeting.reserve(160);
    appendField(greeting, "protocol", protocol);
    appendField(greeting, "ltoken", token);
    appendField(greeting, "platformID", platformIds);
    if (mobile) {
        // A mobile client additionally names the build it is on. The door
        // answers a mobile `platformID` without it with two cosmetic
        // CallFunctions and silence, never the logon. This is the field set
        // lucifer-linux records as accepted by the real server
        // (docs/growtopia-android.md:211-217).
        appendField(greeting, "game_version", gameVersion);
        appendField(greeting, "deviceVersion", deviceVersion);
    }
    // The retail 5.61 client carries `adc` on the desktop greeting too
    // (captured live 2026-10-30: `protocol|227 / ltoken / platformID|0,1,1 /
    // adc|1`), not only on a mobile one.
    if (fields.empty()) appendField(greeting, "adc", "1");
    else for (const auto& [key,value]:fields) appendField(greeting,key,value);
    return greeting;
}

std::string BotConnection::buildRedirectPacket(const PendingRedirect& redirect) const {
    const auto& c = sessionClient_;
    // The klv is the SHA-256 scheme over protocol/version/rid, so it only
    // matches the first login if rid is the same value -- which
    // applyRedirectIdentity guarantees.
    const std::string klv =
        game::computeKlv(c.gameVersion, std::to_string(c.protocol), redirect.rid);

    std::string data;
    data.reserve(1024);
    appendField(data, "tankIDName", redirect.tankIdName);
    appendField(data, "tankIDPass", "");
    appendField(data, "requestedName", "");
    appendField(data, "f", 1);
    // The redirect protocol matches the first login: the captured 5.61 client
    // sends 227 at both hops, and the 211 the pre-227 references used is gone.
    // It stays a named field in GrowtopiaConstants so a future sniffed change
    // is one constant, not a literal in this function.
    appendField(data, "protocol", static_cast<int32_t>(c.redirectProtocol));
    appendField(data, "game_version", c.gameVersion);
    appendField(data, "fz", c.redirectFz);
    // The world-entry login (lmode 3) echoes the web form's cbits -- 1024 in
    // the capture (trace-20261030-145534: cbits|1024 at the door *and* the
    // world entry) -- while the login-door's own was 0 (2026-10-30i).
    appendField(data, "cbits", redirect.lmode == 3 ? c.webCbits : c.redirectCbits);
    appendField(data, "player_age", c.redirectPlayerAge);
    // The login door answers `GDPR|1` (the web value); only the world-entry
    // redirect of the same captured session raised it to 3, and lmode is what
    // separates the two kinds (capture 2026-10-30, `logs.txt` §3/§4).
    appendField(data, "GDPR", redirect.lmode == 3 ? c.redirectWorldEntryGdpr : c.redirectGdpr);
    appendField(data, "FCMToken", "");
    appendField(data, "category", "_-5100");
    appendField(data, "totalPlaytime", 0);
    appendField(data, "klv", klv);
    appendField(data, "hash2", redirect.hash2);
    appendField(data, "meta", redirect.meta);
    appendField(data, "fhash", c.fhash);
    appendField(data, "rid", redirect.rid);
    appendField(data, "platformID", redirect.platformIds);
    appendField(data, "deviceVersion", redirect.deviceVersion);
    appendField(data, "country", redirect.country);
    appendField(data, "hash", redirect.hash);
    appendField(data, "mac", redirect.mac);
    appendField(data, "wk", redirect.wk);
    appendField(data, "zf", c.redirectZf);
    appendField(data, "lmode", redirect.lmode);
    appendField(data, "user", redirect.user);
    appendField(data, "token", redirect.token);
    appendField(data, "UUIDToken", redirect.uuid);
    if (!redirect.doorId.empty()) {
        appendField(data, "doorID", redirect.doorId);
    }
    appendField(data, "aat", 2);
    return data;
}

protocol::GamePacket BotConnection::makeEnterGameRequest(bool worldEntry) {
    return protocol::GamePacket::makeText(
        protocol::netid::Text,
        worldEntry ? "action|enter_game\ninvitedWorld|\ncrossplaySetting|0\n" : "action|enter_game\n");
}

core::Status BotConnection::acknowledgeLogon() {
    // The server has accepted the ltoken. Until `action|enter_game` is sent back
    // it sends nothing else: no map, no inventory, no spawn, which reads
    // exactly like a login that hung.
    //
    // Idempotent on purpose. Both the login state machine and the packet
    // dispatcher can see this CallFunction, and a session that answered it
    // twice would send enter_game twice.
    if (enterGameSent_.exchange(true)) {
        log(core::LogLevel::Debug, "bot %u already sent enter_game, ignoring a repeat logon", botId_);
        return Status::ok();
    }
    // The item data refresh (`action|refresh_item_data`) is deliberately NOT
    // sent here. It was tried on 2026-10-31i/j and two live sessions showed its
    // side: the bag arrived, but the world-select menu never did and every
    // join_request timed out. The retail client only sends it because *its*
    // items.dat needs updating, and it waits for SEND_ITEM_DATABASE before
    // enter_game; injecting it into this login reordered the server's session
    // flow. It is now an on-demand action on the Inventory tab
    // (`requestItemData`), used after the session is already established.
    //
    // The world-entry logon (the join's OnSendToServer, lmode 3) takes the
    // extended enter_game the captured 5.61 client sends at its subserver --
    // `action|enter_game\ninvitedWorld|\ncrossplaySetting|0\n`
    // (trace-20261030-145534 line 192); the door's own enter_game stays plain
    // (the same capture, line 50). followRedirect set the latch from the
    // redirect's lmode.
    const bool worldEntry = worldEntryLogon_.load();
    const core::Status sent = sendPacket(makeEnterGameRequest(worldEntry));
    if (!sent.isOk()) {
        // Keep the mode so a retry uses the same acknowledgement.
        enterGameSent_.store(false);
    } else {
        log(core::LogLevel::Info, "bot %u sent enter_game (%s)", botId_,
            worldEntry ? "world entry" : "login");
    }
    return sent;
}

core::Status BotConnection::reconnectTo(const std::string& host, uint16_t port) {
    // The old peer is dropped outright rather than asked politely: the server
    // has already decided this connection is finished, and keeping it open
    // means the ServerHello below races the packet that triggered it.
    //
    // This only moves the socket. It deliberately does not wait for the new
    // host's ServerHello or answer it: performLogin owns that conversation and
    // its single deframer. Greeting from here meant a second deframer reading
    // the same socket, which dropped anything that arrived before the ServerHello
    // and then sent the redirect a second time.
    gameSocket_.close();

    // A redirect creates a fresh ENet socket and UDP association. The new
    // destination is put in every SOCKS5 UDP header by the ENet transport.
    net::Endpoint destination{host, port};

    net::SocketOptions options;
    options.ignoreHostsFile = settings_.ignoreHostsFile;
    const Status connected = gameSocket_.connect(destination, options);
    if (!connected.isOk()) {
        publishError(connected.error());
        return connected;
    }
    // The session keeps the real server for the UI and redirect comparison.
    session_.serverHost = host;
    session_.serverPort = port;
    return Status::ok();
}

core::Status BotConnection::followRedirect(const protocol::VariantList& data) {
    if (!handleSendToServer(data)) {
        return Error(ErrorCode::BOT_LOGIN_FAILED, "the redirect could not be handled");
    }
    const PendingRedirect redirect = *pendingRedirect_;
    // The join's OnSendToServer carries lmode 3 (the door hop's carries 1):
    // this logon is the world-entry one, and its enter_game takes the extended
    // field set (capture line 192). Consumed by acknowledgeLogon.
    worldEntryLogon_.store(redirect.lmode == 3);
    // The new host greets with its own ServerHello, and its answer is the long
    // redirect packet, not the ltoken login. Arming this lets dispatch() greet;
    // performLogin is not around any more, so nobody else would.
    answerRedirectOnHello_.store(true);
    const core::Status moved = reconnectTo(redirect.server, redirect.port);
    if (!moved.isOk()) {
        answerRedirectOnHello_.store(false);
        return moved;
    }
    // The old host's buffered bytes belong to a session that is over.
    // The new host authenticates from scratch and will send its own
    // logon-accepted, which needs its own enter_game. Clearing the latch is what
    // lets acknowledgeLogon answer it instead of treating it as a repeat.
    enterGameSent_.store(false);
    log(core::LogLevel::Info, "bot %u redirected to %s:%u after login (door '%s')", botId_,
        redirect.server.c_str(), static_cast<unsigned>(redirect.port), redirect.doorId.c_str());
    return Status::ok();
}

core::Status BotConnection::performLogin(const BotCredentials& credentials) {
    // A previous attempt's leftovers must not be delivered into this session.
    loginBacklog_.clear();
    enterGameSent_.store(false);
    worldEntryLogon_.store(false);
    answerRedirectOnHello_.store(false);
    // The server opens with a ServerHello the moment the ENet connection is
    // up; only then does the client answer, with three NUL terminated
    // `key|value` lines. The answer is not fixed: after an OnSendToServer
    // redirect it becomes the ~30 field redirect packet and is sent to the
    // *new* host when that host greets. Verify against GTBot-JS
    // client.js::buildLoginPacket / buildRedirectPacket and AGENTS.md 5.5c.
    const auto& constants = sessionClient_;
    // The identity this session presents for its whole life, not just for the
    // first packet. A redirect answers a *different* host with the same account,
    // so it has to name the same client: a provider/mobile token that arrives at
    // the door as a desktop client gets `OnOverrideGDPRFromServer` and
    // `OnSetRoleSkinsAndTitles` and then silence instead of the logon-accepted,
    // which is what four consecutive provider logins did on 2026-10-25 while
    // every ltoken login on the same client got in.
    //
    // And only a *provider* record is the mobile client. A browser ltoken is the
    // desktop client the Google sign-in ran in: the retail 5.61 capture sent
    // `platformID|0,1,1` and `deviceVersion|0` in the greeting and at the door
    // (2026-10-30), and the fresh account that presented `3,1,1` from this code
    // was AUTO-BANNED one second after spawn (live log, 20:01:01). The greeting
    // shape follows the same rule: the mobile branch adds game_version and
    // deviceVersion, which the captured desktop greeting never carries.
    const std::string loginPlatform =
        credentials.greetingPlatformId(constants.mobilePlatformIds, constants.webPlatformIds);
    const BotCredentials::DoorIdentity door = credentials.doorIdentity(
        constants.mobilePlatformIds, constants.mobileDeviceVersion, constants.redirectPlatformIds);
    sessionPlatformIds_ = door.platformId;
    sessionDeviceVersion_ = door.deviceVersion;
    const bool includeBuild = credentials.isProvider() ||
                              credentials.platform == ClientPlatform::Android;
    std::string answer =
        buildLoginGreeting(std::to_string(constants.protocol), session_.token, loginPlatform,
                           constants.gameVersion, door.deviceVersion, includeBuild, constants.greetingFields);

    // The client's own words for this step, printed once even though a redirect
    // makes the login text go out more than once: the account is still the same
    // account logging on.
    if (!credentials.username.empty()) {
        console("Logging on %s...", credentials.username.c_str());
    }

    constexpr int kMaxRedirectHops = 5;
    int hops = 0;
    bool accepted = false;
    // A refusal arrives as two frames: `action|set_url` names the reason
    // ("Download Latest Version") and the `action|logon_fail` after it is bare,
    // so only the pair says why. The first is remembered for the second one's
    // classification -- the same rule `Bot::handleServerText` applies to
    // `action|log`.
    std::string loginNotice;
    // The last few CallFunctions the server sent, kept only for the timeout's own
    // report. "the server never accepted the login [packets=6]" says how much
    // arrived and nothing about what it was, which is unanswerable after the
    // fact; this makes the next occurrence readable.
    std::string recentFunctions;

    // One budget per hop, re-armed after every redirect: a redirect starts a new
    // conversation on a new host, and charging that host for the seconds the
    // previous one spent is how a login that was progressing timed out mid-chain.
    const auto hopBudget = std::chrono::milliseconds(settings_.connectTimeoutMs);
    auto deadline = std::chrono::steady_clock::now() + hopBudget;

    while (!accepted) {
        if (stopRequested_.load()) {
            return Error(ErrorCode::BOT_DISCONNECTED, "connection stopped during login");
        }
        if (std::chrono::steady_clock::now() >= deadline || hops > kMaxRedirectHops) {
            const Error timedOut =
                Error(ErrorCode::BOT_LOGIN_FAILED,
                      hops > kMaxRedirectHops ? "too many redirects during login"
                                              : "the server never accepted the login")
                    .with("hops", std::to_string(hops))
                    .with("packets", std::to_string(packetsReceived_.load()))
                    .with("bytes", std::to_string(bytesReceived_.load()))
                    .with("functions", recentFunctions.empty() ? "-" : recentFunctions);
            publishError(timedOut);
            return Status(timedOut);
        }
        gameSocket_.service();

        while (const auto frame = gameSocket_.receivePacket()) {
            const auto& packet = *frame;
            bytesReceived_.fetch_add(sizeof(protocol::NetId) + packet.size());
            ++packetsReceived_;

            if (packet.netId() == protocol::netid::ServerHello) {
                // Answer the greeting with the current login or redirect text.
                Result<protocol::VariantList> hello = packet.asVariantList();
                if (!hello.hasError()) {
                    session_.userId = static_cast<int32_t>(
                        hello.value().getInt64("user_id", session_.userId));
                }
                const core::Status sent = sendText(protocol::netid::Text, answer);
                if (!sent.isOk()) {
                    publishError(sent.error());
                    return sent;
                }
                log(core::LogLevel::Debug, "bot %u answered the ServerHello (redirect hop %d)",
                    botId_, hops);
                continue;
            }

            if (packet.netId() == protocol::netid::Track) {
                if (loginBacklog_.size() < kMaxLoginBacklog) {
                    loginBacklog_.push_back(packet);
                }
                continue;
            }

            if (packet.netId() == protocol::netid::GameUpdatePacket) {
                Result<protocol::GameUpdatePacket> update =
                    protocol::GameUpdatePacket::fromPacket(packet);
                if (update.hasError()) {
                    continue; // a single bad update must not drop the login
                }
                if (update.value().packetType() != protocol::packetType::kCallFunction) {
                    // A non-CallFunction frame in the logon window used to
                    // be dropped here. The bag is the one that matters: the
                    // retail server sends it once per session (as part of
                    // the login burst), so a frame lost here was lost for the
                    // session. The reactor dispatches these on its first
                    // read (see onGameReadable).
                    if (loginBacklog_.size() < kMaxLoginBacklog) {
                        loginBacklog_.push_back(packet);
                    }
                    continue;
                }
                protocol::ByteReader reader(update.value().extraData());
                Result<protocol::VariantList> call = protocol::VariantList::parse(reader);
                if (call.hasError() || call.value().size() == 0) {
                    continue;
                }
                const std::string name = call.value().at(0).asString();
                if (recentFunctions.size() < 240) {
                    if (!recentFunctions.empty()) {
                        recentFunctions.push_back(',');
                    }
                    recentFunctions += name;
                }

                if (name == protocol::callFunction::kLogonAccepted) {
                    // This is the "login accepted" moment. Until enter_game is
                    // sent back the server sends nothing else, which reads
                    // exactly like a login that hung.
                    const core::Status ack = acknowledgeLogon();
                    if (!ack.isOk()) {
                        publishError(ack.error());
                        return ack;
                    }
                    log(core::LogLevel::Info, "bot %u logon accepted after %d hop(s)", botId_,
                        hops);
                    accepted = true;
                    break;
                }

                if (name == protocol::callFunction::kOnSendToServer) {
                    if (!handleSendToServer(call.value())) {
                        return Error(ErrorCode::BOT_LOGIN_FAILED,
                                     "the redirect could not be handled");
                    }
                    ++hops;
                    enterGameSent_.store(false);
                    worldEntryLogon_.store(pendingRedirect_->lmode == 3);
                    // The answer to the new host's ServerHello is the redirect
                    // packet; the ltoken login is only for the first host.
                    answer = buildRedirectPacket(*pendingRedirect_);
                    const core::Status moved =
                        reconnectTo(pendingRedirect_->server, pendingRedirect_->port);
                    if (!moved.isOk()) {
                        return moved;
                    }
                    deadline = std::chrono::steady_clock::now() + hopBudget;
                    log(core::LogLevel::Info, "bot %u redirected to %s:%u (hop %d)", botId_,
                        pendingRedirect_->server.c_str(),
                        static_cast<unsigned>(pendingRedirect_->port), hops);
                    continue;
                }

                if (name == protocol::callFunction::kOnSetBux &&
                    loginBacklog_.size() < kMaxLoginBacklog) {
                    loginBacklog_.push_back(packet);
                }

                if (name == protocol::callFunction::kOnConsoleMessage &&
                    call.value().size() > 1) {
                    // The server's own console text, verbatim. It is what the
                    // real client prints in its console at this point, so it
                    // goes to the client-console stream as well as the log --
                    // this is where "Welcome to Growtopia ..." arrives, and it
                    // is the server's wording, not ours.
                    const std::string line = call.value().at(1).asString();
                    log(core::LogLevel::Info, "bot %u server console during login: %s", botId_,
                        line.c_str());
                    console("%s", line.c_str());
                    if (isRefusalText(line)) {
                        {
                            const std::lock_guard lock(refusalMutex_);
                            lastRefusal_ = game::classifyGameServerRefusal(line);
                        }
                        const Error refused = Error(ErrorCode::BOT_LOGIN_FAILED,
                                                    "the server refused the login: " + line);
                        publishError(refused);
                        return Status(refused);
                    }
                } else {
                    // Any other CallFunction during login is logged by name: a
                    // server that refuses with a function rather than console
                    // text would otherwise close the socket with no trace, and
                    // the user sees only "never accepted the login".
                    log(core::LogLevel::Info,
                        "bot %u server sent call function '%s' during login", botId_,
                        name.c_str());
                }
                continue;
            }

            if (packet.netId() == protocol::netid::Text ||
                packet.netId() == protocol::netid::GameMessage) {
                const std::string text = packet.asText();
                log(core::LogLevel::Debug, "bot %u server said: %s", botId_, text.c_str());
                if (text.rfind("action|set_url", 0) == 0) {
                    // A reason, not a refusal on its own: the `action|logon_fail`
                    // that follows it carries no text at all.
                    loginNotice = text;
                    continue;
                }
                if (isRefusalText(text)) {
                    const game::LoginCooldown refusal =
                        game::classifyGameServerRefusal(loginNotice + text);
                    {
                        const std::lock_guard lock(refusalMutex_);
                        lastRefusal_ = refusal;
                    }
                    // The classified reason, not the bare verb: "the server
                    // refused the login: action|logon_fail" says nothing, and
                    // a permanent refusal must read as one so nobody retries
                    // it every 15 s.
                    const Error refused =
                        Error(ErrorCode::BOT_LOGIN_FAILED,
                              "the server refused the login: " +
                                  (refusal.detail.empty() ? refusal.reason : refusal.detail));
                    publishError(refused);
                    return Status(refused);
                }
            }
        }
    }
    return Status::ok();
}


void BotConnection::start() {
    if (running_.exchange(true)) {
        return;
    }
    // Not cleared here. Bot::start() clears it before the login, so a flag still
    // set means a Stop landed after the logon was accepted; clearing it would
    // leave a live socket with a reactor that returns on its first pump, which is
    // a session nobody can see and nobody can stop.
    if (stopRequested_.load()) {
        running_.store(false);
        return;
    }
    /// A new session may fail again, and that failure needs its own reconnect.
    reconnectScheduled_.store(false);
    sessionLost_.store(false);
    reconnectDelayMs_.store(settings_.reconnectDelayMs);
    thread_ = std::thread([this] {
        reactor_.addTimer(5, 5, [this] { pumpOnce(); });
        reactor_.run();
    });
    registerLive(this);
}

void BotConnection::stop() {
    // Set first, and outside the running_ guard: a login runs on the task pool,
    // before start() has marked the connection running, so a stop while
    // connecting used to hit the early return and never signal the blocking
    // login loop. Setting the flag makes performLogin() bail out at its next
    // check instead of running to the full connect timeout.
    stopRequested_.store(true);
    connected_.store(false);
    connecting_.store(false);
    {
        const std::lock_guard lock(mutex_);
        authenticatedLtoken_.clear();
    }

    if (!running_.exchange(false)) {
        // No reactor thread yet (still connecting on the task pool). The flag
        // set above is the signal; the login loop checks it and unwinds. The
        // socket is deliberately left alone here: closing it under a thread
        // that is mid-receive is a use-after-free, and the worker cleans it up
        // as it returns. The relay is safe to stop, it is only used before the
        // game socket.
        unregisterLive(this);
        return;
    }
    reactor_.stop();
    if (thread_.joinable()) {
        thread_.join();
    }
    reactor_.cancelAll();
    gameSocket_.detach();
    gameSocket_.close();
    unregisterLive(this);
}

void BotConnection::disconnectNow() {
    // No reactor lock and no join: this runs from a thread that may already be
    // crashing. The socket's own comment covers the race with service().
    stopRequested_.store(true);
    connected_.store(false);
    gameSocket_.disconnectNow();
}

void BotConnection::disconnectAllNow() {
    // try_lock, not lock: if the dying thread is inside this registry (a
    // connection being torn down), waiting would hang the crash report, and the
    // report is worth more than the disconnect it would buy.
    std::unique_lock<std::mutex> lock(g_liveMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        return;
    }
    for (BotConnection* connection : g_liveConnections) {
        if (connection != nullptr) {
            connection->disconnectNow();
        }
    }
}

void BotConnection::disconnect(DisconnectReason reason, std::string detail) {
    connected_.store(false);
    stop();
    const std::string reasonStr(toString(reason));
    if (detail.empty()) {
        log(core::LogLevel::Info, "bot %u disconnected: %s", botId_, reasonStr.c_str());
    } else {
        log(core::LogLevel::Info, "bot %u disconnected: %s (%s)", botId_, reasonStr.c_str(),
            detail.c_str());
    }
    if (bus_ != nullptr && owner_ != nullptr) {
        bus_->publish(std::make_shared<BotDisconnectedEvent>(botId_, owner_->name(), reason,
                                                             std::move(detail)));
    }
}

void BotConnection::pumpOnce() {
    if (stopRequested_.load()) {
        return;
    }

    gameSocket_.service();
    const net::SocketState socketState = gameSocket_.state();
    // A subserver redirect replaces the socket asynchronously. Connecting is
    // expected here, not a lost session to replay after the new world loads.
    if (socketState == net::SocketState::Connecting) {
        return;
    }
    if (socketState == net::SocketState::Connected) {
        // ENet measures the game peer's round trip on this socket. With SOCKS5
        // this includes the UDP relay, unlike the proxy handshake latency.
        pingMs_.store(gameSocket_.underlying().peerRttMs());
        onGameReadable();
        return;
    }
    // The socket left Connected while this connection still believed it was
    // connected: the server ended the session. `connected_` used to be cleared
    // only by disconnect() and the reconnect timer, so a socket the server had
    // closed left it true and `Bot::tick` saw a healthy session -- a live bot
    // kept drawing "in world" for ten minutes after its ban (2026-10-22). One
    // report per loss, because `disconnect()` clears the flag first.
    if (connected_.exchange(false)) {
        sessionLost_.store(true);
        log(core::LogLevel::Warn, "bot %u: the game socket closed (state %s)", botId_,
            net::toString(socketState));
        if (bus_ != nullptr && owner_ != nullptr) {
            bus_->publish(std::make_shared<BotDisconnectedEvent>(
                botId_, owner_->name(), DisconnectReason::ServerClosed,
                "the game socket closed"));
        }
    }
    if (socketState == net::SocketState::Failed && settings_.autoReconnect) {
        scheduleReconnect();
    }
}

void BotConnection::onGameReadable() {
    // Frames performLogin read but left for the reactor, because the login loop
    // only acts on CallFunctions. A bag or spawn that lands in that window is
    // dispatched here or never, and the bag is not resent.
    if (!loginBacklog_.empty()) {
        std::vector<protocol::GamePacket> backlog;
        backlog.swap(loginBacklog_);
        for (const protocol::GamePacket& packet : backlog) {
            ++packetsReceived_;
            if (!dispatch(packet)) {
                return;
            }
        }
    }

    while (const auto packet = gameSocket_.receivePacket()) {
        bytesReceived_.fetch_add(sizeof(protocol::NetId) + packet->size());
        ++packetsReceived_;
        if (!dispatch(*packet)) return;
    }
}

void BotConnection::armPacketCapture(std::chrono::milliseconds lease) {
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    captureUntilMs_.store(now + lease.count(), std::memory_order_relaxed);
}


void BotConnection::emitPacket(bool outgoing, const protocol::GamePacket& packet) {
    if (!packetSink_) {
        return;
    }
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    if (now >= captureUntilMs_.load(std::memory_order_relaxed)) {
        return;
    }
    try {
        packetSink_(outgoing, packet);
    } catch (const std::exception& error) {
        log(core::LogLevel::Error, "bot %u wire log formatting threw: %s", botId_, error.what());
    } catch (...) {
        log(core::LogLevel::Error, "bot %u wire log formatting threw", botId_);
    }
}

bool BotConnection::dispatch(const protocol::GamePacket& packet) {
    // Logged before it is acted on, so a frame that the handlers refuse still
    // appears: "the server sent this and we did nothing with it" is exactly the
    // case the wire view exists for.
    emitPacket(false, packet);
    switch (packet.netId()) {
    case protocol::netid::GameUpdatePacket: {
        Result<protocol::GameUpdatePacket> update = protocol::GameUpdatePacket::fromPacket(packet);
        if (update.hasError()) {
            log(core::LogLevel::Debug, "bot %u: unparsable game update (%s)", botId_,
                update.error().toString().c_str());
            return true; // a single bad update must not drop the session
        }
        // A CallFunction carries the game's own function name as its first
        // variant, and that is the only place the semantic events live, so it is
        // unpacked here as well as handed to the binary handler.
        if (update.value().packetType() == protocol::packetType::kCallFunction) {
            protocol::ByteReader reader(update.value().extraData());
            Result<protocol::VariantList> call = protocol::VariantList::parse(reader);
            if (call.hasError()) {
                log(core::LogLevel::Debug, "bot %u: unparsable CallFunction (%s)", botId_,
                    call.error().toString().c_str());
            } else if (call.value().size() == 0) {
                log(core::LogLevel::Debug, "bot %u: empty CallFunction payload", botId_);
            } else if (callFunctionHandler_) {
                const std::string name = call.value().at(0).asString();
                try {
                    callFunctionHandler_(name, call.value());
                } catch (const std::exception& error) {
                    log(core::LogLevel::Error,
                        "bot %u CallFunction handler '%s' threw: %s", botId_, name.c_str(),
                        error.what());
                } catch (...) {
                    log(core::LogLevel::Error,
                        "bot %u CallFunction handler '%s' threw a non-standard exception",
                        botId_, name.c_str());
                }
            }
        }
        // These carry their own binary header, so the handler gets the whole
        // packet rather than just the object data.
        if (gameUpdateHandler_) {
            try {
                gameUpdateHandler_(update.value());
            } catch (const std::exception& error) {
                log(core::LogLevel::Error, "bot %u game update handler threw: %s", botId_,
                    error.what());
            } catch (...) {
                log(core::LogLevel::Error,
                    "bot %u game update handler threw a non-standard exception", botId_);
            }
        }
        return true;
    }
    case protocol::netid::ServerHello: {
        // The greeting carries the peer id the session is keyed on.
        Result<protocol::VariantList> hello = packet.asVariantList();
        if (!hello.hasError()) {
            const int64_t peerId = hello.value().getInt64("id", 0);
            static_cast<void>(peerId);
            session_.userId =
                static_cast<int32_t>(hello.value().getInt64("user_id", session_.userId));
        }
        // A redirect that landed after login (followRedirect) is answered on the
        // new host's greeting, exactly as performLogin answers the login-phase
        // one. This is the only other place a ServerHello is seen.
        if (answerRedirectOnHello_.exchange(false) && pendingRedirect_.has_value()) {
            const core::Status sent =
                sendText(protocol::netid::Text, buildRedirectPacket(*pendingRedirect_));
            if (!sent.isOk()) {
                publishError(sent.error());
            } else {
                log(core::LogLevel::Debug, "bot %u answered the redirected ServerHello (%s:%u)",
                    botId_, pendingRedirect_->server.c_str(),
                    static_cast<unsigned>(pendingRedirect_->port));
            }
        }
        return true;
    }
    case protocol::netid::Text:
    case protocol::netid::GameMessage: {
        const std::string text = packet.asText();
        log(core::LogLevel::Debug, "bot %u server said: %s", botId_, text.c_str());
        // Logged above and acted on by the owner, which is the only place that
        // can end the session safely: this runs on the reactor thread, and a
        // disconnect here would join the thread it is running on.
        if (serverTextHandler_) {
            serverTextHandler_(text);
        }
        return true;
    }
    case protocol::netid::Track:
        if (trackHandler_) {
            trackHandler_(packet.asText());
        }
        return true;
    case protocol::netid::ClientLogRequest:
    default:
        // Nothing on these is acted on. They are kept rather than dropped so the
        // packet interceptor can still show them.
        return true;
    }
}

core::Status BotConnection::send(protocol::NetId netId, const protocol::VariantList& payload) {
    protocol::GamePacket packet(netId, {});
    core::Status status = packet.setVariantList(payload);
    if (!status.isOk()) {
        return status;
    }
    return sendPacket(packet);
}

core::Status BotConnection::sendText(protocol::NetId netId, std::string_view body) {
    if (body.find('\0') != std::string_view::npos) {
        return Error(ErrorCode::INVALID_ARGUMENT, "text packets cannot contain embedded NUL bytes");
    }
    return sendPacket(protocol::GamePacket::makeText(netId, body));
}

core::Status BotConnection::sendPacket(const protocol::GamePacket& packet) {
    if (packet.size() > protocol::kMaxPacketSize) {
        return Error(ErrorCode::PACKET_TOO_LARGE, "payload exceeds the packet size limit");
    }
    if (stopRequested_.load()) {
        return Error(ErrorCode::BOT_DISCONNECTED, "connection is stopping");
    }
    if (gameSocket_.connected()) {
        // The whole frame, leading message type included. Sending only the
        // payload left the server reading whatever happened to be in front of
        // it as a message type.
        const core::Status sent = gameSocket_.sendPacket(packet);
        if (!sent.isOk()) {
            publishError(sent.error());
            return sent;
        }
        ++packetsSent_;
        bytesSent_.fetch_add(sizeof(protocol::NetId) + packet.size());
        // After the send, not before: the view is "what went on the wire", and a
        // frame the socket refused never did.
        emitPacket(true, packet);
        return Status::ok();
    }
    return Error(ErrorCode::BOT_DISCONNECTED, "no open socket");
}

core::Status BotConnection::sendUpdate(const protocol::GameUpdatePacket& update) {
    return sendPacket(update.toPacket());
}

protocol::GamePacket BotConnection::makeJoinRequest(std::string_view worldName) {
    std::string name(worldName);
    for (char& ch : name) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return protocol::GamePacket::makeText(
        protocol::netid::GameMessage,
        "action|join_request\nname|" + name + "\ninvitedWorld|0\n");
}

core::Status BotConnection::requestItemData() {
    // What the retail client does when its item database is stale; here it is a
    // user action on the Inventory tab, never part of the login. The server
    // answers with SEND_ITEM_DATABASE (~1 MB, ignored by this client) and, on
    // the sessions seen on 2026-10-31, the bag. Text (netid 2), the same
    // channel the captured client used for it.
    return sendText(protocol::netid::Text, "action|refresh_item_data\n");
}

core::Status BotConnection::joinWorld(std::string_view worldName, bool alreadyInWorld) {
    if (worldName.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "world name is empty");
    }
    // A world join is a text action, not a packet with its own type.
    //
    // The wire form is byte-for-byte what the real client sends (retail
    // capture `trace-20261030-145534`, and GTBot-JS/Mori agree on the fields):
    //
    //   action|join_request
    //   name|GM1AL
    //   invitedWorld|0
    //
    // Two details are load bearing and both were wrong here before:
    //
    //   * No trailing `|` after the name. `name|<world>|` was copied from
    //     Mori's `name|{name}|{id}`, where the third field is a world id that a
    //     plain warp does not have; leaving it empty appends a stray `|`, and
    //     the server then reads the world name as "<world>|" and never matches a
    //     real world.
    //   * **It rides netid 3 (GameMessage).** The retail capture's menu-join is
    //     `C2S msg=GAME_MESSAGE: action|join_request\nname|...\ninvitedWorld|0`,
    //     and Mori's `warp()` sends it through `send_game_message` -- netid 3
    //     both times. The 2026-10-31j switch to netid 2 rested on GTBot-JS's
    //     `sendText` (the one reference that uses netid 2 here) and on eight
    //     netid-3 joins that drew silence -- but those were the 14:31/14:49
    //     sessions whose world-select menu never arrived because the
    //     item-data refresh was still inside the login (the 2026-10-31k table);
    //     the channel evidence was contaminated. Measured again 2026-11-05c
    //     with a working seller-token session: four netid-2 joins from the menu
    //     drew the same silence, while the capture's netid-3 join is answered.
    //
    // The capture also shows the client sending `quit_to_exit` (GameMessage)
    // immediately before the join. Only quit when a world is loaded: a fresh
    // login with no world whose first action is a quit lands in the exit
    // state, and the join that follows is ignored (30 s timeout).
    if (quitBeforeJoin(alreadyInWorld)) {
        const core::Status quit =
            sendText(protocol::netid::GameMessage, "action|quit_to_exit\n");
        if (!quit.isOk()) {
            return quit;
        }
    }
    return sendPacket(makeJoinRequest(worldName));
}

void BotConnection::scheduleReconnect() {
    if (!settings_.autoReconnect) {
        return;
    }
    // pumpOnce runs every 5 ms and the socket stays `Failed` until the timer
    // below closes it, so one failure used to schedule a timer per pump: the
    // delay doubled to its cap within a few milliseconds and a pile of timers
    // all closed the socket afterwards. One schedule per failure.
    if (reconnectScheduled_.exchange(true)) {
        return;
    }
    uint32_t delay = reconnectDelayMs_.load();
    if (delay == 0) {
        delay = settings_.reconnectDelayMs;
    }
    const uint32_t doubled = delay * 2;
    reconnectDelayMs_.store(std::min(doubled, settings_.reconnectMaxDelayMs));
    reconnects_.fetch_add(1);

    log(core::LogLevel::Info, "bot %u reconnecting in %u ms (attempt %llu)", botId_, delay,
        static_cast<unsigned long long>(reconnects_.load()));
    if (bus_ != nullptr && owner_ != nullptr) {
        bus_->publish(std::make_shared<BotStateChangedEvent>(botId_, owner_->name(), BotState::InWorld,
                                                              BotState::Reconnecting));
    }
    reactor_.addTimer(delay, 0, [this] {
        gameSocket_.close();
        connected_.store(false);
        if (bus_ != nullptr && owner_ != nullptr) {
            bus_->publish(std::make_shared<BotStateChangedEvent>(botId_, owner_->name(),
                                                                  BotState::Reconnecting,
                                                                  BotState::Created));
        }
    });
}

uint32_t BotConnection::elapsedMs() const noexcept {
    const int64_t start = sessionStartTicks_.load();
    if (start == 0) {
        return 0;
    }
    const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
    const int64_t ticks = now - start;
    // steady_clock counts in nanoseconds on every platform this runs on, but
    // the ratio is taken from the clock itself rather than assumed.
    const int64_t milliseconds =
        ticks * static_cast<int64_t>(std::chrono::milliseconds::period::den) /
        std::chrono::steady_clock::period::den;
    return milliseconds <= 0 ? 0u : static_cast<uint32_t>(milliseconds);
}

void BotConnection::recordPingSample(uint32_t milliseconds) noexcept {
    // A single wild sample must not throw the readout away, so the change is
    // bounded: at most a quarter of the previous value moves per sample.
    const uint32_t previous = pingMs_.load();
    const uint32_t smoothed = previous == 0
                                   ? milliseconds
                                   : previous - (previous * 3u) / 10u + (milliseconds * 3u) / 10u;
    pingMs_.store(smoothed);
}

} // namespace zephyr::bot
