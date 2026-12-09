#pragma once

// Login controller: the only thing that writes LoginState.
//
// The exchange itself is unchanged engine code (net::LicenseService::signIn), it
// is just dispatched to the task pool and its result folded into the view state
// here, so no HTTP runs on the frame thread and no render function contains
// business logic. The controller borrows the service and the task manager; it
// owns nothing the app needs after the window closes, and the worker captures the
// service and its result slot by value so a close mid request cannot dangle.

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>

#include "Network/LicenseService.hpp"
#include "UI/Login/LoginState.hpp"

namespace zephyr::core {
class TaskManager;
}

namespace zephyr::ui::login {

class LoginController {
public:
    LoginController() = default;
    LoginController(const LoginController&) = delete;
    LoginController& operator=(const LoginController&) = delete;

    /// Borrows the service (a shared copy is taken for the worker) and the pool.
    void initialize(std::shared_ptr<net::LicenseService> service, core::TaskManager* tasks);
    /// The state the controller writes. Must outlive the controller.
    void bindState(LoginState& state) { state_ = &state; }

    void setServerUrl(std::string url);
    [[nodiscard]] const std::string& serverUrl() const;

    /// Kicks off a sign in with whatever is in the input buffer. No-op when a
    /// request is already running or the buffer is blank.
    void submit();
    void retry() { submit(); }

    /// Redeems whatever is in the input buffer as a one-time extend key against
    /// the lapsed license already on this PC. Only meaningful at the gate when
    /// `LoginState::expiredPrior` is set; the same buffer holds either a code or
    /// an extend key, so the two never need separate fields on the gate.
    void extend();

    /// Drains a finished request into the state. Called once per frame, never
    /// from the worker.
    void poll();

    /// Folds a heartbeat refusal into the state: the license was revoked while
    /// the app was running. Same shape as any other error so the banner draws it.
    void applyRefusal(const std::string& reason, const std::string& message);

    [[nodiscard]] bool running() const noexcept {
        return running_.load(std::memory_order_acquire) ||
               (state_ != nullptr && state_->phase == LoginPhase::AwaitingDiscord);
    }
    /// One-shot: true on the single frame a sign in succeeded.
    bool takeJustSignedIn() { return justSignedIn_.exchange(false, std::memory_order_acq_rel); }

    /// The editable buffer, handed to ImGui::InputTextWithHint by the view.
    /// Non-const because ImGui edits it in place; the view only ever passes it
    /// through, never reads business meaning from it.
    char* inputBuffer() { return state_ != nullptr ? state_->licenseCode : nullptr; }
    [[nodiscard]] bool inputEmpty() const;

private:
    struct Slot {
        std::mutex mutex;
        net::LicenseState state;
        std::atomic<bool> finished{false};
    };

    void beginSignIn(bool pollApproval);
    void applyResult(const net::LicenseState& result);
    void setError(LoginErrorKind kind, std::string title, std::string detail, bool network);
    /// Replaces the activation host wherever it appears in a message with a
    /// neutral placeholder, so a transport error that names the host cannot put
    /// the endpoint on screen.
    [[nodiscard]] std::string redactServer(std::string detail) const;

    std::shared_ptr<net::LicenseService> service_;
    core::TaskManager* tasks_ = nullptr;
    LoginState* state_ = nullptr;
    std::string serverUrl_;
    std::shared_ptr<Slot> slot_;
    std::chrono::steady_clock::time_point nextApprovalPoll_{};
    std::atomic<bool> running_{false};
    std::atomic<bool> justSignedIn_{false};
};

} // namespace zephyr::ui::login
