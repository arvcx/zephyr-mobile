#include "Network/LicenseService.hpp"

#include <ctime>

#include "Core/Logger.hpp"
#include "Core/Version.hpp"
#include "Network/LicenseClient.hpp"

namespace zephyr::net {

namespace {

constexpr const char* kSubsystem = "net.license";

std::string reasonFor(core::ErrorCode code) {
    switch (code) {
    case core::ErrorCode::LICENSE_EXPIRED: return "expired";
    case core::ErrorCode::LICENSE_MACHINE_MISMATCH: return "machine";
    case core::ErrorCode::LICENSE_MALFORMED:
    case core::ErrorCode::LICENSE_INVALID_SIGNATURE:
    case core::ErrorCode::LICENSE_UNSUPPORTED_VERSION: return "invalid";
    case core::ErrorCode::LICENSE_SERVER_UNREACHABLE: return "network";
    default: return "invalid";
    }
}

LicenseState failure(std::string message, std::string reason) {
    LicenseState state;
    state.active = false;
    state.message = std::move(message);
    state.reason = std::move(reason);
    return state;
}

/// Whole days between now and an expiry, for the footer and the dialog. The
/// values are epoch-seconds; a perpetual license (expiry 0) reports -1 and an
/// already-expired one reports a negative count so callers can tell the three
/// cases apart without a second flag.
int daysRemainingFor(int64_t expiresAt) {
    if (expiresAt <= 0) {
        return -1;
    }
    const int64_t nowSeconds = static_cast<int64_t>(std::time(nullptr));
    const int64_t delta = expiresAt - nowSeconds;
    // Round towards zero but keep the sign: an expiry one hour away reads "0
    // days" (still valid), and one hour past reads 0 too, so the boundary is
    // handled by checking expiresAt against now rather than the integer.
    if (delta < 0) {
        return -static_cast<int>((-delta + 86399) / 86400);
    }
    return static_cast<int>(delta / 86400);
}

/// The server's own refusal reason, when it sent one, and the transport's
/// re-derivation otherwise.
///
/// The round trip through ErrorCode loses information on purpose: the codes are
/// a coarse bucket set shared with the offline path, so "unknown" (a code the
/// store has never heard of) and "banned" both land on LICENSE_SERVER_UNREACHABLE
/// and "revoked" shares LICENSE_EXPIRED. Reading the `reason` the client stashed
/// in the error context first keeps the wire word intact, which is what the UI's
/// message table switches on; without this a wrong code tells the user to check
/// their internet connection.
std::string refusalReason(const core::Error& error) {
    const std::string_view fromServer = error.contextValue("reason");
    if (!fromServer.empty()) {
        return std::string(fromServer);
    }
    return reasonFor(error.code());
}

} // namespace

LicenseService::LicenseService(core::LicenseManager& license, core::SecureStorage& secrets,
                               HttpClient& http, std::string baseUrl)
    : license_(license), secrets_(secrets), http_(http), baseUrl_(std::move(baseUrl)) {}

void LicenseService::setBaseUrl(std::string baseUrl) {
    baseUrl_ = std::move(baseUrl);
}

LicenseState LicenseService::describeActive() const {
    LicenseState state;
    state.active = license_.isActive();
    if (!state.active) {
        state.reason = "invalid";
        state.message = license_.lastError().toString();
        return state;
    }
    state.licensee = license_.licensee();
    state.edition = core::toString(license_.edition());
    state.maxBots = license_.maxBots();
    state.expiresAt = license_.hasData() ? license_.data().expiresAt : 0;
    state.daysRemaining = daysRemainingFor(state.expiresAt);
    return state;
}

LicenseState LicenseService::activateEnvelope(std::string_view envelope, bool persist) {
    core::Status status = license_.activate(envelope);
    if (!status.isOk()) {
        const core::Error& error = license_.lastError();
        LUM_WARN(kSubsystem, "envelope rejected: %s", error.toString().c_str());
        return failure(error.toString(), reasonFor(error.code()));
    }
    if (persist) {
        core::Status stored = secrets_.store(kStorageKey, envelope);
        if (!stored.isOk()) {
            // The license is valid, only the write failed. Say so instead of
            // pretending the sign in worked when it will not survive a restart.
            LUM_WARN(kSubsystem, "could not persist the license: %s", stored.error().toString().c_str());
            return describeActive();
        }
    }
    return describeActive();
}

LicenseState LicenseService::restoreStored() {
    license_.deactivate();

    Result<std::string> stored = secrets_.load(kStorageKey);
    if (stored.hasError()) {
        return failure("no license on this PC yet", "none");
    }
    LUM_INFO(kSubsystem, "verifying the stored license offline");
    LicenseState state = activateEnvelope(stored.value(), false);
    if (state.active) {
        // The code is restored alongside the envelope so the heartbeat can run
        // after a restart. Without it a relaunch would verify the cached envelope
        // and then never ask the server anything again, which is precisely the
        // window in which a revoked license keeps working.
        Result<std::string> code = secrets_.load(kCodeStorageKey);
        if (!code.hasError()) {
            const std::lock_guard lock(heartbeatMutex_);
            code_ = code.value();
        }
    }
    return state;
}

LicenseState LicenseService::signIn(std::string_view code, bool pollApproval) {
    const std::string trimmed(code);
    if (trimmed.empty()) {
        return failure("enter your license code", "format");
    }

    LicenseClient client(baseUrl_, http_);
    Result<ActivationResponse> response =
        client.activate(trimmed, core::LicenseManager::machineId(), ZEPHYR_VERSION_STRING,
                        15000, pollApproval);
    if (response.hasError()) {
        const core::Error& error = response.error();
        const std::string reason = refusalReason(error);
        const bool approval = reason.starts_with("approval_");
        return failure(approval ? std::string(error.message()) : error.toString(), reason);
    }

    // The server's say is only a hint. The signature decides.
    LicenseState state = activateEnvelope(response.value().envelope, true);
    if (state.active) {
        state.firstActivation = response.value().firstActivation;
        // Remembered so the heartbeat has something to quote back, and kept next
        // to the envelope so the two cannot drift apart. Without it the app could
        // verify the envelope forever but never ask whether the license was
        // revoked, which is the one question the offline path cannot answer.
        {
            const std::lock_guard lock(heartbeatMutex_);
            code_ = trimmed;
            offlineFor_ = std::chrono::seconds(0);
            // A fresh activation is a fresh grace window whose clock starts now.
            lastContactSteady_ = std::chrono::steady_clock::now();
        }
        static_cast<void>(secrets_.store(kCodeStorageKey, trimmed));
    }
    return state;
}

bool LicenseService::hasLapsedStoredCode() const {
    const Result<std::string> code = secrets_.load(kCodeStorageKey);
    return code.hasValue() && !code.value().empty();
}

LicenseState LicenseService::extendWithKey(std::string_view extendKey) {
    std::string code;
    {
        const std::lock_guard lock(heartbeatMutex_);
        code = code_;
    }
    // At the gate the license lapsed, so `restoreStored` never loaded the code
    // (it only does that for an *active* license). Read it from storage: the key
    // still belongs to a known code, and that is what the server extends.
    if (code.empty()) {
        const Result<std::string> stored = secrets_.load(kCodeStorageKey);
        if (stored.hasValue()) {
            code = stored.value();
        }
    }
    // An extend key is applied to a license the server knows by code. A pasted
    // envelope has no code, so there is nothing for the key to extend.
    if (code.empty()) {
        return failure("this license was installed from an envelope and cannot be extended here",
                       "invalid");
    }
    // Deliberately NOT gated on license_.isActive(): the whole point of an
    // extend key is to revive a lapsed license, and the server is the authority
    // on whether the code still exists. The machine binding the server enforces
    // is what stops a stranger extending someone else's license.
    const std::string trimmed(extendKey);
    if (trimmed.empty()) {
        return failure("enter your extend key", "format");
    }

    LicenseClient client(baseUrl_, http_);
    Result<ExtendResponse> response =
        client.extend(code, core::LicenseManager::machineId(), trimmed);
    if (response.hasError()) {
        const core::Error& error = response.error();
        return failure(error.toString(), refusalReason(error));
    }

    // The server's say is only a hint; the signature decides. A fresh envelope
    // is verified and stored, so the added days survive a restart.
    LicenseState state = activateEnvelope(response.value().envelope, true);
    if (state.active) {
        // A successful extend is also a successful server contact, so the grace
        // clock restarts: the license is provably good right now. The code is
        // remembered (and re-stored) so the heartbeat can run off the revived
        // license, which it could not before because a lapsed license has no
        // loaded code.
        {
            const std::lock_guard lock(heartbeatMutex_);
            code_ = code;
            offlineFor_ = std::chrono::seconds(0);
            lastContactSteady_ = std::chrono::steady_clock::now();
        }
        static_cast<void>(secrets_.store(kCodeStorageKey, code));
    }
    return state;
}

LicenseState LicenseService::heartbeat() {
    std::string code;
    {
        const std::lock_guard lock(heartbeatMutex_);
        code = code_;
    }
    if (code.empty()) {
        // This beat runs on its own instance (Application constructs one per
        // beat), so only a beat in the same instance that activated has a code
        // here. extendWithKey hit the same shape and reads storage; do that,
        // because a relaunch must keep asking the server -- this is the window
        // in which a revoked license would otherwise keep working forever.
        const Result<std::string> stored = secrets_.load(kCodeStorageKey);
        if (stored.hasValue()) {
            code = stored.value();
        }
    }
    if (code.empty()) {
        // No code in this instance and none in storage: the license arrived as
        // a pasted envelope, so there is no code to ask the server about and
        // nothing to revoke. Reported as still active rather than as a failure:
        // it is a limitation, not a problem.
        LicenseState state = describeActive();
        state.message.clear();
        return state;
    }
    if (!license_.isActive()) {
        return failure("no license is active", "invalid");
    }

    LicenseClient client(baseUrl_, http_);
    Result<HeartbeatResponse> response =
        client.heartbeat(code, core::LicenseManager::machineId(), ZEPHYR_VERSION_STRING);

    if (response.hasError()) {
        const core::Error& error = response.error();
        const std::string reason = refusalReason(error);
        if (reason != "network") {
            // A refusal: revoked, expired, suspended, or the wrong machine. The
            // stored envelope is dropped so it cannot be used again, and the
            // reason is the server's so the UI can say something useful.
            {
                const std::lock_guard lock(heartbeatMutex_);
                offlineFor_ = std::chrono::seconds(0);
            }
            license_.deactivate();
            static_cast<void>(secrets_.erase(kStorageKey));
            static_cast<void>(secrets_.erase(kCodeStorageKey));
            {
                const std::lock_guard lock(heartbeatMutex_);
                code_.clear();
            }
            LUM_WARN(kSubsystem, "heartbeat refused (%s): %s", reason.c_str(),
                     error.message().data());
            return failure(error.message().empty() ? std::string("the server refused this license")
                                                    : std::string(error.message()),
                           reason);
        }

        // Unreachable. The locally verified envelope is still valid, so the
        // license keeps working; what accumulates is how long it has been
        // unverifiable -- measured on the monotonic clock, NOT as a sum of
        // heartbeat intervals. A sum would let a slowed cadence (or a heartbeat
        // that never fires because the frame loop is starved) stretch the grace
        // window, and the grace window is the one timer a cracked client would
        // most want to extend.
        const auto now = std::chrono::steady_clock::now();
        std::chrono::seconds offline{0};
        {
            const std::lock_guard lock(heartbeatMutex_);
            if (lastContactSteady_ == std::chrono::steady_clock::time_point{}) {
                // No successful contact this session: start counting from the
                // first unreachable reply so a fresh launch still gets a full
                // grace window rather than an instant lock.
                lastContactSteady_ = now;
            }
            offlineFor_ = std::chrono::duration_cast<std::chrono::seconds>(now - lastContactSteady_);
            offline = offlineFor_;
        }
        if (offline.count() >= static_cast<std::chrono::seconds>(kOfflineLockSeconds).count()) {
            LUM_WARN(kSubsystem,
                     "no license server contact for %lld s; locking the app until it can check again",
                     static_cast<long long>(offline.count()));
            return failure("could not reach the license server to confirm this license",
                           "grace");
        }

        LUM_INFO(kSubsystem, "license server unreachable (%lld s so far); running on the stored license",
                 static_cast<long long>(offline.count()));
        LicenseState state = describeActive();
        state.message.clear();
        state.offlineGrace = true;
        state.nextHeartbeatSeconds = kHeartbeatSeconds;
        return state;
    }

    // Accepted. The envelope is replaced because the bot allowance may have
    // changed, and the failure streak resets. The contact time is stamped so the
    // grace clock restarts from here.
    {
        const std::lock_guard lock(heartbeatMutex_);
        offlineFor_ = std::chrono::seconds(0);
        lastContactSteady_ = std::chrono::steady_clock::now();
        nextHeartbeatSeconds_.store(response.value().nextInSeconds);
    }
    // Persisted, so a restart during an outage does not lose the fresh envelope
    // and fall back to whatever was cached at activation.
    LicenseState state = activateEnvelope(response.value().envelope, true);
    if (state.active) {
        state.offlineGrace = false;
        state.nextHeartbeatSeconds = response.value().nextInSeconds;
    }
    return state;
}

void LicenseService::signOut() {
    license_.deactivate();
    {
        const std::lock_guard lock(heartbeatMutex_);
        code_.clear();
        offlineFor_ = std::chrono::seconds(0);
        lastContactSteady_ = std::chrono::steady_clock::time_point{};
        nextHeartbeatSeconds_.store(0);
    }
    // Both keys go: leaving the code behind would let a later sign-in with a
    // different code heartbeat against the previous one.
    static_cast<void>(secrets_.erase(kStorageKey));
    core::Status erased = secrets_.erase(kCodeStorageKey);
    if (!erased.isOk()) {
        LUM_INFO(kSubsystem, "nothing stored to erase");
    }
    LUM_INFO(kSubsystem, "signed out");
}

} // namespace zephyr::net
