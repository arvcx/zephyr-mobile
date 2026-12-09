// Zephyr — native all-in-one Growtopia automation and network tooling suite.
//
// This file is the process entry point. It boots the application, drives the GUI
// frame loop and shuts everything down in reverse order.
//
// There is deliberately no command line. PRD v0.2 §3 requires the app to always
// run elevated, which rules out a headless mode that a CI job could drive without
// a UAC prompt, and the owner removed the remaining automation flags rather than
// keep an exemption (ADM-4). Any argument is therefore a mistake and exits
// non-zero rather than being silently ignored: a typo that changed nothing is how
// a job ends up running with the wrong configuration.
//
// ZEPHYR_HOME is still honoured for the storage root, because it is an
// environment variable rather than a flag and is how a test run is pointed at a
// copy instead of the real profile.

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "Commands/CommandRegistry.hpp"
#include "Core/Application.hpp"
#include "Core/Error.hpp"
#include "Core/Logger.hpp"
#include "Core/Version.hpp"
#include "UI/UIManager.hpp"

namespace {

void printUsage() {
    std::printf("Usage: Zephyr\n");
    std::printf("\n");
    std::printf("Zephyr takes no arguments. It requires administrator rights and\n");
    std::printf("always opens its own window.\n");
    std::printf("\n");
    std::printf("To store data somewhere other than %%LOCALAPPDATA%%\\Zephyr, set the\n");
    std::printf("ZEPHYR_HOME environment variable before launching.\n");
}

#if defined(_WIN32)
// One Zephyr per user session; a Debug build allows two.
//
// A second instance would share the same storage root and the same bots.json with
// the first, and the two would interleave their writes. The guard is a *named
// mutex* rather than a lock file on purpose: the
// OS releases a mutex when the process dies, so a crash or a Stop-Process cannot
// leave the app permanently refusing to start, which a stale lock file would.
//
// Names are Local\-scoped, not Global\: two users logged into one machine each
// get to run their own instance. Slot 0 is the only one Release ever tries; slot
// 1 exists only under #ifndef NDEBUG so a developer can launch a second copy
// beside a running one.
//
// Call this before the elevation check: a second launch should say "already
// running" rather than spend a UAC prompt on a launch that will be refused, and
// it makes the Release path observable from a normal non-elevated shell (the
// elevation gate would otherwise exit first).
bool acquireInstanceMutex() {
    const wchar_t* const slots[] = {L"Local\\Zephyr.Instance.0",
                                    L"Local\\Zephyr.Instance.1"};
#ifdef NDEBUG
    constexpr int kSlots = 1;
#else
    constexpr int kSlots = 2;
#endif
    for (int i = 0; i < kSlots; ++i) {
        ::SetLastError(ERROR_SUCCESS);
        // The handle is deliberately never closed. It has to outlive this call so
        // the process keeps owning the slot, and the OS releases the mutex when
        // the process exits however it exits, so nothing here needs to clean up.
        const HANDLE handle = ::CreateMutexW(nullptr, TRUE, slots[i]);
        if (handle == nullptr) {
            // Some locked-down environment refuses the mutex. Let the app run: a
            // guard that bricks the app is worse than the thing it guards.
            return true;
        }
        if (::GetLastError() != ERROR_ALREADY_EXISTS) {
            return true;
        }
        ::CloseHandle(handle); // this slot is another instance's
    }
    return false;
}
#endif

#if defined(_WIN32) && defined(ZEPHYR_REQUIRE_ELEVATION)
// True when the process token carries administrator rights (ADM-2).
//
// Checked at startup rather than trusted from the manifest: the manifest is what
// makes Windows *ask*, and a user can decline it or launch through a path that
// does not elevate. Carrying on silently with limited rights is the failure this
// guards — a bot that cannot read its own storage would look like a licence bug.
bool isProcessElevated() {
    HANDLE token = nullptr;
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) == 0) {
        return false;
    }
    TOKEN_ELEVATION elevation = {};
    DWORD returned = 0;
    const BOOL ok = ::GetTokenInformation(token, TokenElevation, &elevation,
                                          sizeof(elevation), &returned);
    ::CloseHandle(token);
    return ok != 0 && elevation.TokenIsElevated != 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
    static_cast<void>(argv);

    if (argc > 1) {
        for (int i = 1; i < argc; ++i) {
            std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
        }
        printUsage();
        return 2;
    }

#if defined(_WIN32)
    // Before elevation, see acquireInstanceMutex(). Exit code 3 is distinct from
    // the elevation refusal (1) so a log or a script can tell the two apart.
    if (!acquireInstanceMutex()) {
        ::MessageBoxA(nullptr,
                      "Another Zephyr is already running for this user.\n\n"
                      "Close it before starting a new one.",
                      "Zephyr is already running",
                      MB_ICONERROR | MB_OK | MB_SETFOREGROUND);
        return 3;
    }
#endif

#if defined(_WIN32)
#    if defined(ZEPHYR_REQUIRE_ELEVATION)
    if (!isProcessElevated()) {
        // No console is attached — the exe is built with the Windows subsystem —
        // so a stderr line would be invisible to exactly the person who needs to
        // read it. A message box is the only channel that reaches them.
        //
        // The manifest already makes Windows ask; this is the second half of
        // ADM-2, for the cases the manifest does not cover: a user who declines
        // the prompt, or a launch path that does not elevate. Carrying on
        // silently with limited rights would read as a licence or storage fault
        // rather than as the missing privilege it actually is.
        ::MessageBoxA(nullptr,
                      "Zephyr must run as administrator.\n\n"
                      "Right-click the Zephyr shortcut and choose\n"
                      "\"Run as administrator\".",
                      "Zephyr requires administrator rights",
                      MB_ICONERROR | MB_OK | MB_SETFOREGROUND);
        return 1;
    }
#    endif
#endif

    zephyr::core::Application application;
    zephyr::core::StartupOptions startup;
    // Set explicitly rather than inherited from the struct defaults. These used to
    // come from --no-bots / --no-proxy / --no-scripts, and startBots defaults to
    // false, so leaving them alone would silently skip the whole saved-bot path —
    // including the "loaded and NOT started" message that tells the user why
    // nothing connected.
    // The local MITM/capture listeners are gone with ProxyManager: a bot's traffic
    // goes through its own SOCKS5 proxy, so nothing ever went through them.
    startup.startBots = true;
    startup.loadScripts = true;

    const zephyr::core::Status status = application.startup(startup);
    if (!status.isOk()) {
        std::fprintf(stderr, "startup failed: %s\n", status.error().toString().c_str());
        return 1;
    }

    zephyr::ui::UIManager ui;
    const zephyr::core::Status uiStatus = ui.initialize(application);
    if (!uiStatus.isOk()) {
        std::fprintf(stderr, "UI initialisation failed: %s\n", uiStatus.error().toString().c_str());
        static_cast<void>(application.shutdown());
        return 1;
    }
    const zephyr::core::Status commandStatus = ui.createCommandRegistry();
    if (!commandStatus.isOk()) {
        std::fprintf(stderr, "command registry failed: %s\n", commandStatus.error().toString().c_str());
        static_cast<void>(application.shutdown());
        return 1;
    }

    auto lastTick = std::chrono::steady_clock::now();
    while (application.running() && !ui.shouldClose()) {
        if (!ui.renderFrame()) {
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        application.tick(std::chrono::duration<double>(now - lastTick).count());
        lastTick = now;
    }

    ui.shutdown();
    const zephyr::core::ShutdownReport report = application.shutdown();
    if (!report.errors.empty()) {
        for (const std::string& error : report.errors) {
            std::fprintf(stderr, "shutdown: %s\n", error.c_str());
        }
    }
    return 0;
}
