#include "Bot/BotProxyStatus.hpp"

namespace zephyr::bot {

const char* toString(ProxyLinkState state) noexcept {
    switch (state) {
    case ProxyLinkState::NotConnected:
        return "Not connected";
    case ProxyLinkState::Proxied:
        return "Proxied";
    case ProxyLinkState::Direct:
        return "Direct";
    case ProxyLinkState::ProxyDown:
        return "Proxy down";
    }
    return "Unknown";
}

namespace {

/// host:port for an entry, or the snapshot's own configured string. Kept local
/// so both the pool entry and the "would be used" path render identically.
std::string hostPort(const std::string& host, uint16_t port) {
    if (host.empty() || port == 0) {
        return {};
    }
    return host + ':' + std::to_string(port);
}

} // namespace

BotProxyStatus resolveProxyStatus(const BotSnapshot& snapshot, const ProxyPool& pool) {
    BotProxyStatus out;

    // The pool entry a bot was assigned, if the pool is what gave it its proxy.
    // `assignedTo` returns an error when there is no assignment, which is the
    // normal case for a bot with an explicit config proxy or no proxy at all --
    // it is not a failure here. Unused unless the down-check below needs it.
    bool assignedDown = false;
    std::string assignedHost;
    if (const Result<ProxyEntry> assigned = pool.assignedTo(snapshot.id); !assigned.hasError()) {
        const ProxyEntry& entry = assigned.value();
        assignedHost = hostPort(entry.host, entry.port);
        assignedDown = entry.isDown();
    }

    const bool configuredForProxy = snapshot.socks5 || !snapshot.proxy.empty();

    // 1. Live and proxied wins: the session is provably through the proxy.
    if (snapshot.socks5) {
        out.state = ProxyLinkState::Proxied;
        out.host = snapshot.activeProxy.empty() ? snapshot.proxy : snapshot.activeProxy;
        return out;
    }

    // 2. Configured for a proxy that is known bad. This is a fault, never
    //    "direct": falling back to a direct connection would leak the real IP.
    if (configuredForProxy && assignedDown) {
        out.state = ProxyLinkState::ProxyDown;
        out.host = assignedHost.empty() ? snapshot.proxy : assignedHost;
        out.detail = "the assigned proxy failed its last health checks";
        return out;
    }

    // 3. Live and not proxied.
    if (snapshot.state != BotState::Created && snapshot.state != BotState::Disconnected &&
        snapshot.state != BotState::Error && snapshot.state != BotState::Banned) {
        out.state = ProxyLinkState::Direct;
        out.host.clear();
        return out;
    }

    // 4. Not connected: report what the bot would use, without claiming a path.
    out.state = ProxyLinkState::NotConnected;
    out.host = snapshot.proxy.empty() ? assignedHost : snapshot.proxy;
    return out;
}

} // namespace zephyr::bot
