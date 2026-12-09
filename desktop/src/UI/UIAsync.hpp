#pragma once

// Background execution for actions that would otherwise block the UI thread.

#include <cstdint>

#include "Core/Error.hpp"

namespace zephyr::bot {
enum class BotState : uint8_t;
} // namespace zephyr::bot

namespace zephyr::core {
struct AppContext;
} // namespace zephyr::core

namespace zephyr::ui {

/// True while the bot's lifecycle is in motion: connecting, authenticating,
/// following a redirect, entering a world, reconnecting or disconnecting.
/// The Start/Connect button is disabled while this is true so a second click
/// cannot queue a second login.
bool botIsBusy(bot::BotState state) noexcept;

/// Queues a bot's login on the app task pool so the web + ENet handshake does
/// not block the UI thread for the seconds it takes. The worker holds the bot
/// manager by shared ownership (a click followed by an immediate close cannot
/// free it) and bails when the app has begun shutting down, so a queued task
/// cannot fire during the shutdown drain. The snapshot is what reflects the
/// outcome; this only reports whether the action was queued.
core::Status startBotAsync(core::AppContext& app, uint32_t botId);

/// Same as startBotAsync but for reconnect, which runs the entire connect
/// sequence again.
core::Status reconnectBotAsync(core::AppContext& app, uint32_t botId);

/// Queues a start for every bot, one task per bot so the pool shares the web
/// handshakes between workers. The login gate still serialises the actual
/// logins, which is its purpose; this just keeps the UI thread free while they
/// happen.
core::Status startAllBotsAsync(core::AppContext& app);

} // namespace zephyr::ui