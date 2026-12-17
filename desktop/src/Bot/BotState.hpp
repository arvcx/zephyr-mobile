#pragma once

// Bot state machine values.

#include <cstdint>
#include <string>

namespace zephyr::bot {

/// Lifecycle from the specification: created → connecting → authenticating →
/// connected → entering world → in world → disconnected.
enum class BotState : uint8_t {
    Created = 0,
    Connecting,        ///< TCP connect to the login server
    Authenticating,    ///< login packet sent, waiting for a response
    JoiningServer,     ///< following a server redirect
    Connected,         ///< game server session established, no world yet
    EnteringWorld,     ///< world join request in flight
    InWorld,
    Reconnecting,
    Disconnecting,
    Disconnected,
    Error,
    /// The server banned or suspended this account. Terminal for the session and
    /// for every later one until the credentials change; distinct from `Error`
    /// because "the account is banned" is not a fault the user can retry away.
    Banned,
    GettingServerAddress, ///< server_data lookup through the selected route
    ConnectingGameServer, ///< ENet connection to the reported game server
    ChangingSubserver,    ///< following a server redirect
};

const char* toString(BotState state) noexcept;
/// The stable machine token for a state, e.g. "created", "in world".
///
/// `toString` is display text: it was reworded to Title Case ("Offline",
/// "In World") for the interface, and display text is free to be reworded.
/// A script that branches on the state needs a token that does not move, so
/// the two are deliberately separate — the same split `disconnectReasonName`
/// makes. `bot:state()` answers this one; `bot.status` answers the six-word
/// online/offline vocabulary instead.
const char* stateName(BotState state) noexcept;
bool isOnline(BotState state) noexcept;

/// Reason a bot left the connected states.
enum class DisconnectReason : uint8_t {
    None = 0,
    UserRequest,
    ServerClosed,
    LoginFailed,
    SessionExpired,
    NetworkError,
    Kicked,
    Replaced,
    PingLimit,
};

const char* toString(DisconnectReason reason) noexcept;
/// The enum spelling, e.g. "ServerClosed". `toString` is display text with
/// spaces and is free to be reworded; a script branching on the reason needs a
/// stable token, so the two are deliberately separate.
const char* disconnectReasonName(DisconnectReason reason) noexcept;

/// What the bot is doing right now, independent of the connection state.
enum class ActivityState : uint8_t {
    Idle = 0,
    Moving,
    Punching,
    Placing,
    Collecting,
    Farming,
    Scripted,
    Rotating,
    Replanting,
};

const char* toString(ActivityState state) noexcept;

/// Automation task lifecycle.
enum class TaskState : uint8_t {
    Pending = 0,
    Running,
    Waiting,
    Completed,
    Failed,
    Cancelled,
};

const char* toString(TaskState state) noexcept;
bool isTerminal(TaskState state) noexcept;

} // namespace zephyr::bot
