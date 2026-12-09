#include "Network/Socks5.hpp"

#include <array>
#include <thread>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

#include "Network/TcpSocket.hpp"

namespace zephyr::net {

namespace {

Status writeAll(Socket& socket, std::span<const uint8_t> data, uint32_t timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    size_t written = 0;
    while (written < data.size()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return Error(ErrorCode::SOCKET_TIMEOUT, "timed out while sending the SOCKS5 greeting");
        }
        Result<size_t> sent = socket.sendBlocking(data.subspan(written), 200);
        if (sent.hasError()) {
            // A 200 ms stall is not a failure; it is a slice of the budget above.
            // Aborting on it rejected every proxy whose reply is slower than the
            // slice, which is every residential exit this client is meant to run
            // through.
            if (sent.error().code() == ErrorCode::SOCKET_TIMEOUT) {
                continue;
            }
            return sent.error();
        }
        if (sent.value() == 0) {
            return Error(ErrorCode::SOCKET_CLOSED, "SOCKS5 proxy closed the connection while writing");
        }
        written += sent.value();
    }
    return Status::ok();
}

Status readExact(Socket& socket, std::span<uint8_t> buffer, uint32_t timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    size_t read = 0;
    while (read < buffer.size()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return Error(ErrorCode::SOCKET_TIMEOUT, "timed out while reading from the SOCKS5 proxy");
        }
        // receiveBlocking, not receive. The non blocking receive returns 0 both
        // for "nothing yet" and for a closed peer, and the handshake has to tell
        // those apart: reading a 0 and treating it as a close made the whole
        // exchange race against the proxy and fail on its very first read.
        //
        // The per-call slice is clamped to the remaining budget so a caller that
        // asked for 3 s waits 3 s in total, not 3 s per read.
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const int slice = static_cast<int>(std::min<int64_t>(remaining, 200));
        Result<size_t> got = socket.receiveBlocking(buffer.subspan(read), slice);
        if (got.hasError()) {
            // A slice timeout means "silence so far", not "the proxy hung up".
            // The slice is 200 ms only so this loop can re-check its deadline;
            // treating the first quiet slice as a close made a handshake against
            // any exit slower than 200 ms fail every time, and a residential
            // proxy regularly takes 300-1500 ms to answer. Measured against the
            // user's own pool on 2026-10-27: their SOCKS5 client succeeded and
            // this one reported "closed the connection mid-handshake" on the
            // same exit, the same minute.
            if (got.error().code() == ErrorCode::SOCKET_TIMEOUT) {
                continue;
            }
            return Error(got.error().code(),
                         "SOCKS5 proxy closed the connection mid-handshake: " +
                             got.error().toString());
        }
        if (got.value() == 0) {
            // Only reachable as a real close: receiveBlocking distinguishes
            // "nothing yet" (SOCKET_TIMEOUT error) from an empty read.
            if (read == 0) {
                return Error(ErrorCode::SOCKET_CLOSED, "SOCKS5 proxy closed the connection");
            }
            return Error(ErrorCode::SOCKS5_FAILED, "SOCKS5 proxy sent a short reply");
        }
        read += got.value();
    }
    return Status::ok();
}

} // namespace

Status socks5Handshake(Socket& socket, const Endpoint& target, const Socks5Options& options) {
    if (options.username.size() > 255 || options.password.size() > 255)
        return Error(ErrorCode::INVALID_ARGUMENT, "SOCKS5 credentials exceed 255 bytes");
    // Greeting: version 5, then the methods we accept, in preference order.
    //
    // `none` is offered *alongside* userpass rather than replaced by it, which is
    // what every reference does (Mori `socks5.rs::negotiate_auth_method`,
    // nxrth `net/socks5_udp.cpp`, GTProxy `socks5_protocol.hpp`):
    //
    //     05 01 00      no credentials configured
    //     05 02 00 02   credentials configured: none OR userpass
    //
    // Offering only 0x02 is legal but wrong in practice. A proxy handed a
    // username that does not actually require auth answers 0x00 (or refuses
    // 0x02), and a client that only offered userpass cannot accept that answer —
    // the association never forms and the game session has no path. Accepting
    // `none` when the proxy picks it costs nothing: there was no credential to
    // leak to a proxy that does not want one.
    const bool needsAuth = !options.username.empty();
    const std::array<uint8_t, 4> greeting{
        0x05, static_cast<uint8_t>(needsAuth ? 0x02 : 0x01), 0x00,
        static_cast<uint8_t>(needsAuth ? 0x02 : 0x00)};
    const std::span<const uint8_t> greetingBytes(greeting.data(), needsAuth ? 4u : 3u);
    Status status = writeAll(socket, greetingBytes, options.timeoutMs);
    if (!status.isOk()) {
        return status;
    }

    std::array<uint8_t, 2> methodReply{};
    status = readExact(socket, std::span<uint8_t>(methodReply.data(), methodReply.size()), options.timeoutMs);
    if (!status.isOk()) {
        return status;
    }
    if (methodReply[0] != 0x05) {
        return Error(ErrorCode::SOCKS5_FAILED, "proxy is not SOCKS5");
    }
    if (methodReply[1] == 0xFF) {
        return Error(ErrorCode::SOCKS5_FAILED, "proxy rejected every authentication method");
    }
    if (methodReply[1] == 0x02) {
        if (!needsAuth) {
            return Error(ErrorCode::SOCKS5_FAILED, "proxy demands credentials but none are configured");
        }
        std::vector<uint8_t> auth;
        auth.push_back(0x01);
        auth.push_back(static_cast<uint8_t>(options.username.size()));
        auth.insert(auth.end(), options.username.begin(), options.username.end());
        auth.push_back(static_cast<uint8_t>(options.password.size()));
        auth.insert(auth.end(), options.password.begin(), options.password.end());
        status = writeAll(socket, auth, options.timeoutMs);
        if (!status.isOk()) {
            return status;
        }
        std::array<uint8_t, 2> authReply{};
        status = readExact(socket, std::span<uint8_t>(authReply.data(), 2), options.timeoutMs);
        if (!status.isOk()) {
            return status;
        }
        if (authReply[1] != 0x00) {
            return Error(ErrorCode::SOCKS5_FAILED, "SOCKS5 authentication was rejected");
        }
    } else if (methodReply[1] != 0x00) {
        return Error(ErrorCode::SOCKS5_FAILED,
                     "proxy selected an unsupported authentication method");
    }

    // Connect request.
    //
    // The destination is sent as a domain name (ATYP 0x03) whenever the target
    // is not already a literal IP, so the name is resolved by the proxy and not
    // here. That is what curl's `socks5h://` does, and it is the difference
    // between the proxy and this process both seeing the same name: resolving
    // locally sends a DNS query from the real IP, which leaks the very thing the
    // proxy was configured to hide.
    // A scratch buffer is required rather than passing nullptr: glibc's inet_pton
    // writes through the address unconditionally when the input parses, so a
    // null pointer is a segfault on exactly the case this is checking for
    // (a literal address).
    std::array<uint8_t, 16> scratch{};
    const bool literalIpv4 = ::inet_pton(AF_INET, target.host.c_str(), scratch.data()) == 1;
    const bool literalIpv6 = ::inet_pton(AF_INET6, target.host.c_str(), scratch.data()) == 1;

    // No local resolution at all for a name. Resolving here and shipping the
    // answer would work, and it is what the code did before, but it issues the
    // DNS query from this process: the proxy sees a bare IP while Ubisoft's
    // resolver logs a lookup from the real IP, which defeats the point of
    // routing through a proxy at all. curl's socks5h behaves the same way.

    if (target.host.size() > 255) {
        return Error(ErrorCode::SOCKS5_FAILED, "destination host name is too long for SOCKS5");
    }

    std::vector<uint8_t> requestBytes;
    requestBytes.reserve(2 + 1 + 1 + 16 + 2);
    requestBytes.push_back(0x05);
    requestBytes.push_back(0x01);
    requestBytes.push_back(0x00);
    if (literalIpv4) {
        // The address goes out as ATYP 0x01.
        //
        // inet_pton rather than slicing the string: the octets are not at fixed
        // three character offsets ("127.0.0.1" puts the last one at 9), so
        // substr(i*3, 3) parses to garbage. The SOCKS5 connect request is the one
        // place this codebase built the address by hand, and it was wrong.
        const std::string& dotted = target.host;
        std::array<uint8_t, 4> raw{};
        if (::inet_pton(AF_INET, dotted.c_str(), raw.data()) != 1) {
            return Error(ErrorCode::SOCKS5_FAILED,
                         "the target is not a dotted quad IPv4 address: " + dotted);
        }
        requestBytes.push_back(0x01);
        requestBytes.insert(requestBytes.end(), raw.begin(), raw.end());
    } else if (literalIpv6) {
        requestBytes.push_back(0x04);
        requestBytes.insert(requestBytes.end(), scratch.begin(), scratch.end());
    } else {
        requestBytes.push_back(0x03);
        requestBytes.push_back(static_cast<uint8_t>(target.host.size()));
        requestBytes.insert(requestBytes.end(), target.host.begin(), target.host.end());
    }
    requestBytes.push_back(static_cast<uint8_t>((target.port >> 8) & 0xFF));
    requestBytes.push_back(static_cast<uint8_t>(target.port & 0xFF));

    status = writeAll(socket, requestBytes, options.timeoutMs);
    if (!status.isOk()) {
        return status;
    }

    std::array<uint8_t, 4> replyHeader{};
    status = readExact(socket, std::span<uint8_t>(replyHeader.data(), 4), options.timeoutMs);
    if (!status.isOk()) {
        return status;
    }
    if (replyHeader[1] != 0x00) {
        static const char* kReasons[] = {"succeeded",   "general failure",  "not allowed",
                                         "network unreachable", "host unreachable",
                                         "connection refused", "TTL expired", "command not supported",
                                         "address type not supported"};
        const size_t index = replyHeader[1] < 9 ? replyHeader[1] : 0;
        const bool unreachable = index >= 3 && index <= 6;
        return Error(unreachable ? ErrorCode::PROXY_UNREACHABLE : ErrorCode::SOCKS5_FAILED,
                     std::string("SOCKS5 connect failed: ") + kReasons[index]);
    }

    // Consume the bound address so the socket is positioned at the payload.
    size_t addressLength = 0;
    switch (replyHeader[3]) {
    case 0x01: addressLength = 4; break;
    case 0x04: addressLength = 16; break;
    case 0x03: {
        std::array<uint8_t, 1> lengthByte{};
        status = readExact(socket, std::span<uint8_t>(lengthByte.data(), 1), options.timeoutMs);
        if (!status.isOk()) {
            return status;
        }
        addressLength = lengthByte[0];
        break;
    }
    default:
        return Error(ErrorCode::SOCKS5_FAILED, "SOCKS5 reply has an unknown address type");
    }
    std::vector<uint8_t> remainder(addressLength + 2);
    return readExact(socket, std::span<uint8_t>(remainder.data(), remainder.size()), options.timeoutMs);
}

Result<std::unique_ptr<Socket>> connectViaSocks5(const Endpoint& target, const Socks5Options& options,
                                                 const SocketOptions& socketOptions) {
    auto proxy = std::make_unique<TcpSocket>();
    Endpoint proxyEndpoint{options.host, options.port};
    Status status = proxy->connectBlocking(proxyEndpoint, socketOptions);
    if (!status.isOk()) {
        return status.error();
    }
    status = socks5Handshake(*proxy, target, options);
    if (!status.isOk()) {
        return status.error();
    }
    return std::unique_ptr<Socket>(proxy.release());
}

} // namespace zephyr::net
