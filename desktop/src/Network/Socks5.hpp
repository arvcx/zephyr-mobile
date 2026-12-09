#pragma once

// SOCKS5 client support.
//
// When the user configures an upstream SOCKS5 proxy, both the bot and the proxy
// subsystem route their outbound connections through it using this helper.

#include <memory>
#include <span>
#include <string>
#include <vector>

#include "Core/Error.hpp"
#include "Network/Socket.hpp"

namespace zephyr::net {

struct Socks5Options {
    std::string host = "127.0.0.1";
    uint16_t port = 1080;
    std::string username;
    std::string password;
    uint32_t timeoutMs = 10000;
};

/// Performs a blocking (bounded) SOCKS5 handshake on an already connected
/// socket, then asks the proxy to open a connection to `target`.
///
/// Call from a network thread; the UI never does.
Status socks5Handshake(Socket& socket, const Endpoint& target, const Socks5Options& options);

/// Creates a socket connected through the SOCKS5 proxy to `target`.
Result<std::unique_ptr<Socket>> connectViaSocks5(const Endpoint& target, const Socks5Options& options,
                                                 const SocketOptions& socketOptions = {});

} // namespace zephyr::net
