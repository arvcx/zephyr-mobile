#include "Bot/ProxyHealth.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "Game/Net/GrowtopiaLogin.hpp"
#include "Network/HttpClient.hpp"
#include "Network/Socks5.hpp"
#include "Network/Socks5UdpRelay.hpp"

namespace zephyr::bot {

namespace {
/// A neutral HTTPS endpoint for the "does this proxy carry HTTP at all" check.
/// It must be a host Growtopia does not sit behind, so a 403 here means the
/// proxy is broken rather than the exit being blocked by Growtopia's edge.
constexpr const char* kHttpProbeUrl = "https://example.com/";

int64_t unixSecondsNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

/// Runs the HTTP and Growtopia reachability probes through the proxy, filling
/// `outcome.httpOk`, `outcome.gtOk` and the detail line. Separate from the
/// SOCKS5/UDP probe because these are the slow part and a caller may want the
/// fast answer first.
void probeHttpAndGrowtopia(const net::Socks5Options& options, ProxyCheckOutcome& outcome) {
    // Budgets: HTTP 6 s, GT 8 s per host, all three legs in parallel, so the
    // worst case for this function is ~one GT timeout (8 s), not the old sum
    // (15 + 15 + 15 = 45 s). GT at 8 s: measured 2026-11-05, one AWS exit
    // answered growtopia2 in 10.4 s while growtopia1 timed out -- in the old
    // sequential order that 10.4 s run read as a failure only if it was tried
    // first within a 10 s budget. Parallel race makes 8 s safe: the fast host
    // answers first and the slow outlier never gates the verdict. A 403 (edge
    // block) returns in <1 s, so it is unaffected by the smaller budget.
    constexpr uint32_t kHttpProbeTimeoutMs = 6000;
    // Both GT hosts race in parallel and the first valid body wins (10.4 s
    // outlier measured on one host, the other answered), so the per-host
    // budget is the tie-break only: 5 s, not 8. A 403 returns in <1 s, so it
    // never pays this budget.
    constexpr uint32_t kGtProbeTimeoutMs = 5000;

    struct LegResult {
        bool hasValue = false;
        bool ok = false;
        uint32_t statusCode = 0;
        std::string body;
        std::string error;
    };

    LegResult httpResult;
    LegResult gtResults[2];
    const char* gtHosts[2] = {"www.growtopia1.com", "www.growtopia2.com"};
    // TLS legs (Lucifer-style, capture manual-cap.pcapng): parallel ClientHello
    // to login.growtopiagame.com and www.growtopia2.com through the same SOCKS5
    // tunnel. gtOk = at least one TLS handshake succeeds. The server_data POST
    // legs below stay only as a fallback to resolve gtServer/gtPort.
    LegResult tlsResults[2];
    const char* tlsHosts[2] = {"login.growtopiagame.com", "www.growtopia2.com"};

    // HTTP + both GT hosts concurrently, each on its own HttpClient. Options
    // are copied by value into each thread; results land in per-leg slots and
    // threads are joined before this function returns (never detached).
    std::thread httpThread([options, &httpResult] {
        net::HttpClient client;
        client.setProxy(options);
        net::HttpRequest request;
        request.method = net::HttpRequest::Method::Get;
        request.url = kHttpProbeUrl;
        request.timeoutMs = kHttpProbeTimeoutMs;
        const core::Result<net::HttpResponse> response = client.perform(request);
        if (response.hasValue()) {
            httpResult.hasValue = true;
            httpResult.ok = response.value().ok();
            httpResult.statusCode = response.value().statusCode;
            httpResult.body = response.value().body;
        } else {
            httpResult.error = response.error().toString();
        }
    });
    std::thread gtThreads[2];
    for (int index = 0; index < 2; ++index) {
        const std::string host = gtHosts[index];
        gtThreads[index] = std::thread(
            [options, host, index, &gtResults] {
                net::HttpClient client;
                client.setProxy(options);
                net::HttpRequest request;
                request.method = net::HttpRequest::Method::Post;
                request.url = "https://" + host + "/growtopia/server_data.php";
                request.timeoutMs = kGtProbeTimeoutMs;
                // The same agent the real handshake uses. Without it the edge
                // answers 403 to a request that is otherwise identical, which
                // reads as "this exit IP is blocked" -- a verdict about the
                // proxy drawn from a missing header.
                request.userAgent = game::growtopiaConstants().servicesUserAgent;
                request.formFields = {{"platform", "0"},
                                      {"protocol",
                                       std::to_string(game::growtopiaConstants().protocol)},
                                      {"version", game::growtopiaConstants().gameVersion}};
                const core::Result<net::HttpResponse> response = client.perform(request);
                LegResult& result = gtResults[index];
                if (response.hasValue()) {
                    result.hasValue = true;
                    result.ok = response.value().ok();
                    result.statusCode = response.value().statusCode;
                    result.body = response.value().body;
                } else {
                    result.error = response.error().toString();
                }
            });
    }
    std::thread tlsThreads[2];
    for (int index = 0; index < 2; ++index) {
        const std::string host = tlsHosts[index];
        tlsThreads[index] = std::thread(
            [options, host, index, &tlsResults] {
                net::HttpClient client;
                client.setProxy(options);
                net::HttpRequest request;
                request.method = net::HttpRequest::Method::Get;
                request.url = "https://" + host + "/";
                request.timeoutMs = kGtProbeTimeoutMs;
                // No body/UA checks: TLS handshake success is the signal.
                // hasValue (any HTTP status) means ClientHello completed.
                const core::Result<net::HttpResponse> response = client.perform(request);
                LegResult& result = tlsResults[index];
                if (response.hasValue()) {
                    result.hasValue = true;
                    result.ok = response.value().ok();
                    result.statusCode = response.value().statusCode;
                    result.body = response.value().body;
                } else {
                    result.error = response.error().toString();
                }
            });
    }
    httpThread.join();
    gtThreads[0].join();
    gtThreads[1].join();
    tlsThreads[0].join();
    tlsThreads[1].join();

    // 1. Neutral host: proves the tunnel forwards HTTP(S), independent of
    //    anything Growtopia does with the exit IP.
    outcome.httpOk = httpResult.hasValue && httpResult.ok;
    if (!outcome.httpOk) {
        outcome.detail = httpResult.hasValue
                             ? "http: status " + std::to_string(httpResult.statusCode)
                             : "http: " + httpResult.error;
    }

    // 2. TLS legs first (Lucifer-style): gtOk as soon as one TLS handshake
    // succeeds with a non-403 status (403 = Akamai edge-block/shadowban).
    // server_data below only resolves gtServer/gtPort and never gates gtOk.
    bool tlsOk = false;
    std::string tlsDetail;
    for (int index = 0; index < 2; ++index) {
        const LegResult& result = tlsResults[index];
        const char* host = tlsHosts[index];
        if (result.hasValue && result.statusCode != 403) {
            tlsOk = true;
            outcome.gtOk = true;
            outcome.gtHost = host;
            break;
        }
        tlsDetail = result.hasValue
            ? std::string(host) + ": status " + std::to_string(result.statusCode)
            : std::string(host) + ": " + result.error;
    }
    if (tlsOk) {
        tlsDetail.clear();
    }

    // 3. Growtopia server_data fallback: a usable exit answers the pipe-delimited
    //    server list; a shadowbanned one gets a 403 from the edge, which is exactly
    //    the case this check exists to expose -- so a 403 is named, not left as a
    //    bare status number. Parse success fills gtServer/gtPort. Failure here
    //    does not clear gtOk set by the TLS legs.
    //
    //    Which Growtopia host answered last, process-wide. The edge block is per
    //    host AND exit IP (2026-10-27c): many exit IPs reach growtopia2 while
    //    growtopia1 blackholes them. Probing both in parallel removes the
    //    sequential preferred-host burn; the preference is still recorded so
    //    the next check's tie-break (both hosts valid) favours the proven one.
    static std::atomic<int> preferredGtHost{0};
    const int preferred = preferredGtHost.load(std::memory_order_relaxed);
    const int hostOrder[2] = {preferred, preferred == 0 ? 1 : 0};
    std::string growtopiaDetail;
    for (const int index : hostOrder) {
        const LegResult& result = gtResults[index];
        const char* host = gtHosts[index];
        if (result.hasValue && result.ok) {
            const core::Result<game::ServerData> parsed = game::parseServerData(result.body);
            if (parsed.hasValue() && parsed.value().usable()) {
                outcome.gtOk = true;
                if (!tlsOk) outcome.gtHost = host;
                outcome.gtServer = parsed.value().server;
                outcome.gtPort = parsed.value().port;
                preferredGtHost.store(index, std::memory_order_relaxed);
                growtopiaDetail.clear();
                break;
            }
            if (result.body.find("server|") != std::string::npos &&
                result.body.find("port|") != std::string::npos) {
                outcome.gtOk = true;
                if (!tlsOk) outcome.gtHost = host;
                preferredGtHost.store(index, std::memory_order_relaxed);
                growtopiaDetail.clear();
                break;
            }
            growtopiaDetail = std::string(host) + ": unexpected body";
        } else if (!result.hasValue) {
            growtopiaDetail = std::string(host) + ": " + result.error;
        } else if (result.statusCode == 403) {
            growtopiaDetail = std::string(host) + ": 403 - this exit IP is blocked";
        } else {
            growtopiaDetail =
                std::string(host) + ": status " + std::to_string(result.statusCode);
        }
    }
    if (!outcome.gtOk && !growtopiaDetail.empty()) {
        outcome.detail = "growtopia " + growtopiaDetail;
    } else if (!outcome.gtOk && !tlsDetail.empty()) {
        outcome.detail = "growtopia " + tlsDetail;
    }
}
} // namespace

ProxyCheckOutcome checkProxy(const ProxyEntry& entry, const std::string& password) {
    ProxyCheckOutcome outcome;
    outcome.host = entry.host;
    outcome.port = entry.port;
    outcome.user = entry.user;

    net::Socks5Options options;
    options.host = entry.host;
    options.port = entry.port;
    options.username = entry.user;
    options.password = password;
    // Bounded: a health check on an unreachable proxy must not hold a worker
    // for the default connect timeout, or a pool of dead entries starves the
    // scheduler. Bounded but not tiny: 4 s misjudged a slow-but-alive proxy.
    options.timeoutMs = 6000;

    const auto started = std::chrono::steady_clock::now();
    // The probe performs the TCP SOCKS5 handshake (so it also proves the proxy
    // is alive) and asks for a UDP ASSOCIATE. It reaches no further than
    // loopback, so it is harmless.
    const net::ProxyProbeResult probe = net::probeProxyUdp(options);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    outcome.latencyMs = static_cast<uint32_t>(elapsed < 0 ? 0 : elapsed);
    outcome.detail = probe.detail;

    switch (probe.capability) {
    case net::ProxyCapability::UdpCapable:
        // A granted association means the TCP handshake also succeeded.
        outcome.tcpOk = true;
        outcome.udpOk = true;
        break;
    case net::ProxyCapability::NoUdpAssociation:
    case net::ProxyCapability::UdpFiltered:
        // Alive but cannot carry the game. Capable=false, tcpOk=true: the
        // columns have to say "up but no confirmed UDP", not "down". A failed
        // public probe alone cannot prove Growtopia's own UDP port is blocked.
        outcome.tcpOk = true;
        outcome.udpOk = false;
        break;
    case net::ProxyCapability::AuthenticationFailed:
        // Down for our purposes. The socket answered, but a rejected credential
        // cannot carry one byte of a session: every login through it fails closed
        // with SOCKS5_FAILED. Reporting it as alive kept it in rotation (two
        // failures are what marks an entry down) while nothing could use it.
        outcome.tcpOk = false;
        outcome.udpOk = false;
        break;
    case net::ProxyCapability::Unreachable:
    case net::ProxyCapability::Unknown:
        outcome.tcpOk = false;
        outcome.udpOk = false;
        break;
    }

    // Only probe HTTP/Growtopia when the handshake got through: a dead proxy
    // cannot carry HTTP either, and probing would just add three timeouts to
    // every dead entry's check.
    if (outcome.tcpOk) {
        probeHttpAndGrowtopia(options, outcome);
    }
    return outcome;
}

ProxyCheckOutcome checkProxyFast(const ProxyEntry& entry, const std::string& password) {
    ProxyCheckOutcome out;out.host=entry.host;out.port=entry.port;out.user=entry.user;
    net::Socks5Options options;options.host=entry.host;options.port=entry.port;
    options.username=entry.user;options.password=password;options.timeoutMs=1500;
    const auto started=std::chrono::steady_clock::now();
    net::Socks5UdpRelay relay;
    out.udpOk=relay.startAssociation(options);
    out.tcpOk=out.udpOk || relay.probe().capability==net::ProxyCapability::NoUdpAssociation;
    out.latencyMs=static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-started).count());
    out.detail=out.udpOk?"SOCKS5 authentication and UDP association OK; game/HTTP not tested":relay.lastError();
    relay.stop();
    return out;
}

std::vector<ProxyCheckOutcome> checkAllParallel(
    const std::vector<ProxyEntry>& entries,
    const std::vector<std::string>& passwords,
    size_t maxConcurrency,
    const CheckOutcomeCallback& onDone, bool fast) {
    std::vector<ProxyCheckOutcome> outcomes(entries.size());
    if (entries.empty()) {
        return outcomes;
    }
    // One worker per in-flight entry, capped so a 100-entry pool does not
    // open 100 sockets at once. Workers pull the next index from an atomic
    // counter (work-stealing by index) instead of bursting N threads at once,
    // and each writes only its own `outcomes[index]` slot, so the result
    // vector needs no lock beyond the join below.
    const size_t workerCount = std::min(maxConcurrency == 0 ? size_t{1} : maxConcurrency,
                                        entries.size());
    std::atomic<size_t> next{0};
    std::vector<std::thread> workers;
    workers.reserve(workerCount);
    for (size_t w = 0; w < workerCount; ++w) {
        workers.emplace_back([&] {
            for (;;) {
                const size_t index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= entries.size()) {
                    break;
                }
                const std::string password =
                    index < passwords.size() ? passwords[index] : std::string{};
                outcomes[index] = fast ? checkProxyFast(entries[index], password) : checkProxy(entries[index], password);
                if (onDone) {
                    onDone(index, outcomes[index]);
                }
            }
        });
    }
    for (std::thread& worker : workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    return outcomes;
}

} // namespace zephyr::bot
