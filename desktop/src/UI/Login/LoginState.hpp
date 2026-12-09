#pragma once

// State for the login screen, split out of the view so the render code is a pure
// function of this struct and the controller is the only thing that writes it.
//
// Nothing here allocates per frame: the code lives in a fixed buffer that ImGui
// edits in place, and the error's strings are filled once when a request comes
// back, not rebuilt while drawing.

#include <cstdint>
#include <optional>
#include <string>

namespace zephyr::ui::login {

/// Where a sign in is in its life cycle.
enum class LoginPhase : uint8_t {
    Idle = 0,
    Submitting,
    AwaitingDiscord,
    Error,
    Success,
};

/// Whether the license server answered last time it was asked. Drives the footer
/// dot, and flips red when a request failed to reach the host.
enum class ServerStatus : uint8_t {
    Unknown = 0,
    Checking,
    Online,
    Offline,
};

/// The friendly buckets the raw server/transport reason is folded into. The
/// mapping table lives in LoginController.cpp; the render code only switches on
/// this, never on the wire strings.
enum class LoginErrorKind : uint8_t {
    None = 0,
    /// LICENSE_SERVER_UNREACHABLE
    ServerUnreachable,
    /// INVALID_LICENSE
    InvalidLicense,
    Expired,
    MachineMismatch,
    Revoked,
    Suspended,
    Busy,
    Unknown,
};

/// One failure, already translated for the user, plus the technical detail the
/// "Details" expander shows.
struct LoginError {
    LoginErrorKind kind = LoginErrorKind::Unknown;
    /// Friendly sentence, from the mapping table.
    std::string title;
    /// The server's own message or the transport error, verbatim.
    std::string detail;
    /// The activation URL at the time of the failure.
    std::string endpoint;
    int wsaError = 0;
    /// Network failures offer "Try again"; refusals do not, because retrying a
    /// rejected code just rejects it again.
    bool network = false;
    bool hasDetail = false;
};

struct LoginState {
    /// The code text box. Fixed: ImGui writes into it and nothing heap allocates.
    char licenseCode[64] = {};
    LoginPhase phase = LoginPhase::Idle;
    std::optional<LoginError> error;
    ServerStatus server = ServerStatus::Unknown;
    /// The activation URL, shown in the footer and the error details.
    std::string serverUrl;

    // Success payload.
    std::string licensee;
    std::string edition;
    int maxBots = 0;
    uint32_t nextHeartbeatSeconds = 0;
    bool offlineGrace = false;
    bool firstActivation = false;

    /// True once a license verified. Mirrors phase == Success, named so the rest
    /// of the app reads the intent rather than the phase enum.
    bool signedIn = false;

    /// True when a license was found on this PC but has lapsed. The gate then
    /// offers "Extend with a key" next to "Activate", because the most common
    /// reason a returning user sees this screen is that their license ran out,
    /// and making them re-enter the whole code would be wrong.
    bool expiredPrior = false;
    /// Days left on the lapsed license, for the "expired N days ago" line.
    int expiredDaysAgo = 0;

    [[nodiscard]] bool submitting() const { return phase == LoginPhase::Submitting; }
};

} // namespace zephyr::ui::login
