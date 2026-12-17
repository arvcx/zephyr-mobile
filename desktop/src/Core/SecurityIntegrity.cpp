#include "Core/SecurityIntegrity.hpp"

#include <atomic>
#include <mutex>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace zephyr::core {

namespace {

std::atomic<bool> g_tampered{false};
std::atomic<bool> g_relaxed{false};
std::mutex g_reasonMutex;
std::string g_reason;

/// The module's on-disk image hash, taken at first evaluate(). Compared against
/// a re-read so a runtime rewrite of the mapped image is noticed.
std::vector<uint8_t> g_baseline;
bool g_hasBaseline = false;

void recordReason(const char* reason) {
    g_tampered.store(true, std::memory_order_relaxed);
    const std::lock_guard lock(g_reasonMutex);
    if (g_reason.empty()) {
        g_reason = reason;
    }
}

#if defined(_WIN32)
/// A 64-bit FNV-1a over the on-disk module bytes. Not cryptographic: the point
/// is to notice a cheap runtime patch, not to resist a determined attacker who
/// can already rebuild the binary.
[[clang::annotate("obf: mba(prob=60)")]]
uint64_t fnv1a(const std::vector<uint8_t>& data) {
    uint64_t hash = 1469598103934665603ULL;
    for (const uint8_t byte : data) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    return hash;
}

bool readOwnModule(std::vector<uint8_t>& out) {
    HMODULE self = ::GetModuleHandleW(nullptr);
    if (self == nullptr) {
        return false;
    }
    wchar_t path[MAX_PATH] = {};
    if (::GetModuleFileNameW(self, path, MAX_PATH) == 0) {
        return false;
    }
    HANDLE file = ::CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    LARGE_INTEGER size{};
    if (::GetFileSizeEx(file, &size) != 0 && size.QuadPart > 0 &&
        size.QuadPart < (256LL << 20)) {
        out.resize(static_cast<size_t>(size.QuadPart));
        DWORD read = 0;
        const BOOL ok = ::ReadFile(file, out.data(), static_cast<DWORD>(out.size()), &read, nullptr);
        if (ok == 0 || read != out.size()) {
            out.clear();
        }
    }
    ::CloseHandle(file);
    return !out.empty();
}

void checkDebugger() {
    // A developer runs under a debugger on purpose; only a Release (NDEBUG)
    // build treats an attached debugger as hostile, because that is the build a
    // cracker attaches one to.
#if defined(NDEBUG)
    if (::IsDebuggerPresent() != 0) {
        recordReason("debugger");
        return;
    }
    BOOL remote = FALSE;
    if (::CheckRemoteDebuggerPresent(::GetCurrentProcess(), &remote) != 0 && remote != 0) {
        recordReason("debugger");
    }
#endif
}

void checkModuleIntegrity() {
    std::vector<uint8_t> current;
    if (!readOwnModule(current)) {
        return; // cannot read the image; do not fail closed on an IO error
    }
    if (!g_hasBaseline) {
        g_baseline = current;
        g_hasBaseline = true;
        return;
    }
    if (fnv1a(current) != fnv1a(g_baseline)) {
        recordReason("module-changed");
    }
}
#endif

} // namespace

void SecurityIntegrity::setDevelopmentRelaxed(bool relaxed) {
    g_relaxed.store(relaxed, std::memory_order_relaxed);
}

[[clang::annotate("obf: mba(prob=60), bcf(prob=25), adec(prob=50,strength=2)")]]
void SecurityIntegrity::evaluate() {
#if defined(_WIN32)
    if (g_relaxed.load(std::memory_order_relaxed)) {
        return;
    }
    checkDebugger();
    checkModuleIntegrity();
#endif
}

void SecurityIntegrity::recheck() {
#if defined(_WIN32)
    if (g_relaxed.load(std::memory_order_relaxed)) {
        return;
    }
    // Once tampered, stay tampered: a later clean read must not clear the flag,
    // or an attacker could attach, be seen, detach, and be clean again.
    if (g_tampered.load(std::memory_order_relaxed)) {
        return;
    }
    checkDebugger();
    checkModuleIntegrity();
#endif
}

bool SecurityIntegrity::tampered() noexcept { return g_tampered.load(std::memory_order_relaxed); }

const std::string& SecurityIntegrity::reason() { return g_reason; }

} // namespace zephyr::core
