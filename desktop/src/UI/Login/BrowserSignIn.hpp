#pragma once

// Spawns Chromium (or Edge, or any Chrome-derivative) with a remote-debugging
// port on loopback, talks the Chrome DevTools Protocol over it, and lifts
// Growtopia's ltoken out of the sign-in session the user performs there.
//
// Why this exists: WebView2 is optional on Windows Server 2016/2019 VPSen, so
// the Google pane cannot open there. gl_server ships its own Chromium
// (chrome\chrome.exe 133.0.6943.53 + chromedriver.exe) and drives the Google
// flow through it; this is the same idea, without the driver -- CDP speaks for
// itself. The WebView2 pane lifts the token through CookieManager; this one
// lifts it through `Network.getCookies`. Same token, different store.
//
// Only the facts the pane needs are public: state, token, result. The browser
// is spawned on a worker thread and killed when the object dies.

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

#include "UI/Login/GoogleSignIn.hpp"

namespace zephyr::ui {

/// Runs one browser sign-in against a spawned Chromium, exposed through the
/// same `GoogleSignIn`-shaped API the pane uses. `start()` is the only entry
/// point: give it the dashboard's Google entry URL and an email, poll `result()`
/// until Success or Failed, then read the ltoken.
///
/// `startUrl` is the live Growtopia "Google" entry URL the server supplies --
/// it is not built here, for the same reason the pane's is not: a callback
/// reached from a hand-built authorize URL yields no matching `state`.
class BrowserSignIn : public SignInBackend {
public:
    BrowserSignIn();
    ~BrowserSignIn();

    BrowserSignIn(const BrowserSignIn&) = delete;
    BrowserSignIn& operator=(const BrowserSignIn&) = delete;

    /// Starts Chromium with `--remote-debugging-port` on loopback and loads
    /// `startUrl`. Returns false when a sign-in is already running or no
    /// browser executable could be found; `result().detail` names which.
    bool start(std::string startUrl, std::string email, std::string newAccountName = {});

    [[nodiscard]] GoogleSignInResult result() const;

    /// Kills the browser and stops the worker. Idempotent.
    void cancel();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace zephyr::ui
