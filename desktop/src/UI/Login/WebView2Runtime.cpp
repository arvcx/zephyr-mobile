#include "UI/Login/WebView2Runtime.hpp"

// Same guard as the sign-in pane itself: without the SDK there is no runtime to
// look for, and the stub below keeps the caller compilable and honest.
#if defined(_WIN32) && defined(ZEPHYR_HAVE_WEBVIEW2)

#include <windows.h>
// windows.h is included with WIN32_LEAN_AND_MEAN (Directory.Build.props), which
// leaves out the COM declarations WebView2.h is built on. GoogleSignIn.cpp pulls
// the same header for the same reason.
#include <objbase.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "Core/Logger.hpp"
#include "Network/HttpClient.hpp"
#include "WebView2.h"

namespace zephyr::ui {

namespace {

constexpr const char* kSubsystem = "ui.webview2";

/// Microsoft's Evergreen Bootstrapper. Verified live on 2026-10-21: it answers
/// 302 to
/// `https://msedge.sf.dl.delivery.mp.microsoft.com/filestreamingservice/files/.../MicrosoftEdgeWebview2Setup.exe`,
/// 1 876 736 bytes, i.e. the "approximately 2 MB" the distribution doc
/// describes. The link is pinned here because Microsoft only exposes it behind a
/// "Get the Link" button on that page, so it cannot be derived from anything.
constexpr const char* kBootstrapperUrl = "https://go.microsoft.com/fwlink/p/?LinkId=2124703";

/// The bootstrapper downloads the Runtime itself, so this has to cover a
/// download plus an install rather than an install alone.
constexpr DWORD kInstallerTimeoutMs = 5u * 60u * 1000u;

/// Where a user is sent when the automatic install cannot run. The consumer page
/// is the one that needs no sign-in, so it is the one to quote to a buyer.
constexpr const char* kManualInstallUrl = "https://developer.microsoft.com/microsoft-edge/webview2/";

std::string narrow(const wchar_t* text) {
    if (text == nullptr || text[0] == L'\0') {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(size) - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    return out;
}

std::string unavailableReason(const std::string& because) {
    return "WebView2 Runtime is required for Google sign-in but is not installed, and installing "
           "it automatically failed (" +
           because + "). Install it from " + kManualInstallUrl + " and try again.";
}

/// Writes the downloaded bootstrapper and runs it. Returns the failure reason,
/// or an empty string when the installer exited having produced a Runtime.
std::string runBootstrapper(const std::string& bytes) {
    std::error_code error;
    const std::filesystem::path installer =
        std::filesystem::temp_directory_path(error) / "MicrosoftEdgeWebview2Setup.exe";
    if (error) {
        return "the temp folder could not be found: " + error.message();
    }
    {
        std::ofstream file(installer, std::ios::binary | std::ios::trunc);
        if (!file) {
            return "the installer could not be written to " + installer.string();
        }
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!file) {
            return "the installer was only partly written to " + installer.string();
        }
    }

    // CreateProcessW may modify its command line buffer, so it is given a
    // writable copy. The executable is also named explicitly rather than left to
    // be parsed out of the command line: the path is under %TEMP% and a user name
    // with a space in it is otherwise the installer's first argument.
    const std::wstring executable = installer.wstring();
    std::wstring text = L"\"" + executable + L"\" /silent /install";
    std::vector<wchar_t> commandLine(text.begin(), text.end());
    commandLine.push_back(L'\0');

    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    const BOOL started =
        CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    if (started == FALSE) {
        const DWORD code = GetLastError();
        std::filesystem::remove(installer, error);
        return "the installer could not be started (error " + std::to_string(code) + ")";
    }

    CloseHandle(process.hThread);
    const DWORD waited = WaitForSingleObject(process.hProcess, kInstallerTimeoutMs);
    DWORD exitCode = 0;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hProcess);
    // Best effort: a timed-out installer still holds the file open, and a
    // leftover in %TEMP% is a far smaller problem than failing an install that
    // actually worked over a delete.
    std::filesystem::remove(installer, error);

    // The Runtime is the source of truth, not the exit code: the bootstrapper's
    // codes are not documented as stable, while the presence of a version is
    // exactly what the environment creation will look for.
    if (!webView2RuntimeVersion().empty()) {
        return {};
    }
    if (waited == WAIT_TIMEOUT) {
        return "the installer did not finish within 5 minutes";
    }
    // An unelevated run installs per-user; an elevated one per-machine. A
    // refusal here is the usual reason a locked-down machine produces nothing.
    return "the installer exited with code " + std::to_string(exitCode) +
           " and no Runtime appeared (a per-machine install needs an elevated process)";
}

} // namespace

std::string webView2RuntimeVersion() {
    LPWSTR version = nullptr;
    const HRESULT result = GetAvailableCoreWebView2BrowserVersionString(nullptr, &version);
    if (FAILED(result) || version == nullptr) {
        return {};
    }
    const std::string text = narrow(version);
    CoTaskMemFree(version);
    return text;
}

bool webView2RuntimePresent() { return !webView2RuntimeVersion().empty(); }

WebView2BootstrapResult ensureWebView2Runtime() {
    if (webView2RuntimePresent()) {
        return WebView2BootstrapResult{true, {}};
    }

    LUM_INFO(kSubsystem, "no WebView2 Runtime found; fetching the Evergreen Bootstrapper");
    net::HttpClient client;
    net::HttpRequest request;
    request.url = kBootstrapperUrl;
    request.method = net::HttpRequest::Method::Get;
    // A file, not an API call, so the 15 s default is wrong for it.
    request.timeoutMs = 60000;
    // Deliberately direct, with no SOCKS5: this is a Microsoft download, and a
    // proxy configured for game traffic is the wrong route for it. A VPS that
    // cannot reach Microsoft's CDN is reported, not routed around.
    const core::Result<net::HttpResponse> response = client.perform(request);
    if (response.hasError()) {
        LUM_WARN(kSubsystem, "bootstrapper download failed: %s",
                 response.error().toString().c_str());
        return WebView2BootstrapResult{false, unavailableReason("download failed: " +
                                                                   response.error().toString())};
    }
    if (!response.value().ok()) {
        return WebView2BootstrapResult{
            false, unavailableReason("the download answered HTTP " +
                                     std::to_string(response.value().statusCode))};
    }
    if (response.value().body.empty()) {
        return WebView2BootstrapResult{false, unavailableReason("the download was empty")};
    }

    const std::string failure = runBootstrapper(response.value().body);
    if (failure.empty()) {
        LUM_INFO(kSubsystem, "WebView2 Runtime %s is available",
                 webView2RuntimeVersion().c_str());
        return WebView2BootstrapResult{true, {}};
    }
    LUM_WARN(kSubsystem, "bootstrapper failed: %s", failure.c_str());
    return WebView2BootstrapResult{false, unavailableReason(failure)};
}

} // namespace zephyr::ui

#else // no WebView2 support in this build

namespace zephyr::ui {

std::string webView2RuntimeVersion() { return {}; }

bool webView2RuntimePresent() { return false; }

WebView2BootstrapResult ensureWebView2Runtime() {
    return WebView2BootstrapResult{
        false, "this build has no WebView2 support, so Google sign-in is unavailable"};
}

} // namespace zephyr::ui

#endif
