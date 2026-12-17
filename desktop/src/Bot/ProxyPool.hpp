#pragma once

// Proxy pool and automatic assignment (PRD2 F-23).
//
// The reason this exists: running twenty bots through one proxy is the same as
// running one bot twenty times. Each needs its own address, and a user with a
// hundred-line proxy list should not have to paste one into twenty forms.
//
// Three decisions are load-bearing and each was got wrong first:
//
//  1. **Passwords never go in the pool file.** The file holds
//     `host:port:user` and the password is looked up in SecureStorage under a
//     key derived from host, port and user. A pool file is the thing most likely
//     to be shared, screenshotted or pasted into a chat, and a pool of plain
//     passwords is a credential leak with an extra step.
//  2. **Sticky is the default.** Round-robin moves a bot's address between
//     reconnects, which invalidates the server's session for that address and
//     looks like a ban. Sticky assigns once and keeps the pairing.
//  3. **An empty pool is not an error.** It means "no proxies configured", and
//     bots run direct. Only a pool that is populated but exhausted is a failure.

#include <cstdint>
#include <mutex>
#include <string_view>
#include <utility>
#include <span>
#include <string>
#include <vector>

#include "Core/Error.hpp"
#include "Core/Json.hpp"

namespace zephyr::bot {

using core::Result;

class Bot;
struct ProxyCheckOutcome;

/// One proxy in the pool. The password is deliberately not here.
struct ProxyEntry {
    std::string host;
    uint16_t port = 0;
    std::string user;
    /// Key under which the password lives in SecureStorage.
    std::string credentialKey;
    /// Set by the UDP capability probe (PRD2 F-22). A proxy that cannot carry
    /// the game must not be handed to a bot that needs the game.
    bool udpCapable = false;
    bool probed = false;
    bool quickChecked = false;
    uint32_t latencyMs = 0;
    uint32_t consecutiveFailures = 0;

    /// Whether the TCP SOCKS5 handshake succeeded on the last check. This is the
    /// "is the proxy alive at all" signal, and it is separate from `udpCapable`
    /// on purpose: a proxy that answers TCP but refuses UDP ASSOCIATE is a
    /// working HTTP proxy and a useless game proxy, and the table has to show
    /// both columns to tell those apart (PRD2 §7.6).
    bool tcpOk = false;
    /// Set by the proxy check: a neutral HTTPS request went through. Tells a
    /// proxy that forwards data from one that only completes the handshake.
    bool httpOk = false;
    /// Set by a manual test: Growtopia's `server_data.php` answered through
    /// the proxy. False with `httpOk` true is exactly a shadowbanned exit IP.
    bool gtReachableNow = false;
    /// Unix seconds of the last completed check, or 0 when never checked. The
    /// table's "Last check" column reads this.
    int64_t lastCheckUnix = 0;
    /// Set only by the on-demand GT reachability test: an ENet handshake to the
    /// game server through the relay.
    bool gtReachable = false;
    bool gtProbed = false;

    /// Two letter ISO country code of the proxy's address, from the on-demand
    /// geo lookup (`Bot/ProxyGeo.hpp`). Empty means "not looked up, or the
    /// service had no answer" -- the table renders both as an empty cell rather
    /// than inventing a code, and the lookup is never periodic because it sends
    /// the address to a third party.
    std::string country;

    [[nodiscard]] bool valid() const noexcept { return !host.empty() && port != 0; }
    /// host:port, or host:port:user when there is one. Never the password.
    [[nodiscard]] std::string describe() const;
    /// identifies it, so re-importing the same file finds the same password.
    [[nodiscard]] static std::string makeCredentialKey(const std::string& host, uint16_t port,
                                                       const std::string& user);

    /// A proxy is offered to a bot only while it is not considered down. An
    /// entry that has never been checked is not down: requiring a probe first
    /// would make the pool unusable until somebody pressed the button. Two
    /// failures is the documented point at which it is treated as down
    /// (PRD2 §7.6: "down after 2 to 3 consecutive failures").
    ///
    /// The count alone is the test: it only ever rises on a failure, so an entry
    /// that has never failed is not down whatever else is unknown about it. The
    /// old `probed &&` guard meant a proxy whose *connection* failed every time
    /// was still handed out, because `probed` is only set by a health check or a
    /// probe, and a failed connect is neither.
    [[nodiscard]] bool isDown() const noexcept { return consecutiveFailures >= 2; }
};

/// How a bot gets its proxy when it does not name one.
enum class ProxyAssignment : uint8_t {
    Sticky = 0,      ///< assigned once, kept until it fails
    RoundRobin,      ///< next entry each time one is needed
};

const char* toString(ProxyAssignment mode) noexcept;
Result<ProxyAssignment> proxyAssignmentFromString(std::string_view value);

/// Shared pool of upstream SOCKS5 endpoints.
class ProxyPool {
public:
    ProxyPool() = default;

    /// Parses `host:port[:user[:password]]` lines, ignoring blanks and `#`
    /// comments. The password, when given, is returned in `passwords` keyed by
    /// the entry's credential key so the caller can store it in SecureStorage
    /// rather than in the file.
    Result<size_t> importText(std::string_view text,
                              std::vector<std::pair<std::string, std::string>>* passwords = nullptr);
    /// Adds one entry, replacing an existing one with the same host, port and
    /// user. Returns false when it was already present.
    bool add(ProxyEntry entry);
    void clear() {
        std::lock_guard lock(mutex_);
        entries_.clear();
        assignments_.clear();
        cursor_ = 0;
    }
    void remove(const std::string& host, uint16_t port, const std::string& user);

    [[nodiscard]] size_t size() const;
    [[nodiscard]] std::vector<ProxyEntry> entries() const;
    [[nodiscard]] bool empty() const { return size() == 0; }

    /// Entries that answered a probe and can carry the game. An unprobed entry
    /// counts as capable: requiring a probe before use would make the pool
    /// unusable until someone pressed the button, and `probe()` is what the UI
    /// calls.
    [[nodiscard]] std::vector<ProxyEntry> udpCapable() const;

    /// Reserves an available proxy. Configured endpoints include persisted and
    /// manually configured routes, in credential-key format with an empty user.
    [[nodiscard]] Result<ProxyEntry> assign(
        uint32_t botId, ProxyAssignment mode, std::span<const std::string> configuredEndpoints = {});
    /// The proxy a bot was given, or an error when it has none.
    [[nodiscard]] Result<ProxyEntry> assignedTo(uint32_t botId) const;
    void release(uint32_t botId);

    /// Records a pairing that already exists in a bot's saved config.
    ///
    /// A bot whose `proxy_from_pool` entry is still in the pool skips
    /// `assign()` on restart, because the saved host/port is already the answer.
    /// Without this the assignment table stays empty after a restart, so the
    /// per-proxy capacity check cannot see those bots and a fresh batch can push
    /// one endpoint past `bots_per_proxy`. Returns the entry it matched, or an
    /// error when the endpoint is not in the pool.
    [[nodiscard]] Result<ProxyEntry> reserve(uint32_t botId, const std::string& host, uint16_t port,
                                             const std::string& user);

    /// Records a probe result.
    void noteProbe(const std::string& host, uint16_t port, bool udpCapable, uint32_t latencyMs);
    /// Records a failure, so an entry that has been failing stops being offered.
    void noteFailure(const std::string& host, uint16_t port);
    void recordQuickCheck(const ProxyCheckOutcome& outcome);

    /// Records a full health-check outcome: TCP handshake, UDP ASSOCIATE and
    /// round-trip latency, plus the wall-clock time. A check that reached the
    /// proxy but failed the association clears `consecutiveFailures` (the proxy
    /// is alive) while leaving `udpCapable` false, so a TCP-only proxy is not
    /// marked down -- it is marked incapable, which is a different thing and has
    /// a different column.
    void recordCheck(const std::string& host, uint16_t port, const std::string& user,
                     bool tcpOk, bool udpOk,
                     uint32_t latencyMs, int64_t unixSeconds, bool httpOk = false,
                     bool gtOk = false);
    /// Only a game ServerHello may mark GT reachable. Web checks cannot do so.
    void recordGtProbe(const std::string& host, uint16_t port, const std::string& user,
                       bool reachable);
    /// Records the on-demand GT reachability result.
    /// code is ignored rather than stored, so a failed lookup never erases a
    /// country that was already known.
    void recordCountry(const std::string& host, uint16_t port, const std::string& code);

    /// The entry for a host:port, or an error when it is not in the pool.
    [[nodiscard]] Result<ProxyEntry> find(const std::string& host, uint16_t port) const;

    void setMode(ProxyAssignment mode) { mode_ = mode; }
    [[nodiscard]] ProxyAssignment mode() const noexcept { return mode_; }

    static constexpr int kDefaultBotsPerProxy = 5;
    static constexpr int kMaxBotsPerProxy = 1000;
    void setBotsPerProxy(int limit);
    [[nodiscard]] int botsPerProxy() const;

    [[nodiscard]] core::JsonValue toJson() const;
    /// Loads the pool into `out`, replacing its contents. An out-parameter
    /// rather than a returned pool because this class holds a mutex and is
    /// therefore neither copyable nor movable, and a `Result<ProxyPool>` return
    /// would need exactly that.
    core::Status loadFromJson(const core::JsonValue& value);

private:
    mutable std::mutex mutex_;
    std::vector<ProxyEntry> entries_;
    std::vector<std::pair<uint32_t, size_t>> assignments_;  ///< botId, index
    ProxyAssignment mode_ = ProxyAssignment::Sticky;
    int botsPerProxy_ = kDefaultBotsPerProxy;
    uint32_t cursor_ = 0;
};

} // namespace zephyr::bot
