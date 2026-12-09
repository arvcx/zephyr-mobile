#pragma once

// A Google/browser sign-in pane, hosted on WebView2.
//
// Why a browser at all: Growtopia offers a "Log in with Google" option on its
// web login page, and that flow cannot be reproduced with plain HTTP. Google's
// OAuth is guarded by JavaScript, device fingerprinting and captcha, and the
// reference tools (gl_server, Lucifer) do exactly this -- drive a real browser,
// let the human sign in, then lift Growtopia's ltoken out of the resulting
// session. There is no pure-HTTP shortcut; the honest implementation is a
// browser the user drives once.
//
// This pane is deliberately manual. The user signs in, including any 2FA, in the
// embedded browser. Zephyr then reads the Growtopia auth cookie from the
// browser's own cookie store and hands the ltoken to the connection layer. It
// does not store the Google password, does not attempt TOTP automation, and does
// not solve captchas -- all three are both fragile and actively fought by Google,
// and none of them is needed for a sign-in a human is willing to perform.
//
// Threading: the whole thing runs on its own std::thread with its own Win32
// message loop, because WebView2 pumps messages and the GLFW frame loop cannot be
// blocked by a modal browser. Results are published through a mutex-protected
// slot the UI polls, the same pattern the license dialog uses.

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

namespace zephyr::ui {

/// What a finished sign-in produced.
enum class GoogleSignInState {
    Idle,      ///< nothing has run
    Running,   ///< the pane is open; the user is signing in
    Success,   ///< a token was captured
    Failed,    ///< the pane closed without a token (cancelled or timed out)
};

struct GoogleSignInResult {
    GoogleSignInState state = GoogleSignInState::Idle;
    /// The ltoken, when state is Success. Empty otherwise.
    std::string ltoken;
    /// The Growtopia account name this run submitted to the "choose your name"
    /// form, when it submitted one. The account now *is* that name, so the bot
    /// created from this sign-in is named it too. Empty when the flow never
    /// reached that form (the account already had a GrowID) or when the submit
    /// script could not find the form and left it to the user.
    std::string accountName;
    /// A human-readable reason when state is Failed.
    std::string detail;
    /// True when the pane was closed without a token: the user cancelled, or the
    /// app shut the pane down. The caller reports this as a cancellation rather
    /// than a failure — the pane is manual, so closing it is a normal action.
    bool cancelled = false;
};

/// Runs one browser sign-in. Create it, call start(), poll result() from the UI
/// thread until state is Success or Failed, then read the token.
///
/// Only one may run at a time: a second start() while one is running is refused.
/// The object owns the worker thread and joins it in its destructor, so it must
/// outlive the sign-in; hold it in the panel that started it.
class SignInBackend {
public:
    virtual ~SignInBackend() = default;

    /// Opens the browser and begins the flow, on a worker thread. See
    /// GoogleSignIn::start for the argument contract. Returns false when a
    /// sign-in is already running or the browser could not be started;
    /// result().detail explains which.
    virtual bool start(std::string startUrl, std::string email, std::string newAccountName = {}) = 0;

    /// The current result. Safe to call every frame from the UI thread.
    [[nodiscard]] virtual GoogleSignInResult result() const = 0;

    /// Asks the worker to close the browser and stop. Idempotent.
    virtual void cancel() = 0;
};

class GoogleSignIn : public SignInBackend {
public:
    GoogleSignIn();
    ~GoogleSignIn();

    GoogleSignIn(const GoogleSignIn&) = delete;
    GoogleSignIn& operator=(const GoogleSignIn&) = delete;

    /// Opens the pane and begins the flow, on a worker thread.
    ///
    /// `startUrl` is the Growtopia "Google" entry URL, scraped from the live
    /// dashboard by the caller (the same `optionChose('Google')` link the real
    /// client uses). It is passed in rather than built here because it is a live
    /// value the server supplies, and hardcoding it would be guessing.
    ///
    /// **Starting from that URL is load-bearing, not a convenience.** The Google
    /// callback Growtopia runs its OAuth through
    /// (`login.growtopiagame.com/google/callback?code=...`) carries a `state`
    /// parameter that the server validates against a session *it* issued
    /// (`growtopia_game_session` / `XSRF-TOKEN`). A callback reached from a
    /// hand-built authorize URL therefore looks fine — Google redirects, the
    /// page renders — and then the server refuses at the last step with
    /// `{"status":"failed","message":"Please try login again."}` or
    /// `"Token is invalid."`. Reaching the pane through the dashboard is what
    /// makes the server mint a `state` that matches. Measured by lucifer-linux
    /// (`lucifer/google.py`, 2026-09-30), which had to correct its own earlier
    /// claim that the value was unchecked.
    ///
    /// Consequence for anyone debugging a pane that never yields a token: test
    /// whether `startUrl` came from the live dashboard before suspecting the
    /// token probe.
    ///
    /// `email` is typed into Google's own form, one character at a time with a
    /// randomised pause (a longer one after '@' and '.'). It is never submitted
    /// for the user: Next is their press, so a typo is visible before the page
    /// moves on. The password is always the user's — the pane never receives it.
    /// An empty `email` leaves the whole form to the user.
    ///
    /// Returns false when a sign-in is already running or the browser could not
    /// be started; `result().detail` explains which.
    ///
    /// `newAccountName`, when non-empty, is submitted to Growtopia's
    /// "Choose your name" form. A Google account with no Growtopia account does
    /// not land on the JSON token reply: it lands on that form first, and the
    /// token only comes out of the POST the form makes. Leaving it empty leaves
    /// the form to the user, which is what the pane did before this existed.
    /// `result().accountName` reports the name once it has actually been
    /// submitted.
    bool start(std::string startUrl, std::string email, std::string newAccountName = {});

    /// The current result. Safe to call every frame from the UI thread.
    [[nodiscard]] GoogleSignInResult result() const;

    /// Asks the worker to close the pane and stop. Idempotent.
    void cancel();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace zephyr::ui
