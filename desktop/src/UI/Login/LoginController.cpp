#include "UI/Login/LoginController.hpp"

#include <string_view>
#include <utility>

#include "Core/Error.hpp"
#include "Core/Logger.hpp"
#include "Core/TaskManager.hpp"

namespace zephyr::ui::login {

namespace {

constexpr const char* kSubsystem = "ui.login";

/// Folds every wire reason the license path can produce into one of the view's
/// friendly buckets. The strings are the ones LicenseService/LicenseClient set
/// ("network", "grace", "invalid", "format", "expired", "machine", "revoked",
/// "banned"); anything unrecognised is a generic failure rather than a raw dump.
LoginErrorKind kindForReason(std::string_view reason) {
    if (reason == "network" || reason == "grace") {
        return LoginErrorKind::ServerUnreachable;
    }
    if (reason == "invalid" || reason == "format") {
        return LoginErrorKind::InvalidLicense;
    }
    if (reason == "expired") {
        return LoginErrorKind::Expired;
    }
    if (reason == "machine") {
        return LoginErrorKind::MachineMismatch;
    }
    if (reason == "revoked") {
        return LoginErrorKind::Revoked;
    }
    if (reason == "banned") {
        return LoginErrorKind::Suspended;
    }
    return LoginErrorKind::Unknown;
}

/// The user-facing sentence for each bucket. A table, not a switch full of
/// literals, so the copy lives in one place.
constexpr std::string_view titleFor(LoginErrorKind kind) {
    switch (kind) {
    case LoginErrorKind::ServerUnreachable:
        return "Could not reach the license server. Check your internet connection or try again "
               "later.";
    case LoginErrorKind::InvalidLicense:
        return "This license code is not valid.";
    case LoginErrorKind::Expired:
        return "This license has expired.";
    case LoginErrorKind::MachineMismatch:
        return "This license is bound to a different machine.";
    case LoginErrorKind::Revoked:
        return "This license has been revoked.";
    case LoginErrorKind::Suspended:
        return "This account is suspended.";
    case LoginErrorKind::Busy:
        return "The app is busy. Try again in a moment.";
    case LoginErrorKind::None:
    case LoginErrorKind::Unknown:
        break;
    }
    return "Something went wrong signing you in. Please try again.";
}

} // namespace

std::string LoginController::redactServer(std::string detail) const {
    if (serverUrl_.empty()) {
        return detail;
    }
    std::string out;
    out.reserve(detail.size());
    size_t pos = 0;
    for (;;) {
        const size_t found = detail.find(serverUrl_, pos);
        if (found == std::string::npos) {
            out.append(detail, pos, std::string::npos);
            break;
        }
        out.append(detail, pos, found - pos);
        out.append("<server>");
        pos = found + serverUrl_.size();
    }
    return out;
}

void LoginController::initialize(std::shared_ptr<net::LicenseService> service,
                                 core::TaskManager* tasks) {
    service_ = std::move(service);
    tasks_ = tasks;
}

void LoginController::setServerUrl(std::string url) {
    serverUrl_ = std::move(url);
    if (state_ != nullptr) {
        state_->serverUrl = serverUrl_;
    }
}

const std::string& LoginController::serverUrl() const { return serverUrl_; }

bool LoginController::inputEmpty() const {
    if (state_ == nullptr) {
        return true;
    }
    const std::string_view code(state_->licenseCode);
    return code.find_first_not_of(" \t") == std::string_view::npos;
}

void LoginController::submit() {
    if (!running()) {
        beginSignIn(false);
    }
}

void LoginController::beginSignIn(bool pollApproval) {
    if (state_ == nullptr || service_ == nullptr || tasks_ == nullptr) {
        return;
    }
    if (inputEmpty()) {
        state_->phase = LoginPhase::Error;
        state_->error = LoginError{};
        state_->error->kind = LoginErrorKind::InvalidLicense;
        state_->error->title = std::string(titleFor(LoginErrorKind::InvalidLicense));
        state_->error->endpoint = serverUrl_;
        return;
    }
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) {
        return;
    }

    const std::string code(state_->licenseCode);
    state_->error.reset();
    if (!pollApproval) {
        state_->phase = LoginPhase::Submitting;
        state_->server = ServerStatus::Checking;
    }

    // The worker captures the service and the slot by value: closing the window
    // mid request must not leave it dereferencing memory this object no longer
    // owns.
    auto service = service_;
    auto slot = std::make_shared<Slot>();
    slot_ = slot;
    core::Status queued = tasks_->submit([service, code, slot, pollApproval] {
        net::LicenseState result = service->signIn(code, pollApproval);
        {
            std::lock_guard lock(slot->mutex);
            slot->state = std::move(result);
        }
        slot->finished.store(true, std::memory_order_release);
    });
    if (!queued.isOk()) {
        slot_.reset();
        running_.store(false, std::memory_order_release);
        state_->server = ServerStatus::Unknown;
        state_->phase = LoginPhase::Error;
        setError(LoginErrorKind::Busy, std::string(titleFor(LoginErrorKind::Busy)),
                 queued.error().toString(), false);
    }
}

void LoginController::extend() {
    if (state_ == nullptr || service_ == nullptr || tasks_ == nullptr || running()) {
        return;
    }
    if (inputEmpty()) {
        state_->phase = LoginPhase::Error;
        state_->error = LoginError{};
        state_->error->kind = LoginErrorKind::InvalidLicense;
        state_->error->title = "Enter your extend key.";
        state_->error->endpoint = serverUrl_;
        return;
    }
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) {
        return;
    }

    const std::string key(state_->licenseCode);
    state_->error.reset();
    state_->phase = LoginPhase::Submitting;
    state_->server = ServerStatus::Checking;

    // Captures by value for the same reason submit() does: closing the window
    // mid request must not leave a dangling reference.
    auto service = service_;
    auto slot = std::make_shared<Slot>();
    slot_ = slot;
    core::Status queued = tasks_->submit([service, key, slot] {
        net::LicenseState result = service->extendWithKey(key);
        {
            std::lock_guard lock(slot->mutex);
            slot->state = std::move(result);
        }
        slot->finished.store(true, std::memory_order_release);
    });
    if (!queued.isOk()) {
        running_.store(false, std::memory_order_release);
        state_->server = ServerStatus::Unknown;
        setError(LoginErrorKind::Busy, std::string(titleFor(LoginErrorKind::Busy)),
                 queued.error().toString(), false);
    }
}

void LoginController::poll() {
    if (state_ == nullptr) {
        return;
    }
    auto slot = slot_;
    if (slot == nullptr) {
        if (state_->phase == LoginPhase::AwaitingDiscord &&
            std::chrono::steady_clock::now() >= nextApprovalPoll_) {
            beginSignIn(true);
        }
        return;
    }
    if (!slot->finished.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    slot_.reset();
    running_.store(false, std::memory_order_release);
    net::LicenseState result;
    {
        std::lock_guard lock(slot->mutex);
        result = slot->state;
    }
    applyResult(result);
}

void LoginController::applyResult(const net::LicenseState& result) {
    state_->error.reset();
    if (result.active) {
        state_->phase = LoginPhase::Success;
        state_->signedIn = true;
        state_->server = ServerStatus::Online;
        state_->licensee = result.licensee;
        state_->edition = result.edition;
        state_->maxBots = result.maxBots;
        state_->nextHeartbeatSeconds = result.nextHeartbeatSeconds;
        state_->offlineGrace = result.offlineGrace;
        state_->firstActivation = result.firstActivation;
        justSignedIn_.store(true, std::memory_order_release);
        return;
    }
    if (result.reason == "approval_pending") {
        state_->phase = LoginPhase::AwaitingDiscord;
        state_->server = ServerStatus::Online;
        nextApprovalPoll_ = std::chrono::steady_clock::now() + net::kDiscordApprovalPollInterval;
        return;
    }

    const LoginErrorKind kind = kindForReason(result.reason);
    state_->phase = LoginPhase::Error;
    state_->signedIn = false;
    // A sign in that came back refused used to be silent: the banner drew the
    // reason and nothing else recorded it, so a user reporting "the token won't
    // go in" had no trail to read. The reason and the server's own message go to
    // the log now, next to the success line the service already writes.
    LUM_WARN(kSubsystem, "sign in refused (%s): %s", result.reason.c_str(),
             result.message.c_str());
    // A network failure never reached the host; everything else is the server
    // answering, so the footer reads as online.
    state_->server = kind == LoginErrorKind::ServerUnreachable ? ServerStatus::Offline
                                                               : ServerStatus::Online;
    if (result.reason.starts_with("approval_")) {
        setError(kind, result.message, {}, false);
    } else {
        setError(kind, std::string(titleFor(kind)), result.message,
                 kind == LoginErrorKind::ServerUnreachable);
    }
}

void LoginController::applyRefusal(const std::string& reason, const std::string& message) {
    if (state_ == nullptr) {
        return;
    }
    const LoginErrorKind kind = kindForReason(reason);
    state_->phase = LoginPhase::Error;
    state_->signedIn = false;
    state_->server =
        kind == LoginErrorKind::ServerUnreachable ? ServerStatus::Offline : ServerStatus::Online;
    setError(kind, std::string(titleFor(kind)), message,
             kind == LoginErrorKind::ServerUnreachable);
}

void LoginController::setError(LoginErrorKind kind, std::string title, std::string detail,
                               bool network) {
    LoginError error;
    error.kind = kind;
    error.title = std::move(title);
    error.detail = redactServer(detail);
    error.endpoint = serverUrl_;
    error.network = network;
    error.hasDetail = !error.detail.empty();
    state_->error = std::move(error);
}

} // namespace zephyr::ui::login
