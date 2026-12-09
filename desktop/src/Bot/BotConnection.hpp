#pragma once

// Bot network session.
//
// Owns the TCP login socket, the ENet game socket, the de-framer and the packet
// dispatch table. Everything runs on the bot's own network thread through a
// Reactor, so no connection logic ever executes on the UI thread.

#include <atomic>
#include <span>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "Bot/BotCredentials.hpp"
#include "Bot/BotState.hpp"
#include "Core/Error.hpp"
#include "Core/EventBus.hpp"
#include "Core/Logger.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"
#include "Network/ENetEventWrapper.hpp"
#include "Network/Reactor.hpp"
#include "Network/Socket.hpp"
#include "Network/Socks5.hpp"
#include "Protocol/GamePacket.hpp"
#include "Protocol/GameUpdatePacket.hpp"
#include "Protocol/VariantList.hpp"

namespace zephyr::bot {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

class Bot;
class LoginGate;

/// The process-wide login gate. Every bot's web handshake goes through it, so
/// the account is never hit by concurrent logins (F-02b).
///
/// Exposed so a settings screen can show why a bot is not logging in, and so a
/// test can reset it between cases. Callers do not create their own: a second
/// gate would defeat the serialisation, which is the whole point.
LoginGate& sharedLoginGate();

struct ConnectionSettings {
    std::string loginHost = "growtopia1.com";
    uint16_t gamePort = 1702;
    uint32_t connectTimeoutMs = 10000;
    uint32_t keepAliveMs = 4000;
    uint32_t reconnectDelayMs = 5000;
    uint32_t reconnectMaxDelayMs = 60000;
    bool autoReconnect = true;
    bool useSocks5 = false;
    net::Socks5Options socks5{};
    bool ignoreHostsFile = false;
};

struct ConnectionStats {
    uint64_t packetsSent = 0;
    uint64_t packetsReceived = 0;
    uint64_t bytesSent = 0;
    uint64_t bytesReceived = 0;
    uint64_t reconnects = 0;
    uint32_t pingMs = 0;
    std::string serverHost;
    uint16_t serverPort = 0;
};

/// Handles one CallFunction. The name is the game's own string, taken from the
/// first variant of the call; the payload is the rest of the variant list.
///
/// CallFunction is where gameplay events actually live: "a player joined", "the
/// local player's data changed" and so on all arrive as a GameUpdatePacket of
/// type kCallFunction whose first variant is the function name. They are not
/// outer frame types, and treating them as such is what the old Zephyr code
/// did.
using CallFunctionHandler = std::function<void(std::string_view name,
                                                const protocol::VariantList& payload)>;

/// Handles a decoded GameUpdatePacket. These carry their own binary header, so
/// they need the whole packet rather than just the object data.
using GameUpdateHandler = std::function<void(const protocol::GameUpdatePacket& update)>;

class BotConnection {
public:
    BotConnection(Bot* owner, uint32_t botId);
    ~BotConnection();

    BotConnection(const BotConnection&) = delete;
    BotConnection& operator=(const BotConnection&) = delete;

    void setEventBus(core::EventBus* bus) { bus_ = bus; }
    void setCallFunctionHandler(CallFunctionHandler handler) {
        callFunctionHandler_ = std::move(handler);
    }
    void setGameUpdateHandler(GameUpdateHandler handler) { gameUpdateHandler_ = std::move(handler); }

    /// One `netid::Text` / `netid::GameMessage` frame from a live session.
    ///
    /// Handed up rather than acted on here because the frames that matter --
    /// `action|logon_fail` with the `action|log` message that says why, and
    /// `action|request_token` -- need the state machine, and because ending a
    /// session from this callback would join the reactor thread it is running
    /// on. The owner defers the action to its own tick.
    using ServerTextHandler = std::function<void(const std::string& text)>;
    void setServerTextHandler(ServerTextHandler handler) {
        serverTextHandler_ = std::move(handler);
    }

    void setTrackHandler(ServerTextHandler handler) { trackHandler_ = std::move(handler); }

    /// Where this connection's own progress messages go. The owning Bot routes
    /// them into its per-bot log and the shared logger; with no sink set (a bare
    /// connection in a test) they fall back to the shared logger alone. It is a
    /// callback rather than a Bot* so the connection can be exercised without an
    /// owner.
    using LogSink = std::function<void(core::LogLevel, const std::string&)>;
    void setLogSink(LogSink sink) { logSink_ = std::move(sink); }

    /// The *client console* stream: the lines the real Growtopia client prints
    /// at the same moments this connection performs the same steps ("Getting
    /// Server Address...", "Located server, connecting...", "Logging on x...").
    /// Kept apart from the log sink because the audiences differ: the log sink is
    /// the engine's diagnostic trail, this one is what the game's own console
    /// would have shown, and the bot detail page shows them as two views.
    /// Nothing is invented here -- a line is emitted only at the step whose
    /// client-side wording it is, and a step Zephyr does not perform produces no
    /// line at all.
    void setConsoleSink(LogSink sink) { consoleSink_ = std::move(sink); }

    /// Every frame this session reads or sends, for the wire view of the bot's
    /// own log. A callback rather than a log call because the Bot owns both the
    /// ring and the per-frame-type gates, and a connection must not know about
    /// either. `outgoing` is true for a frame this bot sent.
    using PacketSink = std::function<void(bool outgoing, const protocol::GamePacket&)>;
    void setPacketSink(PacketSink sink) { packetSink_ = std::move(sink); }

    /// Arms the wire sink for `lease`. A lease rather than a plain flag because
    /// the viewer re-arms it every frame it is on screen: when it stops drawing
    /// -- a tab switch, another bot, the window closing -- the lease runs out on
    /// its own, instead of a flag left on by whichever path forgot to clear it.
    /// Capture costs a formatted line per frame, so on a fleet that difference is
    /// the whole point.
    void armPacketCapture(std::chrono::milliseconds lease);
    void applySettings(const ConnectionSettings& settings);
    void setDiscoveryFallbacks(std::vector<net::Socks5Options> routes);
    [[nodiscard]] std::string discoveryRoute() const;
    [[nodiscard]] const ConnectionSettings& settings() const noexcept { return settings_; }

    /// Performs login + game connect. Blocks until the session is established
    /// or the attempt fails; called from the bot's network thread.
    ///
    /// When the game server refuses with a required client update, the current
    /// build is read from the store and the login is retried once with it: the
    /// version is baked into the web handshake (server_data, dashboard, klv), so
    /// there is nothing else to change and no partial fix.
    Status connect(const BotCredentials& credentials);

    /// Closes both sockets and stops the reactor thread.
    void disconnect(DisconnectReason reason, std::string detail = {});

    [[nodiscard]] bool connected() const noexcept { return connected_.load(); }
    [[nodiscard]] bool connecting() const noexcept { return connecting_.load(); }
    [[nodiscard]] std::string authenticatedLtoken() const;
    /// True once after the reactor saw the game socket leave Connected, i.e. the
    /// server ended the session. Consumed on the bot's own thread, which is what
    /// moves the bot's state; a bool that merely mirrored `connected()` would
    /// fire for a bot that never had a socket at all (a test fixture).
    [[nodiscard]] bool consumeSessionLoss() noexcept { return sessionLost_.exchange(false); }
    /// connect did not hit a refusal. Bot::start reads this to set its own
    /// category-aware cooldown (Mori bot/core.rs::logon_fail).
    [[nodiscard]] game::LoginCooldown refusalCooldown() const;
    void clearRefusalCooldown();
    [[nodiscard]] const Session& session() const noexcept { return session_; }
    [[nodiscard]] ConnectionStats stats() const;
    [[nodiscard]] uint32_t pingMs() const noexcept { return pingMs_.load(); }

    /// The persistent ENet wrapper. Observers can subscribe before connect() so
    /// lifecycle and packet events from the initial handshake are not missed.
    [[nodiscard]] net::ENetEventWrapper* eventWrapper() noexcept {
        return &gameSocket_;
    }
    [[nodiscard]] const net::ENetEventWrapper* eventWrapper() const noexcept {
        return &gameSocket_;
    }

    /// Sends a variant payload as the given outer message type.
    core::Status send(protocol::NetId netId, const protocol::VariantList& payload);
    /// Sends NUL terminated pipe format text as a Text or GameMessage frame.
    /// This is how the login and the redirect answers are put on the wire.
    core::Status sendText(protocol::NetId netId, std::string_view body);
    core::Status sendPacket(const protocol::GamePacket& packet);
    /// Sends a pre-built update packet (the common case for actions).
    core::Status sendUpdate(const protocol::GameUpdatePacket& update);

    /// Requests a world join. The world payload arrives asynchronously.
    core::Status joinWorld(std::string_view worldName, bool alreadyInWorld);
    // A quit is only meaningful when a world is loaded. A fresh login with no
    // world that quits first ends in the exit state and its join is ignored.
    [[nodiscard]] static bool quitBeforeJoin(bool alreadyInWorld) noexcept { return alreadyInWorld; }
    /// Asks the server to resend the item data (`action|refresh_item_data`).
    /// The Inventory tab calls this when the bag has not arrived; the server
    /// answers with SEND_ITEM_DATABASE and, on 2026-10-31 sessions, the bag.
    core::Status requestItemData();
    /// The exact frame a world join puts on the wire. Public and static for the
    /// same reason buildLoginGreeting is: no suite here opens a socket, so the
    /// channel (Text, not GameMessage), the upper-cased name and the absent
    /// trailing bar are pinned as a pure function.
    [[nodiscard]] static protocol::GamePacket makeJoinRequest(std::string_view worldName);
    [[nodiscard]] static protocol::GamePacket makeEnterGameRequest(bool worldEntry);
    [[nodiscard]] static std::string formatLtoken(std::string_view token, std::string_view rid,
                                                  std::string_view mac, std::string_view wk);

    /// Scheduled work, run on the network thread: ping, keep alive, reconnect.
    void start();
    void stop();

    /// Tells every live session's game server that it is closing, so the server
    /// drops the bots now instead of holding them "online" until its own
    /// timeout. Called from the crash handler (registered by Application); best
    /// effort, never blocks on a registry lock the dying thread may hold.
    static void disconnectAllNow();


    /// Clears a stop request. Owned by the bot's own `start()`, because a flag
    /// cleared where a connection is opened erases a Stop pressed while the
    /// login was still queued at the shared gate, and the login then proceeds
    /// for a user who already said no.
    void clearStopRequest() { stopRequested_.store(false); }
    [[nodiscard]] bool stopRequested() const noexcept { return stopRequested_.load(); }

    /// Drives one iteration of the network loop. Used by the reactor thread and
    /// directly in tests.
    void pumpOnce();

    void setBotPointer(Bot* owner) { owner_ = owner; }

    /// Milliseconds since the session was established. The server stamps its
    /// PingRequest with its own counter; comparing the two is how the game
    /// itself derives latency, so this must start at the same point the
    /// session does.
    [[nodiscard]] uint32_t elapsedMs() const noexcept;

    /// Records a latency sample, smoothed so the readout does not flicker.
    void recordPingSample(uint32_t milliseconds) noexcept;

    /// Mean ENet round trip in ms (Mori parity: host.peer_rtt). 0 = not
    /// measured. Reactor/pump thread only -- same thread as service().
    [[nodiscard]] uint32_t peerRttMs() const noexcept {
        return gameSocket_.underlying().peerRttMs();
    }

    [[nodiscard]] net::Reactor& reactor() { return reactor_; }

    /// A pending `OnSendToServer` redirect. The server sends one instead of
    /// accepting the login when the account has to be moved to a door server,
    /// and the answer is a different, much longer text packet than the login.
    struct PendingRedirect {
        std::string server;
        uint16_t port = 0;
        std::string token;
        std::string user;
        std::string doorId;
        std::string uuid;
        int32_t lmode = 0;
        std::string tankIdName;
        /// The ltoken fields, split out of the `token|rid|mac|wk` string the
        /// checktoken step returns. The redirect echoes all four.
        std::string ltoken;
        std::string rid;
        std::string mac;
        std::string wk;
        int32_t hash = 0;
        int32_t hash2 = 0;
        std::string country;
        std::string meta;
        /// The client identity this session presents on the door server. It has
        /// to be the one hop 0 already presented, or the door answers nothing:
        /// see `buildRedirectPacket`.
        std::string platformIds;
        std::string deviceVersion;
    };

    /// Builds the answer to a redirect. This is not the login text: roughly
    /// thirty fields are added, all of them echoing values the web handshake
    /// already established. The protocol is the same one the first login used
    /// (227 on the captured 5.61 client).
    [[nodiscard]] std::string buildRedirectPacket(const PendingRedirect& redirect) const;

    /// Builds the answer to the first ServerHello. Both clients carry `adc`; a
    /// mobile one also names `game_version` and `deviceVersion`, which a
    /// desktop session does not. Static so the wire form is pinned by a test
    /// with no socket.
    [[nodiscard]] static std::string buildLoginGreeting(std::string_view protocol,
                                                        std::string_view token,
                                                        std::string_view platformIds,
                                                        std::string_view gameVersion,
                                                        std::string_view deviceVersion, bool mobile,
                                                        std::span<const std::pair<std::string,std::string>> fields = {});
    void setIdentityRefresh(std::function<void(bool)> refresh) { identityRefresh_=std::move(refresh); }

    /// The device identity a redirect answers the door with.
    struct RedirectIdentity {
        std::string rid;
        std::string mac;
        std::string wk;
        int32_t hash = 0;
        int32_t hash2 = 0;
    };

    /// Resolves the identity a redirect presents. The `token|rid|mac|wk` form
    /// wins when the ltoken carries one; otherwise the identity the web
    /// handshake presented (the bot's stored device, or the one checktoken
    /// generated) is reused, and only a redirect with no handshake behind it
    /// generates a fresh one. Minting a new device at the door is exactly the
    /// churn a login is refused for. `hash2` echoes the session's, because a
    /// real client does not roll a new value mid-session. Static and pure so
    /// the precedence is pinned by a test with no socket.
    [[nodiscard]] static RedirectIdentity redirectIdentityFor(std::string_view ltoken,
                                                              std::string_view sessionRid,
                                                              std::string_view sessionMac,
                                                              std::string_view sessionWk,
                                                              int32_t sessionHash2);

    /// True when a checktoken refresh failure means the token itself is dead
    /// (the server answered but not with a new token), so sending the stale
    /// token on ENet would only spend a login and earn a soft-block strike.
    /// Network errors are false: a fresh token may still work. Static and pure
    /// so the split is pinned by a test with no socket.
    [[nodiscard]] static bool refreshFailureIsTerminal(std::string_view errorText);

    /// Applies `redirectIdentityFor` to `redirect` and fills the rest of the
    /// redirect from the session (ltoken, meta, country, platform identity).
    void applyRedirectIdentity(PendingRedirect& redirect) const;

    /// Consumes a CallFunction named `OnSendToServer`. `data` is the whole
    /// object list, so the function name is still variant 0 and the arguments
    /// are 1 to 6. Returns true when a redirect was stored, so the caller knows
    /// the login loop should keep waiting for the ServerHello on the new host.
    bool handleSendToServer(const protocol::VariantList& data);

    /// Reconnects the ENet socket to `host:port` and waits for its ServerHello,
    /// then answers it with `text`. The whole handshake, because the redirect
    /// only works if the answer arrives after that host's own ServerHello.
    /// Answers the logon-accepted CallFunction with `action|enter_game`.
    /// Idempotent: the login state machine and the packet dispatcher can both
    /// reach it, and answering twice would send the action twice.
    core::Status acknowledgeLogon();

    /// Moves the socket to a redirect target. It does not greet: the caller
    /// owns the ServerHello exchange on the single deframer it is already
    /// reading.
    core::Status reconnectTo(const std::string& host, uint16_t port);

    /// Follows an `OnSendToServer` that arrives *after* the login is accepted.
    /// A world join can be answered with a redirect to the sub-server that hosts
    /// the world (the retail client captured in GTProxy is redirected exactly
    /// this way when joining GM1AL). GTBot-JS and SylphieJS handle
    /// `OnSendToServer` at any moment, not only during the ltoken exchange;
    /// performLogin only covers the login phase, so this is the reactive path.
    /// Safest on the reactor thread: it closes and reopens the game socket.
    core::Status followRedirect(const protocol::VariantList& data);

private:
    /// The per-connection half of disconnectAllNow: send the ENet DISCONNECT
    /// and flush it. Takes no locks and joins nothing, because it runs from a
    /// thread that may be crashing.
    void disconnectNow();

    /// One whole attempt: web handshake, ENet connect, login. `connect` wraps
    /// this so a required client update can be adopted and retried once.
    core::Status connectOnce(const BotCredentials& credentials);

    /// Reads the build the stores publish and adopts it when the game server has
    /// just demanded an update. True only when the version actually changed, so
    /// a store answer the server still refuses cannot start a retry loop.
    bool adoptTheVersionTheServerDemands();

    core::Status performLogin(const BotCredentials& credentials);
    void onGameReadable();
    void scheduleReconnect();
    void publishError(const core::Error& error);
    /// Formats one progress message and sends it to the owner's sink (the bot's
    /// per-bot log), or to the shared logger when there is no sink.
    void log(core::LogLevel level, const char* fmt, ...)
#if defined(__GNUC__)
        __attribute__((format(printf, 3, 4)))
#endif
        ;
    /// Emits one line on the client-console sink. No level: every one of these
    /// lines is something the game prints unconditionally at that step.
    void console(const char* fmt, ...)
#if defined(__GNUC__)
        __attribute__((format(printf, 2, 3)))
#endif
        ;
    bool dispatch(const protocol::GamePacket& packet);
    /// Hands one frame to the wire sink when capture is armed. Swallows anything
    /// the sink throws: a viewer's formatter must never drop a session.
    void emitPacket(bool outgoing, const protocol::GamePacket& packet);

    Bot* owner_ = nullptr;
    uint32_t botId_ = 0;
    core::EventBus* bus_ = nullptr;
    LogSink logSink_;
    LogSink consoleSink_;
    std::function<void(bool)> identityRefresh_; // Installed once before the bot can start.
    PacketSink packetSink_;
    /// Steady clock the capture lease expires at. 0 means disarmed.
    std::atomic<int64_t> captureUntilMs_{0};
    CallFunctionHandler callFunctionHandler_;
    GameUpdateHandler gameUpdateHandler_;
    ServerTextHandler serverTextHandler_;
    ServerTextHandler trackHandler_;

    ConnectionSettings settings_;
    mutable std::mutex discoveryMutex_;
    std::vector<net::Socks5Options> discoveryFallbacks_;
    bool discoveryFailover_ = false;
    std::string discoveryRoute_;
    Session session_;
    /// The id the server assigns in its ServerHello; the session is keyed on it.
    core::Error lastError_;
    /// The cooldown the last game-server refusal asked for, set when a refusal
    /// text is parsed during the login. Read once by Bot::start after a failed
    /// connect so the next attempt waits the right amount. Guarded because the
    /// login thread writes it while the tick/UI thread reads it.
    mutable std::mutex refusalMutex_;
    game::LoginCooldown lastRefusal_{};

    /// Only the game socket is used now. The ltoken handshake happens over HTTP
    /// before the socket is opened, so there is no separate login socket left.
    net::ENetEventWrapper gameSocket_;
    /// Frames the login loop read but does not act on itself (a SendInventoryState
    /// arriving before the logon-accepted, a State packet, anything that is not a
    /// CallFunction). performLogin used to drop them with a bare `continue`, and
    /// the server sends the bag exactly once per session -- so a frame dropped
    /// there was gone. They are dispatched by the reactor's first read instead.
    /// Written and handed off on the login thread, read on the reactor thread,
    /// with `start()` between the two; no lock needed.
    std::vector<protocol::GamePacket> loginBacklog_;
    net::Reactor reactor_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> connecting_{false};
    /// Set by `pumpOnce` when the socket leaves Connected, consumed by
    /// `Bot::tick` through `consumeSessionLoss()`.
    std::atomic<bool> sessionLost_{false};
    std::atomic<bool> stopRequested_{false};
    /// steady_clock ticks of the session start, 0 when there is no session.
    std::atomic<int64_t> sessionStartTicks_{0};

    /// Set when the server asked for a door, consumed by the next ServerHello.
    std::optional<PendingRedirect> pendingRedirect_;
    /// Set by followRedirect when a redirect arrives after login. The next
    /// ServerHello belongs to the new host and must be answered with the redirect
    /// packet instead of the ltoken login; performLogin only owns the login-phase
    /// exchange, so the reactor needs this flag to know to greet.
    std::atomic<bool> answerRedirectOnHello_{false};
    std::atomic<bool> enterGameSent_{false};
    /// The logon being answered is the world-entry one (the join's
    /// OnSendToServer, lmode 3): its enter_game carries the two extra fields
    /// the captured 5.61 client sends at its subserver. Set by followRedirect,
    /// consumed by acknowledgeLogon.
    std::atomic<bool> worldEntryLogon_{false};
    // The last redirect token and uuid, carried across hops because the server
    // sends a negative token and an empty uuid to mean "reuse the previous one".
    std::string lastRedirectToken_;
    std::string lastRedirectUuid_;
    /// server_data's meta, needed to build a redirect answer.
    std::string meta_;
    /// The `platformID` and `deviceVersion` this session presents. Set once by
    /// performLogin and echoed by every redirect hop, because the door server
    /// refuses a session whose second packet names a different client than the
    /// first one did (a mobile account that arrives as a desktop client gets
    /// `OnOverrideGDPRFromServer` and `OnSetRoleSkinsAndTitles` and then silence
    /// instead of the logon-accepted).
    std::string sessionPlatformIds_;
    std::string sessionDeviceVersion_;
    /// The device identity the web handshake presented. A redirect has to echo
    /// it: restoring the bot's saved rid/mac/wk and then answering the door
    /// with freshly generated ones made one login arrive as two different
    /// machines. Captured from the authenticator once the handshake is done;
    /// empty until then, so a redirect with nothing behind it still generates.
    std::string sessionRid_;
    std::string sessionMac_;
    std::string sessionWk_;
    int32_t sessionHash2_ = 0;
    game::GrowtopiaConstants sessionClient_ = game::growtopiaConstants();

    mutable std::mutex mutex_;
    std::string authenticatedLtoken_;
    std::atomic<uint64_t> packetsSent_{0};
    std::atomic<uint64_t> packetsReceived_{0};
    std::atomic<uint64_t> bytesSent_{0};
    std::atomic<uint64_t> bytesReceived_{0};
    std::atomic<uint64_t> reconnects_{0};
    std::atomic<uint32_t> pingMs_{0};
    std::atomic<uint32_t> reconnectDelayMs_{0};
    /// One reconnect scheduled per socket failure; see scheduleReconnect.
    std::atomic<bool> reconnectScheduled_{false};
};

} // namespace zephyr::bot
