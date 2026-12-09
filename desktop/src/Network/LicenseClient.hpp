#pragma once

// Talks to the Zephyr license server (see ~/Desktop/luminous-license-server).
//
// The client never signs anything and holds no key material: it exchanges a
// short `LUM-XXXX-XXXX-XXXX` code for an RSA signed envelope and hands it to
// `core::LicenseManager`, which does the real verification offline. That split
// is the whole security model: the private key never leaves the server, and the
// app keeps working when the server is unreachable.
//
// Blocking by design, like the rest of the network layer. Callers run it on
// the task pool, never on the UI thread.

#include <cstdint>
#include <string>
#include <string_view>

#include "Core/Error.hpp"
#include "Network/HttpClient.hpp"

namespace zephyr::net {

/// What the server says about a license, for display only. The app trusts
/// none of it: everything here is re-derived from the verified envelope.
struct LicenseSummary {
    std::string licensee;
    std::string edition;
    int maxBots = 0;
    int64_t expiresAt = 0;
};

struct ActivationResponse {
    /// The signed envelope to hand to LicenseManager::activate.
    std::string envelope;
    LicenseSummary summary;
    bool firstActivation = false;
};

/// The result of redeeming a one-time extend key. Same envelope contract as an
/// activation: the client verifies what it is handed and trusts none of it.
struct ExtendResponse {
    std::string envelope;
    LicenseSummary summary;
    /// How many days the key added, for the confirmation message.
    int daysAdded = 0;
};

/// Failure the login screen shows to the user. Deliberately plain text: it
/// comes from the server, and the screen must never show a stack trace.
/// A successful heartbeat. `nextInSeconds` is the server's own cadence, so the
/// client follows it rather than assuming one, and a server that wants to be
/// polled more often gets it without a new release.
struct HeartbeatResponse {
    /// A fresh signed envelope, carrying the current bot allowance.
    std::string envelope;
    LicenseSummary summary;
    /// Seconds to wait before the next heartbeat.
    uint32_t nextInSeconds = 300;
    /// Whether the server also sees another session for this license.
    bool online = false;
};

struct ActivationFailure {
    std::string reason;   ///< format | unknown | revoked | expired | machine | network
    std::string message;  ///< safe to show verbatim
};

class LicenseClient {
public:
    /// `baseUrl` is the server root, for example https://license.example.com.
    explicit LicenseClient(std::string baseUrl, HttpClient& http);

    void setBaseUrl(std::string baseUrl);
    [[nodiscard]] const std::string& baseUrl() const noexcept { return baseUrl_; }

    /// Android credential exchanges disable redirects to prevent HTTPS downgrades.
    void setFollowRedirects(bool follow) noexcept { followRedirects_ = follow; }

    /// Exchanges a code for a signed envelope. `machineId` binds the license to
    /// this PC on the first activation.
    [[nodiscard]] Result<ActivationResponse> activate(std::string_view code, std::string_view machineId,
                                                      std::string_view clientVersion,
                                                      uint32_t timeoutMs = 15000,
                                                      bool pollApproval = false);

    /// Re-confirms that this license is still entitled to run, and returns a
    /// fresh envelope.
    ///
    /// This is the only thing that makes a revoke or a suspension take effect
    /// while the app is running: the envelope from activation is a signed blob
    /// that stays valid for its own lifetime, and nothing in it changes when an
    /// admin revokes the code. The server holds the current state, so the client
    /// has to ask.
    [[nodiscard]] Result<HeartbeatResponse> heartbeat(std::string_view code,
                                                     std::string_view machineId,
                                                     std::string_view clientVersion,
                                                     uint32_t timeoutMs = 15000);

    /// Redeems a one-time extend key against an already-activated license and
    /// returns a fresh envelope with the added days. Fails with reason "used",
    /// "unknown", "expired" or "machine" when the key cannot be applied.
    [[nodiscard]] Result<ExtendResponse> extend(std::string_view code, std::string_view machineId,
                                                std::string_view extendKey,
                                                uint32_t timeoutMs = 15000);

    /// Liveness probe. Used by the login screen to tell "server is down" apart
    /// from "that code is wrong".
    [[nodiscard]] Result<std::string> health(uint32_t timeoutMs = 5000);

private:
    [[nodiscard]] Result<HttpResponse> postJson(std::string url, std::string body, uint32_t timeoutMs);
    bool followRedirects_ = true;
    std::string baseUrl_;
    HttpClient& http_;
};

} // namespace zephyr::net
