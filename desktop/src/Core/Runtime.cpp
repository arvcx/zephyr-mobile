#include "Core/Runtime.hpp"

#include <algorithm>
#include <thread>

#include "Network/NetworkUtils.hpp"

namespace zephyr::core {

namespace {

PlatformInfo detectPlatform() {
    PlatformInfo info;
    info.hardwareThreads = std::thread::hardware_concurrency();
    info.hostName = net::hostName();
    info.localAddress = net::localAddress();

    info.os = "Windows";

#if defined(__x86_64__) || defined(_M_X64)
    info.architecture = "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    info.architecture = "arm64";
#else
    info.architecture = "unknown";
#endif

#if defined(__clang__)
    info.compiler = "clang " __VERSION__;
#elif defined(__GNUC__)
    info.compiler = "gcc " __VERSION__;
#elif defined(_MSC_VER)
    info.compiler = "msvc";
#else
    info.compiler = "unknown";
#endif
    return info;
}

} // namespace

Runtime::Runtime() : platform_(detectPlatform()) {}

void Runtime::start() {
    startedAt_ = std::chrono::steady_clock::now();
    frames_.store(0);
    running_.store(true);
    exitRequested_.store(false);
}

void Runtime::stop() { running_.store(false); }

uint64_t Runtime::uptimeMs() const {
    if (!running_.load()) {
        return 0;
    }
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - startedAt_)
                                     .count());
}

uint64_t Runtime::uptimeSeconds() const { return uptimeMs() / 1000; }






} // namespace zephyr::core
