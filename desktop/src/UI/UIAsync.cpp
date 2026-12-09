#include "UI/UIAsync.hpp"

#include <utility>
#include <vector>

#include "Bot/Bot.hpp"
#include "Bot/BotManager.hpp"
#include "Bot/BotState.hpp"
#include "Core/AppContext.hpp"
#include "Core/Logger.hpp"

namespace zephyr::ui {

namespace {
constexpr const char* kSubsystem = "bot.async";
} // namespace

bool botIsBusy(bot::BotState state) noexcept {
    using bot::BotState;
    switch (state) {
        case BotState::Created:
        case BotState::Disconnected:
        case BotState::Error:
        case BotState::Banned:
            return false;
        default:
            // Connecting, Authenticating, JoiningServer, Connected,
            // EnteringWorld, Reconnecting and Disconnecting all mean a
            // lifecycle transition is in flight.
            return true;
    }
}

namespace {

/// A login the user stopped is not a failed login. Reporting one as an ERROR is
/// what made pressing Stop look like a fault in the log, and it also buried the
/// real failures among them.
///
/// `ALREADY_RUNNING` is the same kind of non-fault: it is what a Start press
/// gets while the previous attempt is still finishing (the guard in
/// `Bot::start`), i.e. a reflected double click, not a login that failed.
bool isUserStop(const core::Status& status) {
    const core::ErrorCode code = status.error().code();
    return code == core::ErrorCode::BOT_DISCONNECTED || code == core::ErrorCode::ALREADY_RUNNING;
}

core::Status queueBotAction(core::AppContext& app, uint32_t botId, bool reconnect) {
    if (app.shuttingDown.load()) {
        return core::Error(core::ErrorCode::SHUTTING_DOWN, "the app is shutting down");
    }
    if (app.bots == nullptr) {
        return core::Error(core::ErrorCode::BOT_NOT_FOUND, "no bot manager yet")
            .with("id", std::to_string(botId));
    }
    if (!app.tasks.running()) {
        return core::Error(core::ErrorCode::SHUTTING_DOWN, "the task pool is not running");
    }
    // The manager is captured by shared ownership, so a click followed by an
    // immediate close cannot free it while the worker is mid-login. The app is
    // captured by reference only because the task pool is drained and joined
    // before the context is destroyed, which also guarantees the pool itself
    // outlives every queued task.
    const auto task = [bots = app.bots, botId, reconnect, &app] {
        if (app.shuttingDown.load()) {
            return;
        }
        const core::Status status =
            reconnect ? bots->reconnect(botId) : bots->start(botId);
        if (!status.isOk() && !isUserStop(status)) {
            // The snapshot carries the failure to the UI; this is the trail the
            // log needs when the user asks why a background login died.
            LUM_ERROR(kSubsystem, "bot %u %s failed in the background: %s", botId,
                      reconnect ? "reconnect" : "login",
                      status.error().toString().c_str());
        }
    };
    return app.tasks.submit(std::move(task));
}

} // namespace

core::Status startBotAsync(core::AppContext& app, uint32_t botId) {
    return queueBotAction(app, botId, /*reconnect=*/false);
}

core::Status reconnectBotAsync(core::AppContext& app, uint32_t botId) {
    return queueBotAction(app, botId, /*reconnect=*/true);
}

core::Status startAllBotsAsync(core::AppContext& app) {
    if (app.shuttingDown.load()) {
        return core::Error(core::ErrorCode::SHUTTING_DOWN, "the app is shutting down");
    }
    if (app.bots == nullptr) {
        return core::Error(core::ErrorCode::BOT_NOT_FOUND, "no bot manager yet");
    }
    // The preflight lives on the manager so this path and `BotManager::startAll`
    // cannot disagree: a Start all that would put several accounts on this
    // machine's address at once is refused before any login is spent. `true`
    // because this button starts every bot, `start_paused` ones included.
    const core::Status preflight = app.bots->preflightStartAll(true);
    // Only the direct-without-proxy refusal is downgraded. Every other code is a
    // real refusal and travels to the caller.
    const bool directOnly = !preflight.isOk() &&
                            preflight.error().code() == core::ErrorCode::INVALID_ARGUMENT;
    if (!preflight.isOk() && !directOnly) {
        return preflight;
    }
    if (directOnly) {
        // The refusal's own advice is "start one at a time", so do exactly that:
        // one worker starts each bot in turn, and `start` runs the whole blocking
        // handshake before it returns, so the next login cannot begin until the
        // previous session exists. The login gate still paces them. Refusing the
        // button outright read as a dead button, which is what this replaces.
        const std::vector<bot::Bot*> sequential = app.bots->all();
        std::vector<uint32_t> ids;
        ids.reserve(sequential.size());
        for (const bot::Bot* bot : sequential) {
            if (bot->config().startPaused || bot->connection().connected()) continue;
            ids.push_back(bot->id());
        }
        if (ids.empty()) return core::Status::ok();
        LUM_INFO(kSubsystem, "starting %zu bots one at a time: no proxy for a parallel start",
                 ids.size());
        return app.tasks.submit([bots = app.bots, ids = std::move(ids), &app] {
            for (const uint32_t botId : ids) {
                if (app.shuttingDown.load()) return;
                const core::Status status = bots->start(botId);
                if (!status.isOk() && !isUserStop(status)) {
                    LUM_ERROR(kSubsystem, "bot %u login failed in the background: %s", botId,
                              status.error().toString().c_str());
                }
            }
        });
    }
    // One task per bot rather than one task looping over them all: several
    // workers can then run the web handshakes in parallel, keeping a fleet
    // start from occupying a single worker for the whole fleet.
    const std::vector<bot::Bot*> botsList = app.bots->all();
    core::Status posted = core::Status::ok();
    for (const bot::Bot* bot : botsList) {
        const uint32_t botId = bot->id();
        posted = app.tasks.submit([bots = app.bots, botId, &app] {
            if (app.shuttingDown.load()) {
                return;
            }
            const core::Status status = bots->start(botId);
            if (!status.isOk() && !isUserStop(status)) {
                LUM_ERROR(kSubsystem, "bot %u login failed in the background: %s", botId,
                          status.error().toString().c_str());
            }
        });
        if (!posted.isOk()) {
            return posted;
        }
    }
    return posted;
}

} // namespace zephyr::ui