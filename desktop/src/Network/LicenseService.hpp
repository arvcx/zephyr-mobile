#pragma once

// License sign in, the way the login screen drives it.
//
// Three responsibilities that have to live together or the app ends up in an
// inconsistent state:
//   1. exchange a short code for a signed envelope (Network/LicenseClient),
//   2. verify that envelope offline (Core/LicenseManager, public key only),
//   3. keep it in SecureStorage, never in the config file.
//
// Step 2 is what makes step 1 safe to trust: if the server lies, the signature
// does not check out and the license is refused. Step 3 is why a stolen config
// file is not a stolen license.
//
// Every entry point is blocking (it performs HTTP) and must run on the task
// pool, never on the UI thread.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

#include "Core/License.hpp"
#include "Core/Storage.hpp"
#include "Network/HttpClient.hpp"

namespace zephyr::net {

inline constexpr auto kDiscordApprovalPollInterval = std::chrono::seconds(6);

/// Everything the login screen needs to draw itself, for one outcome.
struct LicenseState {
    bool active = false;
    /// Plain, user facing. Empty on success.
    std::string message;
    /// Machine readable form of `message`: machine, unknown, expired, revoked,
    /// format, network. Drives the icon and the colour.
    std::string reason;
    std::string licensee;
    std::string edition;
    int maxBots = 0;
    int64_t expiresAt = 0;
    /// Whole days left before `expiresAt`. Negative when already expired, and
    /// sentinel `-1` when the license is perpetual (expiresAt == 0). Derived, so
    /// the footer and the dialog agree without re-doing the arithmetic.
    int daysRemaining = -1;
    bool firstActivation = false;
    /// Seconds until the next heartbeat is due. Zero when the app is not
    /// heartbeating, which is the case when the license came from a pasted
    /// envelope rather than from this server.
    uint32_t nextHeartbeatSeconds = 0;
    /// True while the app is running on a locally verified envelope because the
    /// server could not be reached. The UI shows this: a user who cannot tell
    /// "offline, still licensed" from "licensed" has no way to report a real
    /// problem.
    bool offlineGrace = false;
};

class LicenseService {
public:
    /// SecureStorage key. The envelope is a signed blob, not a password, but it
    /// is still the thing that unlocks the product so it stays out of the
    /// world readable config file.
    static constexpr std::string_view kStorageKey = "license.envelope";

    /// The code the envelope was bought with. Stored beside it and cleared with
    /// it, so the heartbeat always quotes the license it belongs to.
    static constexpr std::string_view kCodeStorageKey = "license.code";

    LicenseService(core::LicenseManager& license, core::SecureStorage& secrets, HttpClient& http,
                   std::string baseUrl);

    void setBaseUrl(std::string baseUrl);
    [[nodiscard]] const std::string& baseUrl() const noexcept { return baseUrl_; }

    /// Verifies the stored envelope and activates it. Called once by
    /// AppContext::restoreLicense() during startup, before any entry point looks
    /// at the license.
    [[nodiscard]] LicenseState restoreStored();

    /// Describes the license the manager is currently holding. Used by the login
    /// gate, which reads the state startup established rather than restoring it
    /// a second time.
    [[nodiscard]] LicenseState describeActive() const;

    /// True when a license code is stored on this PC but no license is currently
    /// active — the returning user whose license lapsed. The gate reads this to
    /// offer "extend with a key" alongside a fresh activation, since that is the
    /// most common reason a known code appears at the gate again.
    [[nodiscard]] bool hasLapsedStoredCode() const;

    /// Exchanges a code for an envelope, verifies it, then stores it. Returns
    /// an inactive state with `reason` set when approval is pending or sign-in fails.
    [[nodiscard]] LicenseState signIn(std::string_view code, bool pollApproval = false);

    /// Accepts an envelope directly. Used by the Settings page, which already
    /// had a paste box, and by tests.
    [[nodiscard]] LicenseState activateEnvelope(std::string_view envelope, bool persist);

    /// Redeems a one-time extend key against the stored license and adds the
    /// days it carries. Requires an active license whose code is known (i.e. one
    /// that came through this server, not a pasted envelope). The fresh envelope
    /// is verified and stored, so a successful extend is durable across restarts.
    [[nodiscard]] LicenseState extendWithKey(std::string_view extendKey);

    /// Forgets the license: clears the stored envelope and returns the app to
    /// the signed out state.
    void signOut();

    /// Asks the server whether the stored license is still entitled to run, and
    /// adopts whatever it says.
    ///
    /// The distinction that matters is between a refusal and an unreachable
    /// server, and this returns it rather than flattening both into "inactive":
    ///
    ///   * refused  -> the license was revoked, expired or suspended. The app
    ///                 must stop, and `reason` says which so the user can act.
    ///   * offline  -> nothing is known either way. The stored envelope is still
    ///                 locally valid, so the license keeps working. Locking a
    ///                 paying user out because their network blipped is worse
    ///                 than the revocation delay it would buy.
    ///
    /// `reason` is "network" for the second case and "grace" once the offline
    /// streak passes `kOfflineLockSeconds`, which is where the trade tips the
    /// other way.
    [[nodiscard]] LicenseState heartbeat();

    /// How long the app keeps honouring a license it cannot reach the server
    /// about. Seven days: this product's users run bots through SOCKS5 proxies,
    /// so an unreachable server is a routine event here, not an incident, and
    /// cutting a paying user off for one is the single largest source of support
    /// tickets there is. The envelope is signed and carries its own expiry, so a
    /// revoked license still stops when it expires -- the grace only covers the
    /// gap until the next successful heartbeat.
    static constexpr uint32_t kOfflineLockSeconds = 7u * 24u * 60u * 60u;  // 604800
    /// How often a heartbeat is attempted. Matches the server's default; the
    /// server's own `next_in_seconds` overrides it once one has answered.
    static constexpr uint32_t kHeartbeatSeconds = 300;

private:
    core::LicenseManager& license_;
    core::SecureStorage& secrets_;
    HttpClient& http_;
    std::string baseUrl_;
    /// The code the stored envelope was activated with, needed to heartbeat.
    /// Empty when the license was pasted in as an envelope rather than bought
    /// through this server, in which case there is nothing to ask about.
    std::string code_;
    /// Consecutive unreachable heartbeats, as a duration rather than a count so
    /// the cadence the server asked for does not change what the grace period
    /// means. Guarded with the rest of the heartbeat state because the heartbeat
    /// runs on the task pool while the UI reads the description.
    mutable std::mutex heartbeatMutex_;
    /// How long it has been unverifiable, as a real duration measured on the
    /// monotonic clock since the last successful contact (see lastContactSteady_).
    std::chrono::seconds offlineFor_{0};
    /// The steady-clock instant of the last successful server contact. The grace
    /// period is the elapsed time since this, not a sum of heartbeat intervals,
    /// so changing the server's cadence -- or the system wall clock, which the
    /// monotonic clock ignores -- cannot stretch or shrink the window.
    std::chrono::steady_clock::time_point lastContactSteady_{};
    std::atomic<uint32_t> nextHeartbeatSeconds_{0};
};

} // namespace zephyr::net
