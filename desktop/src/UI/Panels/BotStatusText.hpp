#pragma once

// The two pieces of text that appear wherever a bot's state does: the colour a
// state is drawn in, and a human label for a login hold.
//
// They live in one header rather than once per panel because the Bots table, the
// Switch table and the bot detail page all show them. Three copies of the same
// switch is how one page ends up saying "error" while another says the reason,
// and "rate_limited" is the raw token — the user-visible form is "rate limited
// 42s".

#include <chrono>
#include <string>

#include "Bot/Bot.hpp"
#include "Bot/BotProxyStatus.hpp"
#include "UI/UIIcons.hpp"
#include "UI/UIWidgets.hpp"

namespace zephyr::ui {

inline const std::string kHiddenBotName = "HIDDEN";

[[nodiscard]] inline const std::string& botDisplayName(const bot::BotSnapshot& snapshot,
                                                       bool hideJammerBotNames) {
    return hideJammerBotNames && snapshot.hiddenBySignalJammer ? kHiddenBotName : snapshot.name;
}

[[nodiscard]] inline bool botHasWorld(const bot::BotSnapshot& snapshot) {
    return snapshot.worldWidth > 0 && snapshot.worldHeight > 0 && !snapshot.worldName.empty();
}

[[nodiscard]] inline const std::string& botWorldLabel(const bot::BotSnapshot& snapshot) {
    static const std::string exit = "EXIT";
    return botHasWorld(snapshot) ? snapshot.worldName : exit;
}

[[nodiscard]] inline bool botIsBanned(const bot::BotSnapshot& snapshot) {
    return snapshot.state == bot::BotState::Banned || snapshot.loginHoldKind == "banned";
}

/// The colour a bot state is drawn in. Distinct from the state name, which comes
/// from `bot::toString`; this is only about emphasis.
[[nodiscard]] inline StatusKind botStateKind(bot::BotState state) {
    using bot::BotState;
    switch (state) {
    case BotState::InWorld:
    case BotState::Connected:
        return StatusKind::Running;
    case BotState::Created:
    case BotState::Disconnected:
        return StatusKind::Idle;
    case BotState::Error:
    case BotState::Banned:
        return StatusKind::Error;
    case BotState::Connecting:
    case BotState::GettingServerAddress:
    case BotState::ConnectingGameServer:
    case BotState::ChangingSubserver:
    case BotState::Authenticating:
    case BotState::JoiningServer:
    case BotState::EnteringWorld:
    case BotState::Reconnecting:
        return StatusKind::Warning;
    default:
        return StatusKind::Neutral;
    }
}

/// The colour a login hold is drawn in. A ban is the one hold that is not a
/// wait -- no retry will bring it back until the sentence ends -- so it is red
/// where every other hold is yellow.
[[nodiscard]] inline StatusKind loginHoldKind(const bot::BotSnapshot& snapshot) {
    // A ban is a stop, not a wait: no retry brings the account back until the
    // sentence ends, so it is red where every other hold is yellow.
    return botIsBanned(snapshot) ? StatusKind::Error : StatusKind::Warning;
}

/// Status kind for the proxy-link indicator. Proxied reads as good, Direct is
/// neutral (it is a valid choice), Proxy down is an error, and not-connected is
/// idle -- a stopped bot with no proxy is the normal state, not a fault, so it
/// must never be drawn in error red. Colour is never the only signal -- the
/// cell also carries an icon and a word.
[[nodiscard]] inline StatusKind proxyKind(bot::ProxyLinkState state) {
    using bot::ProxyLinkState;
    switch (state) {
    case ProxyLinkState::Proxied:
        return StatusKind::Success;
    case ProxyLinkState::Direct:
        return StatusKind::Neutral;
    case ProxyLinkState::ProxyDown:
        return StatusKind::Error;
    case ProxyLinkState::NotConnected:
        return StatusKind::Idle;
    }
    return StatusKind::Neutral;
}

[[nodiscard]] inline const char* proxyGlyph(bot::ProxyLinkState state) {
    using bot::ProxyLinkState;
    switch (state) {
    case ProxyLinkState::Proxied:
        return icon::Shield;
    case ProxyLinkState::Direct:
        return icon::User;
    case ProxyLinkState::ProxyDown:
        return icon::Warning;
    case ProxyLinkState::NotConnected:
        return icon::Info;
    }
    return icon::Info;
}

/// A short label for a login hold, or empty when the bot is not held.
///
/// `BotSnapshot::loginHoldKind` is a stable token; this is the sentence a user
/// reads instead of a bare "error". A hold with a known end carries its
/// countdown, because "you can retry in 40s" is the difference between waiting
/// and thinking the bot is broken.
///
/// A ban is the exception: the server's own sentence runs to a full line (it is
/// the ban broadcast, `** <name>AUTO-BANNED BY SYSTEM **`), so the cell shows
/// "Banned" and the sentence -- which is where a named duration lives -- goes on
/// the tooltip.
[[nodiscard]] inline std::string loginHoldLabel(const bot::BotSnapshot& snapshot) {
    const std::string& kind = snapshot.loginHoldKind;
    if (kind.empty()) {
        return {};
    }
    auto withCountdown = [&snapshot](const char* label) {
        if (snapshot.loginHoldUntilMs == 0) {
            return std::string(label);
        }
        const auto now = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
        if (snapshot.loginHoldUntilMs <= now) {
            return std::string(label);
        }
        const uint64_t secs = (snapshot.loginHoldUntilMs - now) / 1000;
        return std::string(label) + " " + std::to_string(secs) + "s";
    };
    if (kind == "banned") {
        return "Banned";
    }
    if (kind == "wrong_credentials") {
        return "wrong password";
    }
    if (kind == "update_required") {
        return "update required";
    }
    if (kind == "two_factor") {
        return withCountdown("2FA wait");
    }
    if (kind == "maintenance") {
        return withCountdown("maintenance");
    }
    if (kind == "server_overload") {
        return withCountdown("server busy");
    }
    if (kind == "too_many_logins") {
        return withCountdown("too many logins");
    }
    if (kind == "proxy") {
        return "proxy down";
    }
    if (kind == "network") {
        return withCountdown("no connection");
    }
    if (kind == "rate_limited") {
        return withCountdown("rate limited");
    }
    // An unrecognised token is still more useful than nothing: the payloads come
    // from the server and a new one must not render as an empty badge.
    return kind;
}

} // namespace zephyr::ui
