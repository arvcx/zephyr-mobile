#pragma once

// The one place that answers "how is this bot's traffic actually leaving?".
//
// Two facts have to be combined to answer it, and they live in different places:
//
//   * the live connection path -- whether the session's socket goes through a
//     SOCKS5 proxy right now -- which is on the BotSnapshot (read from the bot's
//     own ConnectionSettings, not its config), and
//   * the health of the proxy that was assigned to the bot, which lives in the
//     ProxyPool and is written by manual proxy tests.
//
// Keeping the combination here, as a pure function over a snapshot and a pool,
// is deliberate. The Switch column, the toolbar summary, any future filter, and
// eventually the proxy panel all need the same answer; a copy of the rules in
// each of them is how "proxied" and "direct" start meaning different things on
// different screens. It is also the seam the SOCKS5 health-check rework plugs
// into: when a real per-bot link state arrives, only this function changes.
//
// It takes the snapshot by const reference and the pool by const reference and
// returns a value. It does not lock, allocate per call beyond two small strings,
// or touch the network -- the caller reads the pool once, safely, before
// drawing. Password never enters the struct.

#include <cstdint>
#include <string>

#include "Bot/Bot.hpp"
#include "Bot/ProxyPool.hpp"

namespace zephyr::bot {

/// Which of the four states a bot's proxy link is in. The four are distinct on
/// purpose, and two of them are the ones a careless implementation merges:
///
///  * `ProxyDown` is not `Direct`. A bot configured for a proxy whose proxy is
///    dead has a real IP leak if it silently falls back to a direct connection,
///    so it is shown as a fault, never as "direct".
///  * `NotConnected` is not `Direct`. A stopped bot is not "directly connected";
///    it is not connected at all, and saying otherwise would report a fact about
///    a connection that does not exist yet.
enum class ProxyLinkState : uint8_t {
    NotConnected = 0,  ///< no live connection; shows what *would* be used
    Proxied,           ///< connected and the session goes through a proxy
    Direct,            ///< connected with no proxy
    ProxyDown,         ///< configured for a proxy, but the proxy is failing
};

const char* toString(ProxyLinkState state) noexcept;

/// The resolved status of one bot's proxy link. Everything the UI needs, and
/// nothing it must not show: `host` is host:port only, never the password.
struct BotProxyStatus {
    ProxyLinkState state = ProxyLinkState::NotConnected;
    /// host:port of the proxy in question (the live one, or the configured one
    /// when not connected). Empty when the bot is genuinely direct.
    std::string host;
    /// A short reason for a `ProxyDown` state, for the tooltip. Empty otherwise.
    std::string detail;
};

/// Combines a bot's snapshot with the pool to produce its link status.
///
/// The order of the checks is the whole logic, so it is spelled out:
///
///  1. A bot whose session is live and proxied is `Proxied`, even if the pool is
///     unhappy -- the traffic is provably going through the proxy.
///  2. A bot that was configured for a proxy but whose assigned pool entry is
///     down is `ProxyDown`, whether or not it is connected. This is a fault.
///  3. A bot that is live and not proxied is `Direct`.
///  4. Anything else is `NotConnected`, showing the proxy that would be used.
BotProxyStatus resolveProxyStatus(const BotSnapshot& snapshot, const ProxyPool& pool);

} // namespace zephyr::bot
