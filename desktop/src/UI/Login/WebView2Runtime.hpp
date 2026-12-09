#pragma once

// WebView2 Runtime presence, and getting it there when it is absent.
//
// The executable ships a *static* WebView2 loader, so no part of the SDK has to
// travel beside it -- but the Runtime is a separate product install. It is part
// of Windows 11 and is nearly always present on Windows 10, and it is *not* part
// of a clean Windows Server 2016/2019, which is exactly the machine a user rents
// as a VPS. Without it the Google sign-in pane cannot be created at all, and
// before this existed the only thing a user saw was "the WebView2 runtime is not
// available on this machine" with no way forward.
//
// Detection is `GetAvailableCoreWebView2BrowserVersionString` rather than the
// registry key Microsoft documents as approach 1. Both are documented as
// equivalent, and this one wins on three counts: it is a single call, it covers
// preview channels, and it cannot disagree with what
// `CreateCoreWebView2EnvironmentWithOptions` will decide a moment later -- which
// is the only thing the answer is actually used for. The registry key remains a
// legitimate alternative; it is not used here because a second source of truth
// for one boolean is a second thing that can drift.

#include <string>

namespace zephyr::ui {

/// The installed WebView2 Runtime version, or empty when there is none.
[[nodiscard]] std::string webView2RuntimeVersion();

/// True when a Runtime is present.
[[nodiscard]] bool webView2RuntimePresent();

struct WebView2BootstrapResult {
    bool available = false;
    /// Empty on success. On failure this is written to be shown to the user, not
    /// only logged: it names the component, says what was tried, and carries the
    /// manual install link, because the remaining case is a VPS that cannot
    /// reach Microsoft's CDN and no amount of retrying will change that.
    std::string detail;
};

/// If no Runtime is present, download Microsoft's Evergreen Bootstrapper (about
/// 1.8 MB) and run it `/silent /install`, then re-check.
///
/// Blocking: a download plus an install, up to a few minutes. Call it from the
/// worker that owns the sign-in pane, never from the UI thread. It is a no-op
/// when a Runtime is already present, so it is safe to call unconditionally.
///
/// Whether the install lands per-machine or per-user is the installer's decision
/// and follows the caller's token: elevated means per-machine, otherwise
/// per-user. Release runs elevated (PRD v0.2 3) and Debug does not, so a Debug
/// run on a locked-down machine can legitimately report a refusal here.
[[nodiscard]] WebView2BootstrapResult ensureWebView2Runtime();

} // namespace zephyr::ui
