#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Bot/ProxyPool.hpp"

namespace zephyr::bot {

/// Results of an on-demand SOCKS5 proxy test.
struct ProxyCheckOutcome {
    std::string host;
    uint16_t port = 0;
    std::string user;
    bool tcpOk = false;
    bool udpOk = false;
    /// The proxy carried a plain HTTP(S) request to a neutral host. This is a
    /// stronger statement than `tcpOk`: it proves the tunnel actually forwards
    /// application data, not merely that the handshake completed.
    bool httpOk = false;
    /// Growtopia's `server_data.php` answered through the proxy. This is the one
    /// that matters for a bot: a proxy that passes HTTP but whose exit IP
    /// Growtopia refuses (a 403 from the edge) cannot log a bot in. Kept apart
    /// from `httpOk` precisely because the two disagree in the case users hit
    /// most -- a shadowbanned exit.
    bool gtOk = false;
    /// Growtopia host that answered server_data ("www.growtopia1.com" or
    /// "www.growtopia2.com"), empty when gtOk is false. Carried so the panel's
    /// Test can reuse the body checkProxy already paid for instead of fetching
    /// server_data again.
    std::string gtHost;
    /// Server/port parsed from that same server_data body (via parseServerData).
    /// Empty/0 when gtOk is false.
    std::string gtServer;
    uint16_t gtPort = 0;
    uint32_t latencyMs = 0;
    std::string detail;
};

/// Blocking probe. Run it on a worker in response to a manual test.
ProxyCheckOutcome checkProxy(const ProxyEntry& entry, const std::string& password);
/// Fast authenticated UDP ASSOCIATE only; does not prove game/HTTP reachability.
ProxyCheckOutcome checkProxyFast(const ProxyEntry& entry, const std::string& password);

/// Default fan-out for bulk checks. I/O-bound, so this is a socket count, not
/// a CPU count: each entry blocks on network for most of its lifetime.
inline constexpr size_t kDefaultMaxConcurrent = 8;

/// Called from a worker thread as each entry's check finishes, with the
/// entry's index into the input vectors. The callback must be thread-safe
/// (pool writes and probe rows already lock); the UI thread renders the
/// result on the next frame.
using CheckOutcomeCallback =
    std::function<void(size_t index, const ProxyCheckOutcome& outcome)>;

/// Runs `checkProxy` over many entries with bounded concurrency. `passwords`
/// is parallel to `entries` (a short vector reads as empty passwords). Returns
/// one outcome per entry, in input order.
///
/// This is the on-demand bulk check (Test All): it includes the HTTP/GT web
/// legs inside `checkProxy` and must never run on a timer. All worker threads
/// are joined before this returns, so there is no detached work left behind.
std::vector<ProxyCheckOutcome> checkAllParallel(
    const std::vector<ProxyEntry>& entries,
    const std::vector<std::string>& passwords,
    size_t maxConcurrency = kDefaultMaxConcurrent,
    const CheckOutcomeCallback& onDone = {}, bool fast = false);

} // namespace zephyr::bot
