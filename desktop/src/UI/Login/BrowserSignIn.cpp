#include "UI/Login/BrowserSignIn.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include <windows.h>

#include "Core/Json.hpp"

namespace zephyr::ui {

using namespace zephyr::core;

namespace {

constexpr const char* kSubsystem = "ui.browser-signin";
constexpr DWORD kHostWaitMs = 300 * 1000; // mirrors BrowserHost's own timeout

std::wstring widenHostPath(const std::string& s) {
    if (s.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), size);
    return out;
}

/// Locates BrowserHost.exe. ZEPHYR_BROWSER_HOST_PATH overrides exclusively.
/// Otherwise searches beside Zephyr.exe, then a shallow scan (2 levels deep)
/// under the exe dir so a copy placed in a subfolder is still discovered once.
/// The found path is cached; if the cached file moves or disappears, the next
/// call re-scans. Returns an empty path when not found (caller shows the error).
std::filesystem::path findBrowserHostOnce() {
    if (const char* env = std::getenv("ZEPHYR_BROWSER_HOST_PATH")) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(env, ec)) return env;
        return {};
    }

    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    const std::filesystem::path exeDir = std::filesystem::path(buf).parent_path();

    // 1. Beside Zephyr.exe.
    const std::filesystem::path beside = exeDir / "BrowserHost.exe";
    std::error_code ec;
    if (std::filesystem::is_regular_file(beside, ec)) return beside;

    // 2. Shallow scan under the exe dir (skip permission-denied subtrees).
    std::filesystem::recursive_directory_iterator it(exeDir,
        std::filesystem::directory_options::skip_permission_denied, ec);
    if (!ec) {
        std::error_code ignore;
        for (; it != std::filesystem::recursive_directory_iterator(); it.increment(ignore)) {
            if (it.depth() > 2) {
                it.pop();
                continue;
            }
            std::error_code fileEc;
            if (it->is_regular_file(fileEc) && it->path().filename() == "BrowserHost.exe") {
                return it->path();
            }
        }
    }
    return {};
}

std::filesystem::path findBrowserHost() {
    static const std::filesystem::path cached = findBrowserHostOnce();
    std::error_code ec;
    if (!cached.empty() && std::filesystem::is_regular_file(cached, ec)) return cached;
    // Cached path moved or missing (or never found): re-scan.
    return findBrowserHostOnce();
}

// Reads every remaining byte from the captured stdout pipe until EOF. Only
// called after the child process has exited, so the pipe's write end is closed
// and ReadFile returns promptly.
std::string drainStdout(HANDLE outRead) {
    std::string out;
    std::vector<uint8_t> buf(4096);
    for (;;) {
        DWORD read = 0;
        if (!::ReadFile(outRead, buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr) ||
            read == 0) {
            break;
        }
        out.append(reinterpret_cast<const char*>(buf.data()), read);
    }
    return out;
}

} // namespace

struct BrowserSignIn::Impl {
    std::atomic<bool> running{false};
    std::atomic<bool> cancelRequested{false};

    mutable std::mutex resultMutex;
    GoogleSignInResult result;

    std::string startUrl;
    std::string email;
    std::string newAccountName;

    void setResult(GoogleSignInState state, std::string ltoken, std::string detail) {
        std::lock_guard lock(resultMutex);
        result.state = state;
        result.ltoken = std::move(ltoken);
        result.detail = std::move(detail);
    }

    // Runs BrowserHost.exe synchronously: spawns it, waits for exit, captures
    // stdout, parses the JSON result, stores it. Blocking by design -- the
    // host process exits on its own when the ltoken is captured or the run
    // fails/times out.
    void runImpl() {
        running.store(true);
        setResult(GoogleSignInState::Running, {}, {});

        std::filesystem::path host = findBrowserHost();
        if (host.empty()) {
            setResult(GoogleSignInState::Failed, {},
                      "BrowserHost.exe was not found. Place it beside Zephyr.exe or set ZEPHYR_BROWSER_HOST_PATH.");
            running.store(false);
            return;
        }

        std::string args = "--url \"" + startUrl + "\" --email \"" + email + "\"";
        if (!newAccountName.empty()) args += " --name \"" + newAccountName + "\"";

        SECURITY_ATTRIBUTES sa = {};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE oR = nullptr, oW = nullptr;
        if (!::CreatePipe(&oR, &oW, &sa, 0)) {
            const DWORD code = GetLastError();
            setResult(GoogleSignInState::Failed, {},
                      "could not create stdout pipe (error " + std::to_string(code) + ")");
            running.store(false);
            return;
        }

        STARTUPINFOW su = {};
        su.cb = sizeof(su);
        su.dwFlags = STARTF_USESTDHANDLES;
        su.hStdOutput = oW;
        su.hStdError = oW; // merge stderr into the captured pipe
        su.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);

        std::wstring exec = host.wstring();
        std::wstring wargs = widenHostPath(args);
        std::vector<wchar_t> cmd(wargs.begin(), wargs.end());
        cmd.push_back(L'\0');

        PROCESS_INFORMATION pi = {};
        const BOOL ok = ::CreateProcessW(exec.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                         CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &su, &pi);
        ::CloseHandle(oW); // parent's copy; child already inherited its own
        if (!ok) {
            ::CloseHandle(oR);
            const DWORD code = GetLastError();
            setResult(GoogleSignInState::Failed, {},
                      "BrowserHost could not be started (error " + std::to_string(code) + ")");
            running.store(false);
            return;
        }
        ::CloseHandle(pi.hThread);

        const DWORD wait = ::WaitForSingleObject(pi.hProcess, kHostWaitMs);
        std::string captured;
        if (wait == WAIT_OBJECT_0) {
            captured = drainStdout(oR);
        } else {
            ::TerminateProcess(pi.hProcess, 1);
            captured = drainStdout(oR);
        }
        ::CloseHandle(pi.hProcess);
        ::CloseHandle(oR);

        Result<JsonValue> parsed = JsonValue::parse(captured);
        if (!parsed.hasValue()) {
            setResult(GoogleSignInState::Failed, {}, "BrowserHost produced no usable output");
            running.store(false);
            return;
        }
        const JsonValue& root = parsed.value();
        std::string state = root.getString("state");
        if (state == "Success") {
            const std::lock_guard lock(resultMutex);
            result.state = GoogleSignInState::Success;
            result.ltoken = root.getString("ltoken");
            result.accountName = root.getString("accountName");
        } else {
            setResult(GoogleSignInState::Failed, {}, root.getString("detail"));
        }
        running.store(false);
    }
};

BrowserSignIn::BrowserSignIn() : impl_(std::make_unique<Impl>()) {}

BrowserSignIn::~BrowserSignIn() { cancel(); }

bool BrowserSignIn::start(std::string startUrl, std::string email, std::string newAccountName) {
    if (impl_->running.load()) return false;
    if (startUrl.empty()) {
        impl_->setResult(GoogleSignInState::Failed, {},
                         "no sign-in URL was available from the dashboard");
        return false;
    }
    impl_->cancelRequested.store(false);
    impl_->startUrl = std::move(startUrl);
    impl_->email = std::move(email);
    impl_->newAccountName = std::move(newAccountName);
    {
        std::lock_guard lock(impl_->resultMutex);
        impl_->result = {};
    }
    impl_->runImpl();
    return true;
}

GoogleSignInResult BrowserSignIn::result() const {
    if (impl_ == nullptr) return {};
    std::lock_guard lock(impl_->resultMutex);
    return impl_->result;
}

void BrowserSignIn::cancel() {
    if (impl_ == nullptr) return;
    impl_->cancelRequested.store(true);
    // Synchronous host: nothing in flight to kill unless runImpl is mid-flight
    // on another thread, which this build does not do.
}

} // namespace zephyr::ui
