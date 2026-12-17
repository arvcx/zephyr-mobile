#pragma once

// Bot action abstraction.
//
// Every action follows the same contract: validate, execute, report a result,
// honour a timeout and stay cancellable. Actions return immediately; completion
// is observed through the future returned by submit() or through the action's
// state, so no engine thread ever blocks on the network.

#include <string>

#include <cstdint>
#include <span>
#include <string>

#include "Core/Error.hpp"

namespace zephyr::bot {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

// Bot is only referenced through a pointer here; the definition lives in
// Bot.hpp, which includes this header. Keeping the include one way avoids a
// include cycle that otherwise explodes the preprocessor nesting depth.
class Bot;

enum class MaterialPickup { Waiting, Moving, Requested };
/// One paced step or one exact-UID pickup, restricted to required materials.
Result<MaterialPickup> pickupMaterials(Bot& bot, std::span<const uint16_t> required);

enum class ActionType : uint8_t {
    Move = 0,      ///< one step towards a tile
    Walk,          ///< walk the full path
    Punch,
    Place,
    Collect,
    Drop,
    Wear,
    Say,
    JoinWorld,
    LeaveWorld,
};

const char* toString(ActionType type) noexcept;

enum class ActionState : uint8_t {
    Queued = 0,
    Running,
    Completed,
    Failed,
    Cancelled,
    TimedOut,
};

const char* toString(ActionState state) noexcept;

/// Description of a requested action. `Bot::executeAction` is the one consumer:
/// it validates the request, runs it through the pacer and fills the result, and
/// the synchronous Lua API is the caller. There is no queue.
struct ActionRequest {
    ActionType type = ActionType::Move;
    int32_t x = 0;
    int32_t y = 0;
    int32_t value = 0;        ///< item id, direction, tile index ...
    std::string text;         ///< chat message, world name
    uint32_t timeoutMs = 5000;
};

/// Result filled in by `Bot::executeAction`.
struct ActionResult {
    ActionType type = ActionType::Move;
    ActionState state = ActionState::Completed;
    core::Error error;
    int32_t x = 0;
    int32_t y = 0;
    int32_t value = 0;
    uint64_t durationMs = 0;
    std::string detail;

    [[nodiscard]] bool ok() const { return state == ActionState::Completed; }
    [[nodiscard]] std::string describe() const;
};

/// True when a status is retryable without progress being lost — the action
/// pacer refusing an action (PRD2 F-34), or a path the server invalidated by
/// moving the bot (`OnSetPos`). A caller that checks this should return Waiting
/// and let the next tick retry with fresh state: nothing was sent that moved
/// the bot, so a retry is safe and a failure is a lie.
[[nodiscard]] inline bool pacedOut(const core::Status& status) noexcept {
    return !status.isOk() && (status.error().code() == ErrorCode::BOT_ACTION_RATE_LIMITED ||
                              status.error().code() == ErrorCode::BOT_PATH_INVALIDATED);
}

} // namespace zephyr::bot
