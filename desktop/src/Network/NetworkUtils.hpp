#pragma once

// Platform independent networking helpers.
//
// Every platform specific syscall lives in this header's implementation; the
// rest of the engine only sees addresses, resolved endpoints and errors.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.hpp"

namespace zephyr::net {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

/// Native socket handle type (SOCKET on Windows, int elsewhere).
using NativeSocket = uintptr_t;
inline constexpr NativeSocket kInvalidSocket = static_cast<NativeSocket>(~0ULL);

struct Endpoint {
    std::string host;
    uint16_t port = 0;

    [[nodiscard]] std::string toString() const { return host + ":" + std::to_string(port); }
    [[nodiscard]] bool valid() const { return !host.empty() && port != 0; }
    [[nodiscard]] bool operator==(const Endpoint& other) const {
        return host == other.host && port == other.port;
    }
};

struct ResolvedAddress {
    std::string address;   ///< numeric address
    uint16_t port = 0;
    std::string family;    ///< "ipv4" / "ipv6"
};

/// One time process wide initialisation of Winsock / SIGPIPE handling.
Status initializeNetworking();
void shutdownNetworking();

/// Parses "host:port", "1.2.3.4:80" or "[::1]:80". A missing port yields 0.
Result<Endpoint> parseEndpoint(std::string_view text, uint16_t defaultPort = 0);

Result<std::vector<ResolvedAddress>> resolve(std::string_view host, uint16_t port,
                                            bool ignoreHostsFile = false);

/// Starts a non blocking resolve. Poll completion with resolvePoll().
struct ResolveOperation;
Result<ResolveOperation*> resolveAsync(std::string_view host, uint16_t port);
void resolveCancel(ResolveOperation* operation);
Result<std::vector<ResolvedAddress>> resolvePoll(ResolveOperation* operation);
bool resolveFinished(const ResolveOperation* operation);

/// Numeric address of the local host, used for display and host redirection.
std::string localAddress();
std::string hostName();

/// Picks a free ephemeral port by binding to port 0.
Result<uint16_t> findFreePort(std::string_view bindAddress = "127.0.0.1");

[[nodiscard]] std::string toString(NativeSocket socket);
/// Error describing the last socket failure of the calling thread.
[[nodiscard]] Error lastSocketError();

/// Splits a comma or space separated list, trimming each entry.
std::vector<std::string> splitList(std::string_view text);

} // namespace zephyr::net
