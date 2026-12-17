#pragma once

// Typed error handling for every subsystem.
//
// Rule: a crash is never normal control flow. Failures travel as values
// (Result<T> / Status) that carry a code, a message, structured context and a
// documented recovery strategy.

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace zephyr::core {

enum class ErrorCode : uint16_t {
    None = 0,

    // Core
    CONFIG_LOAD_FAILED = 100,
    CONFIG_SAVE_FAILED = 101,
    LOG_SINK_FAILED = 102,
    STORAGE_UNAVAILABLE = 103,
    TASK_QUEUE_FULL = 104,
    SHUTTING_DOWN = 105,

    // Protocol
    PACKET_TRUNCATED = 200,
    PACKET_PARSE_ERROR = 201,
    PACKET_TOO_LARGE = 202,
    PACKET_INVALID_TYPE = 203,
    VARIANT_PARSE_ERROR = 204,
    SERIALIZATION_OVERFLOW = 205,
    CRYPTO_FAILURE = 206,

    // Network
    SOCKET_CREATE_FAILED = 300,
    SOCKET_CONNECT_FAILED = 301,
    SOCKET_TIMEOUT = 302,
    SOCKET_CLOSED = 303,
    RESOLVE_FAILED = 304,
    DNS_FAILED = 305,
    HTTP_STATUS_ERROR = 306,
    HTTP_PARSE_ERROR = 307,
    TLS_HANDSHAKE_FAILED = 308,
    TLS_CERTIFICATE_ERROR = 309,
    ENET_INIT_FAILED = 310,
    ENET_CONNECT_FAILED = 311,
    ENET_NOT_CONNECTED = 312,
    SOCKS5_FAILED = 313,

    // Proxy
    PROXY_BIND_FAILED = 400,
    PROXY_LISTEN_FAILED = 401,
    PROXY_UPSTREAM_FAILED = 402,
    PROXY_CONNECTION_CLOSED = 403,
    PROXY_LIMIT_EXCEEDED = 404,
    /// An upstream proxy could not be reached. Distinct from
    /// PROXY_UPSTREAM_FAILED, which is a connection that was established and
    /// then broke: this one never got there at all.
    PROXY_UNREACHABLE = 405,
    MITM_CA_FAILED = 406,
    MITM_CERT_FAILED = 407,
    MITM_DISABLED = 408,

    // Bot
    BOT_NOT_FOUND = 500,
    BOT_EXISTS = 501,
    BOT_CONNECTION_FAILED = 502,
    BOT_LOGIN_FAILED = 503,
    BOT_SESSION_EXPIRED = 504,
    BOT_DISCONNECTED = 505,
    BOT_INVALID_STATE = 506,
    BOT_ACTION_FAILED = 507,
    BOT_ACTION_TIMEOUT = 508,
    BOT_ACTION_CANCELLED = 509,
    BOT_CREDENTIALS_MISSING = 510,
    BOT_NO_WORLD = 511,
    /// The action pacer refused the action (PRD2 F-34). Carries
    /// `retry_after_ms`. Not a failure: the caller should wait and retry the
    /// same action, which is why the automation tick treats it as Waiting.
    BOT_ACTION_RATE_LIMITED = 512,
    /// A warp asked for the world the bot is already in. Distinct from
    /// BOT_INVALID_STATE because the fix is different: that one says "connect
    /// first", this one says "pick a different world", and a user who gets the
    /// wrong one sent will retry the same warp and get it again.
    BOT_ALREADY_IN_WORLD = 513,
    /// The server moved the bot mid-path (`OnSetPos`), so the walk in progress
    /// is walking nodes computed for a position the bot no longer occupies.
    /// Mori parity: the walk aborts and the caller replans from the live
    /// position. Nothing was lost, so it retries like BOT_ACTION_RATE_LIMITED.
    BOT_PATH_INVALIDATED = 514,

    // World / items / players
    WORLD_PARSE_ERROR = 600,
    WORLD_EMPTY = 601,
    WORLD_NOT_LOADED = 602,
    ITEM_DATABASE_FAILED = 603,
    ITEM_NOT_FOUND = 604,
    INVENTORY_OUT_OF_RANGE = 605,
    PLAYER_NOT_FOUND = 606,
    PATHFIND_FAILED = 607,

    // Scripting
    LUA_RUNTIME_ERROR = 700,
    LUA_SCRIPT_NOT_FOUND = 701,
    LUA_SCRIPT_EXISTS = 702,
    LUA_SYNTAX_ERROR = 703,
    LUA_TIMEOUT = 704,
    LUA_SANDBOX_VIOLATION = 705,
    LUA_MODULE_ERROR = 706,
    LUA_SCRIPT_NOT_RUNNING = 707,

    // Licensing
    LICENSE_INVALID_SIGNATURE = 800,
    LICENSE_MALFORMED = 801,
    LICENSE_EXPIRED = 802,
    LICENSE_NOT_ACTIVATED = 803,
    LICENSE_EDITION_MISMATCH = 804,
    LICENSE_MACHINE_MISMATCH = 805,
    LICENSE_UNSUPPORTED_VERSION = 806,
    /// The license server could not be reached, or refused the exchange.
    LICENSE_SERVER_UNREACHABLE = 807,
    LICENSE_BOT_LIMIT_EXCEEDED = 808,

    // Updates
    UPDATE_DISABLED = 850,
    UPDATE_CHECK_IN_PROGRESS = 851,
    UPDATE_CHECK_FAILED = 852,
    UPDATE_MANIFEST_MALFORMED = 853,
    /// A signed update manifest whose signature did not verify. The manifest
    /// is refused whole: a hostile manifest must never reach the version
    /// comparison, let alone the asset list.
    UPDATE_MANIFEST_SIGNATURE_INVALID = 854,

    // Application
    UNKNOWN = 900,
    NOT_IMPLEMENTED = 901,
    INVALID_ARGUMENT = 902,
    PERMISSION_DENIED = 903,
    TIMEOUT = 904,
    CANCELLED = 905,
    ALREADY_RUNNING = 906,
    NOT_RUNNING = 907,
};

const char* toString(ErrorCode code) noexcept;

enum class Severity : uint8_t {
    Info = 0,
    Warning = 1,
    Error = 2,
    Fatal = 3,
};

const char* toString(Severity severity) noexcept;

/// Documented recovery strategy attached to a failure.
enum class Recovery : uint8_t {
    None = 0,        ///< Caller decides; no automatic action is safe.
    Retry = 1,       ///< Transient failure, retrying is reasonable.
    Reconnect = 2,   ///< Rebuild the connection then continue.
    Reload = 3,      ///< Reload the owning resource from disk.
    Fallback = 4,    ///< Degrade to a reduced feature set.
    Restart = 5,     ///< The owning subsystem must be restarted.
    Abort = 6,       ///< Give up on the operation entirely.
};

const char* toString(Recovery recovery) noexcept;

/// The recovery strategy Zephyr applies by default for a given code.
Recovery defaultRecovery(ErrorCode code) noexcept;

/// Structured error value. Cheap to copy, safe to log, never thrown.
class Error {
public:
    Error() = default;

    Error(ErrorCode code, std::string message)
        : code_(code), message_(std::move(message)) {
        recovery_ = defaultRecovery(code);
    }

    Error(ErrorCode code, std::string message, Recovery recovery)
        : code_(code), message_(std::move(message)), recovery_(recovery) {
    }

    static Error none() { return Error{}; }

    [[nodiscard]] bool hasError() const noexcept { return code_ != ErrorCode::None; }
    explicit operator bool() const noexcept { return hasError(); }

    [[nodiscard]] ErrorCode code() const noexcept { return code_; }
    [[nodiscard]] std::string_view message() const noexcept { return message_; }
    [[nodiscard]] Severity severity() const noexcept { return severity_; }
    [[nodiscard]] Recovery recovery() const noexcept { return recovery_; }
    [[nodiscard]] const std::vector<std::pair<std::string, std::string>>& context() const noexcept {
        return context_;
    }

    [[nodiscard]] std::string codeName() const { return ::zephyr::core::toString(code_); }

    /// Human readable single line representation used by the console and logs.
    [[nodiscard]] std::string toString() const;

    Error with(std::string key, std::string value) const {
        Error copy = *this;
        for (auto& entry : copy.context_) {
            if (entry.first == key) {
                entry.second = std::move(value);
                return copy;
            }
        }
        copy.context_.emplace_back(std::move(key), std::move(value));
        return copy;
    }

    Error withContext(std::string key, std::string value) const {
        return with(std::move(key), std::move(value));
    }

    /// Reads a context entry back, or an empty string when the key is absent.
    /// This is how a failure carries structured detail to a caller that has to
    /// branch on it, without the message having to be parsed back out of prose.
    [[nodiscard]] std::string_view contextValue(std::string_view key) const noexcept {
        for (const auto& entry : context_) {
            if (entry.first == key) {
                return entry.second;
            }
        }
        return {};
    }

    [[nodiscard]] bool hasContext(std::string_view key) const noexcept {
        return !contextValue(key).empty();
    }

    Error withSeverity(Severity severity) const noexcept {
        Error copy = *this;
        copy.severity_ = severity;
        return copy;
    }

    Error withRecovery(Recovery recovery) const noexcept {
        Error copy = *this;
        copy.recovery_ = recovery;
        return copy;
    }

private:
    ErrorCode code_ = ErrorCode::None;
    std::string message_;
    std::vector<std::pair<std::string, std::string>> context_;
    Severity severity_ = Severity::Error;
    Recovery recovery_ = Recovery::None;
};

/// Either a value or an Error. Deliberately minimal: no exceptions, no
/// allocations beyond the error itself.
template <typename T>
class Result {
public:
    Result(T value) : storage_(std::move(value)) {}          // NOLINT(google-explicit-constructor)
    Result(Error error) : storage_(std::move(error)) {}      // NOLINT(google-explicit-constructor)

    [[nodiscard]] bool hasValue() const noexcept { return std::holds_alternative<T>(storage_); }
    [[nodiscard]] bool hasError() const noexcept { return std::holds_alternative<Error>(storage_); }
    explicit operator bool() const noexcept { return hasValue(); }

    [[nodiscard]] T& value() {
        if (!hasValue()) {
            failFast();
        }
        return std::get<T>(storage_);
    }

    [[nodiscard]] const T& value() const {
        if (!hasValue()) {
            failFast();
        }
        return std::get<T>(storage_);
    }

    [[nodiscard]] T valueOr(T fallback) const {
        return hasValue() ? std::get<T>(storage_) : std::move(fallback);
    }

    [[nodiscard]] const Error& error() const {
        static const Error kEmpty;
        return hasError() ? std::get<Error>(storage_) : kEmpty;
    }

    [[nodiscard]] T* operator->() { return &value(); }
    [[nodiscard]] const T* operator->() const { return &value(); }
    [[nodiscard]] T& operator*() { return value(); }
    [[nodiscard]] const T& operator*() const { return value(); }

private:
    [[noreturn]] static void failFast() {
        // A missing value is a programming error, not a runtime condition: the
        // caller must check hasError() before touching value().
#if defined(_MSC_VER)
        __fastfail(6); // FAST_FAIL_FATAL_APP_EXIT
#else
        __builtin_trap();
#endif
    }

    std::variant<T, Error> storage_;
};

/// Result specialisation for operations that only report success or failure.
class Status {
public:
    Status() = default;
    Status(Error error) : error_(std::move(error)) {}        // NOLINT(google-explicit-constructor)

    static Status ok() { return Status{}; }

    [[nodiscard]] bool isOk() const noexcept { return !error_.hasError(); }
    explicit operator bool() const noexcept { return isOk(); }

    [[nodiscard]] const Error& error() const noexcept { return error_; }

private:
    Error error_;
};

} // namespace zephyr::core
