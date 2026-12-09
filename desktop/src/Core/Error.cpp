#include "Core/Error.hpp"

namespace zephyr::core {

const char* toString(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::None: return "NONE";
    case ErrorCode::CONFIG_LOAD_FAILED: return "CONFIG_LOAD_FAILED";
    case ErrorCode::CONFIG_SAVE_FAILED: return "CONFIG_SAVE_FAILED";
    case ErrorCode::LOG_SINK_FAILED: return "LOG_SINK_FAILED";
    case ErrorCode::STORAGE_UNAVAILABLE: return "STORAGE_UNAVAILABLE";
    case ErrorCode::TASK_QUEUE_FULL: return "TASK_QUEUE_FULL";
    case ErrorCode::PACKET_TRUNCATED: return "PACKET_TRUNCATED";
    case ErrorCode::PACKET_PARSE_ERROR: return "PACKET_PARSE_ERROR";
    case ErrorCode::PACKET_TOO_LARGE: return "PACKET_TOO_LARGE";
    case ErrorCode::PACKET_INVALID_TYPE: return "PACKET_INVALID_TYPE";
    case ErrorCode::VARIANT_PARSE_ERROR: return "VARIANT_PARSE_ERROR";
    case ErrorCode::SERIALIZATION_OVERFLOW: return "SERIALIZATION_OVERFLOW";
    case ErrorCode::CRYPTO_FAILURE: return "CRYPTO_FAILURE";
    case ErrorCode::SOCKET_CREATE_FAILED: return "SOCKET_CREATE_FAILED";
    case ErrorCode::SOCKET_CONNECT_FAILED: return "SOCKET_CONNECT_FAILED";
    case ErrorCode::SOCKET_TIMEOUT: return "SOCKET_TIMEOUT";
    case ErrorCode::SOCKET_CLOSED: return "SOCKET_CLOSED";
    case ErrorCode::RESOLVE_FAILED: return "RESOLVE_FAILED";
    case ErrorCode::DNS_FAILED: return "DNS_FAILED";
    case ErrorCode::HTTP_STATUS_ERROR: return "HTTP_STATUS_ERROR";
    case ErrorCode::HTTP_PARSE_ERROR: return "HTTP_PARSE_ERROR";
    case ErrorCode::TLS_HANDSHAKE_FAILED: return "TLS_HANDSHAKE_FAILED";
    case ErrorCode::TLS_CERTIFICATE_ERROR: return "TLS_CERTIFICATE_ERROR";
    case ErrorCode::ENET_INIT_FAILED: return "ENET_INIT_FAILED";
    case ErrorCode::ENET_CONNECT_FAILED: return "ENET_CONNECT_FAILED";
    case ErrorCode::ENET_NOT_CONNECTED: return "ENET_NOT_CONNECTED";
    case ErrorCode::SOCKS5_FAILED: return "SOCKS5_FAILED";
    case ErrorCode::PROXY_BIND_FAILED: return "PROXY_BIND_FAILED";
    case ErrorCode::PROXY_LISTEN_FAILED: return "PROXY_LISTEN_FAILED";
    case ErrorCode::PROXY_UPSTREAM_FAILED: return "PROXY_UPSTREAM_FAILED";
    case ErrorCode::PROXY_CONNECTION_CLOSED: return "PROXY_CONNECTION_CLOSED";
    case ErrorCode::PROXY_LIMIT_EXCEEDED: return "PROXY_LIMIT_EXCEEDED";
    case ErrorCode::PROXY_UNREACHABLE: return "PROXY_UNREACHABLE";
    case ErrorCode::MITM_CA_FAILED: return "MITM_CA_FAILED";
    case ErrorCode::MITM_CERT_FAILED: return "MITM_CERT_FAILED";
    case ErrorCode::MITM_DISABLED: return "MITM_DISABLED";
    case ErrorCode::BOT_NOT_FOUND: return "BOT_NOT_FOUND";
    case ErrorCode::BOT_EXISTS: return "BOT_EXISTS";
    case ErrorCode::BOT_CONNECTION_FAILED: return "BOT_CONNECTION_FAILED";
    case ErrorCode::BOT_LOGIN_FAILED: return "BOT_LOGIN_FAILED";
    case ErrorCode::BOT_SESSION_EXPIRED: return "BOT_SESSION_EXPIRED";
    case ErrorCode::BOT_DISCONNECTED: return "BOT_DISCONNECTED";
    case ErrorCode::BOT_INVALID_STATE: return "BOT_INVALID_STATE";
    case ErrorCode::BOT_ACTION_FAILED: return "BOT_ACTION_FAILED";
    case ErrorCode::BOT_ACTION_TIMEOUT: return "BOT_ACTION_TIMEOUT";
    case ErrorCode::BOT_ACTION_CANCELLED: return "BOT_ACTION_CANCELLED";
    case ErrorCode::BOT_CREDENTIALS_MISSING: return "BOT_CREDENTIALS_MISSING";
    case ErrorCode::BOT_NO_WORLD: return "BOT_NO_WORLD";
    case ErrorCode::BOT_ACTION_RATE_LIMITED: return "BOT_ACTION_RATE_LIMITED";
    case ErrorCode::BOT_ALREADY_IN_WORLD: return "BOT_ALREADY_IN_WORLD";
    case ErrorCode::BOT_PATH_INVALIDATED: return "BOT_PATH_INVALIDATED";
    case ErrorCode::WORLD_PARSE_ERROR: return "WORLD_PARSE_ERROR";
    case ErrorCode::WORLD_EMPTY: return "WORLD_EMPTY";
    case ErrorCode::WORLD_NOT_LOADED: return "WORLD_NOT_LOADED";
    case ErrorCode::ITEM_DATABASE_FAILED: return "ITEM_DATABASE_FAILED";
    case ErrorCode::ITEM_NOT_FOUND: return "ITEM_NOT_FOUND";
    case ErrorCode::INVENTORY_OUT_OF_RANGE: return "INVENTORY_OUT_OF_RANGE";
    case ErrorCode::PLAYER_NOT_FOUND: return "PLAYER_NOT_FOUND";
    case ErrorCode::PATHFIND_FAILED: return "PATHFIND_FAILED";
    case ErrorCode::LUA_RUNTIME_ERROR: return "LUA_RUNTIME_ERROR";
    case ErrorCode::LUA_SCRIPT_NOT_FOUND: return "LUA_SCRIPT_NOT_FOUND";
    case ErrorCode::LUA_SCRIPT_EXISTS: return "LUA_SCRIPT_EXISTS";
    case ErrorCode::LUA_SYNTAX_ERROR: return "LUA_SYNTAX_ERROR";
    case ErrorCode::LUA_TIMEOUT: return "LUA_TIMEOUT";
    case ErrorCode::LUA_SANDBOX_VIOLATION: return "LUA_SANDBOX_VIOLATION";
    case ErrorCode::LUA_MODULE_ERROR: return "LUA_MODULE_ERROR";
    case ErrorCode::LICENSE_INVALID_SIGNATURE: return "LICENSE_INVALID_SIGNATURE";
    case ErrorCode::LICENSE_MALFORMED: return "LICENSE_MALFORMED";
    case ErrorCode::LICENSE_EXPIRED: return "LICENSE_EXPIRED";
    case ErrorCode::LICENSE_NOT_ACTIVATED: return "LICENSE_NOT_ACTIVATED";
    case ErrorCode::LICENSE_EDITION_MISMATCH: return "LICENSE_EDITION_MISMATCH";
    case ErrorCode::LICENSE_MACHINE_MISMATCH: return "LICENSE_MACHINE_MISMATCH";
    case ErrorCode::LICENSE_UNSUPPORTED_VERSION: return "LICENSE_UNSUPPORTED_VERSION";
    case ErrorCode::LICENSE_SERVER_UNREACHABLE: return "LICENSE_SERVER_UNREACHABLE";
    case ErrorCode::LICENSE_BOT_LIMIT_EXCEEDED: return "LICENSE_BOT_LIMIT_EXCEEDED";
    case ErrorCode::UPDATE_DISABLED: return "UPDATE_DISABLED";
    case ErrorCode::UPDATE_CHECK_IN_PROGRESS: return "UPDATE_CHECK_IN_PROGRESS";
    case ErrorCode::UPDATE_CHECK_FAILED: return "UPDATE_CHECK_FAILED";
    case ErrorCode::UPDATE_MANIFEST_MALFORMED: return "UPDATE_MANIFEST_MALFORMED";
    case ErrorCode::LUA_SCRIPT_NOT_RUNNING: return "LUA_SCRIPT_NOT_RUNNING";
    case ErrorCode::UNKNOWN: return "UNKNOWN";
    case ErrorCode::NOT_IMPLEMENTED: return "NOT_IMPLEMENTED";
    case ErrorCode::INVALID_ARGUMENT: return "INVALID_ARGUMENT";
    case ErrorCode::PERMISSION_DENIED: return "PERMISSION_DENIED";
    case ErrorCode::TIMEOUT: return "TIMEOUT";
    case ErrorCode::CANCELLED: return "CANCELLED";
    case ErrorCode::ALREADY_RUNNING: return "ALREADY_RUNNING";
    case ErrorCode::NOT_RUNNING: return "NOT_RUNNING";
    }
    return "UNKNOWN";
}

const char* toString(Severity severity) noexcept {
    switch (severity) {
    case Severity::Info: return "INFO";
    case Severity::Warning: return "WARN";
    case Severity::Error: return "ERROR";
    case Severity::Fatal: return "FATAL";
    }
    return "INFO";
}

const char* toString(Recovery recovery) noexcept {
    switch (recovery) {
    case Recovery::None: return "none";
    case Recovery::Retry: return "retry";
    case Recovery::Reconnect: return "reconnect";
    case Recovery::Reload: return "reload";
    case Recovery::Fallback: return "fallback";
    case Recovery::Restart: return "restart";
    case Recovery::Abort: return "abort";
    }
    return "none";
}

Recovery defaultRecovery(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::None:
        return Recovery::None;

    case ErrorCode::SOCKET_TIMEOUT:
    case ErrorCode::HTTP_STATUS_ERROR:
    case ErrorCode::TASK_QUEUE_FULL:
        return Recovery::Retry;

    case ErrorCode::SOCKET_CONNECT_FAILED:
    case ErrorCode::SOCKET_CLOSED:
    case ErrorCode::ENET_CONNECT_FAILED:
    case ErrorCode::PROXY_UPSTREAM_FAILED:
    case ErrorCode::BOT_CONNECTION_FAILED:
    case ErrorCode::BOT_DISCONNECTED:
    case ErrorCode::PROXY_CONNECTION_CLOSED:
        return Recovery::Reconnect;

    case ErrorCode::CONFIG_LOAD_FAILED:
    case ErrorCode::ITEM_DATABASE_FAILED:
        return Recovery::Reload;

    case ErrorCode::MITM_DISABLED:
    case ErrorCode::LICENSE_MACHINE_MISMATCH:
        return Recovery::Fallback;

    // A failed update check is never fatal: the app keeps running on whatever
    // version it already has.
    case ErrorCode::UPDATE_DISABLED:
    case ErrorCode::UPDATE_CHECK_IN_PROGRESS:
    case ErrorCode::UPDATE_CHECK_FAILED:
    case ErrorCode::UPDATE_MANIFEST_MALFORMED:
        return Recovery::Fallback;

    case ErrorCode::CONFIG_SAVE_FAILED:
    case ErrorCode::STORAGE_UNAVAILABLE:
    case ErrorCode::LOG_SINK_FAILED:
    case ErrorCode::PROXY_BIND_FAILED:
    case ErrorCode::MITM_CA_FAILED:
        return Recovery::Restart;

    case ErrorCode::LUA_SCRIPT_NOT_FOUND:
    case ErrorCode::WORLD_NOT_LOADED:
    case ErrorCode::LUA_RUNTIME_ERROR:
    case ErrorCode::LUA_SYNTAX_ERROR:
    case ErrorCode::LUA_TIMEOUT:
        return Recovery::Abort;

    default:
        return Recovery::None;
    }
}

std::string Error::toString() const {
    std::string out = codeName();
    if (!message_.empty()) {
        out += ": ";
        out += message_;
    }
    for (const auto& entry : context_) {
        out += " [";
        out += entry.first;
        out += '=';
        out += entry.second;
        out += ']';
    }
    return out;
}

} // namespace zephyr::core
