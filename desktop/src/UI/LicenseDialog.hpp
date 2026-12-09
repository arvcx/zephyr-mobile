#pragma once

// The license popup, opened by clicking the footer summary.
//
// This is the whole of what used to be the Settings page's License section, and
// it deliberately is not a page: PRD v0.1 §5 and §12 remove Settings from the
// nav, and §12 puts license information "in the footer or a small panel". The
// summary line in the footer is enough for "who am I licensed as and when does
// the next heartbeat land", which is what a user checks daily; redeeming a
// different code or pasting an envelope for an offline install is not daily at
// all, so it lives one click away instead of on a permanent tab.
//
// Both network paths run on the task pool. The worker captures the service and
// the result slot *by value*, so closing the window mid request cannot leave a
// thread dereferencing a service this object no longer owns.

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>

#include "Network/LicenseService.hpp"
#include "UI/UIWidgets.hpp"

namespace zephyr::core {
class TaskManager;
} // namespace zephyr::core

namespace zephyr::ui {

class LicenseDialog {
public:
    /// Draws the popup when it is open. Safe to call every frame; it does
    /// nothing at all while closed.
    ///
    /// No "am I signed in" parameter on purpose: UIManager re-derives that from
    /// the license manager every frame, so a redeem that succeeds here shows up
    /// without this object having to report it, and a sign out cannot leave a
    /// stale flag behind.
    void draw(std::shared_ptr<net::LicenseService> service, core::TaskManager& tasks);

    void open() { open_ = true; }
    [[nodiscard]] bool isOpen() const { return open_; }

private:
    /// The shared result cell a worker writes into. `finished` is the flag the
    /// render side polls, and it is released after the value is written so the
    /// mutex is never held across an HTTP request.
    struct Slot {
        std::mutex mutex;
        net::LicenseState state;
        std::atomic<bool> finished{false};
    };

    /// Kicks off a redeem or an extend, whichever `mode` selects. Returns false
    /// when a request is already in flight, so a double click is not two
    /// exchanges.
    enum class Mode { Redeem, Extend, PollApproval };
    bool beginExchange(std::shared_ptr<net::LicenseService> service,
                       core::TaskManager& tasks, const std::string& value, Mode mode);
    /// Takes a finished result, if there is one. Called once per frame, before
    /// the open check, so a request that lands while the popup is closed is not
    /// lost.
    void poll();

    bool open_ = false;
    bool busy_ = false;
    bool awaitingApproval_ = false;
    std::chrono::steady_clock::time_point nextApprovalPoll_{};
    /// Mirrors the gate's field so the code survives the popup being closed and
    /// reopened, rather than being retyped.
    std::string code_;
    /// The one-time key that adds days to the current license.
    std::string extendKey_;
    /// The last outcome, drawn under the form until it is acted on.
    std::string status_;
    StatusKind statusKind_ = StatusKind::Neutral;
    std::shared_ptr<Slot> slot_;
};

} // namespace zephyr::ui
