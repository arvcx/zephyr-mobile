#include "Bot/BotState.hpp"

namespace zephyr::bot {

const char* toString(BotState state) noexcept {
    switch (state) {
    case BotState::Created: return "Offline";
    case BotState::Connecting: return "Connecting";
    case BotState::Authenticating: return "Authenticating";
    case BotState::JoiningServer: return "Joining Server";
    case BotState::Connected: return "Connected";
    case BotState::EnteringWorld: return "Entering World";
    case BotState::InWorld: return "In World";
    case BotState::Reconnecting: return "Reconnecting";
    case BotState::Disconnecting: return "Disconnecting";
    case BotState::Disconnected: return "Disconnected";
    case BotState::Error: return "Error";
    case BotState::Banned: return "Banned";
    case BotState::GettingServerAddress: return "Getting Server Address";
    case BotState::ConnectingGameServer: return "Connecting Game Server";
    case BotState::ChangingSubserver: return "Changing Subserver";
    }
    return "unknown";
}

const char* stateName(BotState state) noexcept {
    switch (state) {
    case BotState::Created: return "created";
    case BotState::Connecting: return "connecting";
    case BotState::Authenticating: return "authenticating";
    case BotState::JoiningServer: return "joining server";
    case BotState::Connected: return "connected";
    case BotState::EnteringWorld: return "entering world";
    case BotState::InWorld: return "in world";
    case BotState::Reconnecting: return "reconnecting";
    case BotState::Disconnecting: return "disconnecting";
    case BotState::Disconnected: return "disconnected";
    case BotState::Error: return "error";
    case BotState::Banned: return "banned";
    case BotState::GettingServerAddress: return "getting server address";
    case BotState::ConnectingGameServer: return "connecting game server";
    case BotState::ChangingSubserver: return "changing subserver";
    }
    return "unknown";
}

bool isOnline(BotState state) noexcept {
    return state == BotState::Connected || state == BotState::EnteringWorld ||
           state == BotState::InWorld || state == BotState::ChangingSubserver;
}

const char* toString(DisconnectReason reason) noexcept {
    switch (reason) {
    case DisconnectReason::None: return "none";
    case DisconnectReason::UserRequest: return "requested";
    case DisconnectReason::ServerClosed: return "server closed";
    case DisconnectReason::LoginFailed: return "login failed";
    case DisconnectReason::SessionExpired: return "session expired";
    case DisconnectReason::NetworkError: return "network error";
    case DisconnectReason::Kicked: return "kicked";
    case DisconnectReason::Replaced: return "replaced";
    case DisconnectReason::PingLimit: return "ping limit exceeded";
    }
    return "unknown";
}

const char* disconnectReasonName(DisconnectReason reason) noexcept {
    switch (reason) {
    case DisconnectReason::None: return "None";
    case DisconnectReason::UserRequest: return "UserRequest";
    case DisconnectReason::ServerClosed: return "ServerClosed";
    case DisconnectReason::LoginFailed: return "LoginFailed";
    case DisconnectReason::SessionExpired: return "SessionExpired";
    case DisconnectReason::NetworkError: return "NetworkError";
    case DisconnectReason::Kicked: return "Kicked";
    case DisconnectReason::Replaced: return "Replaced";
    case DisconnectReason::PingLimit: return "PingLimit";
    }
    return "Unknown";
}

const char* toString(ActivityState state) noexcept {
    switch (state) {
    case ActivityState::Idle: return "idle";
    case ActivityState::Moving: return "moving";
    case ActivityState::Punching: return "punching";
    case ActivityState::Placing: return "placing";
    case ActivityState::Collecting: return "collecting";
    case ActivityState::Farming: return "farming";
    case ActivityState::Scripted: return "scripted";
    case ActivityState::Rotating: return "rotating";
    case ActivityState::Replanting: return "replanting";
    }
    return "unknown";
}

const char* toString(TaskState state) noexcept {
    switch (state) {
    case TaskState::Pending: return "pending";
    case TaskState::Running: return "running";
    case TaskState::Waiting: return "waiting";
    case TaskState::Completed: return "completed";
    case TaskState::Failed: return "failed";
    case TaskState::Cancelled: return "cancelled";
    }
    return "unknown";
}

bool isTerminal(TaskState state) noexcept {
    return state == TaskState::Completed || state == TaskState::Failed || state == TaskState::Cancelled;
}

} // namespace zephyr::bot
