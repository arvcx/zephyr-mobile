#include "Network/Socks5UdpRelay.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>

#include "Core/Logger.hpp"
#include "Network/TcpSocket.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SOCKET = int;
using WSAPOLLFD = pollfd;
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
#define WSAGetLastError() errno
#define WSAEWOULDBLOCK EWOULDBLOCK
#endif

namespace zephyr::net {

namespace {

constexpr const char* kSubsystem = "net.socks5udp";

// RFC 1928 command and address types.
constexpr uint8_t kCmdUdpAssociate = 0x03;
constexpr uint8_t kAtypIpv4 = 0x01;
constexpr uint8_t kAtypDomain = 0x03;
constexpr uint8_t kAtypIpv6 = 0x04;

/// The largest a relayed datagram can be. 65535 is the theoretical UDP limit;
/// the extra headroom is for the SOCKS5 header, which is stripped before the
/// payload is handed on, so nothing is truncated either way.
constexpr size_t kMaxDatagram = 65536;

using NativeUdp = SOCKET;
constexpr NativeUdp kInvalidUdp = INVALID_SOCKET;
#if defined(_WIN32)
using socket_length_type = int;
using receive_length_type = int;
#else
using socket_length_type = socklen_t;
using receive_length_type = ssize_t;
#endif
constexpr short kPollIn = POLLIN;
constexpr short kPollErr = POLLERR;
constexpr short kPollNval = POLLNVAL;

Error socketError(std::string_view what) {
    return Error(ErrorCode::SOCKS5_FAILED, std::string(what) + ": " + lastSocketError().toString());
}

void closeUdp(NativeUdp& handle) noexcept {
    if (handle == kInvalidUdp) {
        return;
    }
#if defined(_WIN32)
    ::closesocket(handle);
#else
    ::close(handle);
#endif
    handle = kInvalidUdp;
}

/// Encodes a host and port as a SOCKS5 UDP request header. A name is sent as
/// ATYP 0x03 so the proxy resolves it; a literal goes out as-is.
Result<std::vector<uint8_t>> buildDatagramHeader(const Endpoint& destination) {
    std::array<uint8_t, 16> scratch{};
    std::vector<uint8_t> header;
    header.reserve(262);
    header.push_back(0x00); // RSV
    header.push_back(0x00);
    header.push_back(0x00); // FRAG, always zero: reassembly is the proxy's job

    if (::inet_pton(AF_INET, destination.host.c_str(), scratch.data()) == 1) {
        header.push_back(kAtypIpv4);
        header.insert(header.end(), scratch.begin(), scratch.begin() + 4);
    } else if (::inet_pton(AF_INET6, destination.host.c_str(), scratch.data()) == 1) {
        header.push_back(kAtypIpv6);
        header.insert(header.end(), scratch.begin(), scratch.begin() + 16);
    } else {
        if (destination.host.size() > 255) {
            return Error(ErrorCode::SOCKS5_FAILED,
                         "the destination host name is too long for a SOCKS5 UDP header");
        }
        // Sent unresolved on purpose: resolving here would issue the DNS query
        // from this process, which is the leak the proxy was configured to avoid.
        header.push_back(kAtypDomain);
        header.push_back(static_cast<uint8_t>(destination.host.size()));
        header.insert(header.end(), destination.host.begin(), destination.host.end());
    }
    header.push_back(static_cast<uint8_t>((destination.port >> 8) & 0xFF));
    header.push_back(static_cast<uint8_t>(destination.port & 0xFF));
    return header;
}

/// Strips the SOCKS5 UDP header off a datagram coming back from the relay.
/// Returns false for anything malformed or fragmented.
Result<std::vector<uint8_t>> stripDatagramHeader(const uint8_t* data, size_t length) {
    if (length < 5) {
        return Error(ErrorCode::SOCKS5_FAILED, "a relayed datagram is shorter than its header");
    }
    if (data[2] != 0x00) {
        // FRAG != 0 means a fragment. ENet handles its own fragmentation above
        // this layer, so a fragment here can only be reassembled by the proxy,
        // and handing ENet a partial datagram would corrupt the stream.
        return Error(ErrorCode::SOCKS5_FAILED, "the proxy sent a fragmented datagram");
    }
    size_t offset = 4;
    switch (data[3]) {
    case kAtypIpv4:
        offset += 4;
        break;
    case kAtypIpv6:
        offset += 16;
        break;
    case kAtypDomain:
        offset += 1 + data[4];
        break;
    default:
        return Error(ErrorCode::SOCKS5_FAILED, "a relayed datagram has an unknown address type");
    }
    offset += 2; // port
    if (offset > length) {
        return Error(ErrorCode::SOCKS5_FAILED, "a relayed datagram is truncated");
    }
    return std::vector<uint8_t>(data + offset, data + length);
}

} // namespace

const char* toString(ProxyCapability capability) noexcept {
    switch (capability) {
    case ProxyCapability::Unknown: return "unknown";
    case ProxyCapability::UdpCapable: return "UDP capable";
    case ProxyCapability::NoUdpAssociation: return "no UDP association";
    case ProxyCapability::UdpFiltered: return "UDP round-trip unconfirmed";
    case ProxyCapability::AuthenticationFailed: return "authentication failed";
    case ProxyCapability::Unreachable: return "unreachable";
    }
    return "unknown";
}

ProxyProbeResult probeProxyUdp(const Socks5Options& options) {
    ProxyProbeResult result;
    Socks5UdpRelay relay;
    // The probe target is a public STUN responder on a **high** port, because
    // the failure this check exists to catch is a proxy that grants UDP
    // ASSOCIATE but forwards only DNS (53) and NTP (123): the game port is
    // dropped and ENet receives zero packets (measured 2026-10-30 on a real
    // proxy -- association granted, DNS and NTP round-tripped, STUN on 19302
    // and the game's own ENet got nothing). Probing loopback (the old check)
    // proves only the grant, and a DNS query on 53 is inside the allowed set;
    // neither can see the difference. Google's anycast STUN answers a bare
    // 20-byte binding request; verified from this machine both direct and
    // through the filtered proxy.
    static const Endpoint kRoundTripTarget{"74.125.250.129", 19302};
    if (!relay.start(options, kRoundTripTarget)) {
        result.capability = relay.probe().capability == ProxyCapability::Unknown
                                ? ProxyCapability::Unreachable
                                : relay.probe().capability;
        result.detail = relay.lastError();
        return result;
    }
    // Act exactly like ENet: send to the relay's loopback endpoint and wait for
    // the answer on the same socket. That exercises the real path -- pump,
    // wrapping, the proxy's relay address -- rather than only the handshake.
    bool roundTrip = false;
    NativeUdp probe = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (probe != kInvalidUdp) {
        sockaddr_in target{};
        target.sin_family = AF_INET;
        target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        target.sin_port = htons(relay.localEndpoint().port);
        // STUN binding request: type 0x0001, length 0, magic cookie 0x2112A442,
        // 12-byte transaction id (fixed, so the check is deterministic).
        const std::array<uint8_t, 20> request{
            0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42,
            0x51, 0x4C, 0x59, 0x46, 0x48, 0x49, 0x45, 0x53,
            0x50, 0x52, 0x4F, 0x42};
        const int sent = ::sendto(probe, reinterpret_cast<const char*>(request.data()),
                                  static_cast<int>(request.size()), 0,
                                  reinterpret_cast<sockaddr*>(&target), sizeof(target));
        if (sent == static_cast<int>(request.size())) {
#if defined(_WIN32)
            DWORD timeoutMs = 2500;
            ::setsockopt(probe, SOL_SOCKET, SO_RCVTIMEO,
                         reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
#else
            timeval timeout{2, 500000};
            ::setsockopt(probe, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#endif
            std::array<char, 512> reply{};
            roundTrip = ::recv(probe, reply.data(), static_cast<int>(reply.size()), 0) > 0;
        }
        closeUdp(probe);
    }
    if (roundTrip) {
        result.capability = ProxyCapability::UdpCapable;
        result.detail = "granted a UDP association and a datagram round-tripped";
    } else {
        result.capability = ProxyCapability::UdpFiltered;
        result.detail =
            "UDP ASSOCIATE was granted, but the public high-port probe did not answer. "
            "Use Test to check the Growtopia server directly.";
    }
    relay.stop();
    return result;
}

Socks5UdpRelay::~Socks5UdpRelay() { stop(); }

bool Socks5UdpRelay::associationAlive() const noexcept {
    return running_.load() && control_ && !control_->peerClosed();
}

bool Socks5UdpRelay::startAssociation(const Socks5Options& options) {
    stop();
    options_ = options;
    lastError_.clear();
    probe_ = ProxyProbeResult{};
    if (!handshakeControl()) {
        closeAll();
        return false;
    }
    running_.store(true);
    probe_.capability = ProxyCapability::UdpCapable;
    return true;
}

bool Socks5UdpRelay::start(const Socks5Options& options, const Endpoint& destination) {
    // stop(), not closeAll(): a previous session's pump thread is still joinable
    // until it is joined, and move-assigning a joinable std::thread calls
    // std::terminate. That is what a login that failed *after* the relay came up
    // left behind (BotConnection::connect closes the game socket and returns
    // without stopping the relay), so the next Start killed the whole app.
    stop();
    options_ = options;
    destination_ = destination;
    lastError_.clear();
    probe_ = ProxyProbeResult{};

    if (!handshakeControl()) {
        closeAll();
        return false;
    }
    if (!bindRelaySocket()) {
        closeAll();
        return false;
    }
    // The reply socket is bound second because announcing needs the proxy's relay
    // address, which the control handshake has just resolved.
    if (!bindReplySocket()) {
        closeAll();
        return false;
    }

    running_.store(true);
    // The association only exists while the control connection is open, so the
    // socket moves into the pump thread which keeps it for the whole session.
    pumpThread_ = std::thread([this] { pump(); });
    probe_.capability = ProxyCapability::UdpCapable;
    LUM_INFO(kSubsystem, "UDP association open via %s:%u, ENet pointed at %s:%u",
             options_.host.c_str(), static_cast<unsigned>(options_.port),
             localEndpoint_.host.c_str(), static_cast<unsigned>(localEndpoint_.port));
    return true;
}

bool Socks5UdpRelay::handshakeControl() {
    if (options_.username.size() > 255 || options_.password.size() > 255) {
        lastError_ = "SOCKS5 credentials exceed 255 bytes";
        probe_.capability = ProxyCapability::AuthenticationFailed;
        return false;
    }
    auto control = std::make_unique<TcpSocket>();
    SocketOptions socketOptions;
    socketOptions.connectTimeoutMs = options_.timeoutMs;
    Status connected = control->connectBlocking(Endpoint{options_.host, options_.port}, socketOptions);
    if (!connected.isOk()) {
        probe_.capability = ProxyCapability::Unreachable;
        lastError_ = "the SOCKS5 proxy could not be reached: " + connected.error().toString();
        return false;
    }

    const int timeoutMs = static_cast<int>(std::clamp(options_.timeoutMs, 1u, 30000u));
    const auto readExact = [&](std::span<uint8_t> bytes) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        size_t received = 0;
        while (received < bytes.size()) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count();
            if (remaining <= 0) return false;
            const Result<size_t> part = control->receiveBlocking(bytes.subspan(received),
                                                                  static_cast<int>(remaining));
            if (part.hasError() || part.value() == 0) return false;
            received += part.value();
        }
        return true;
    };

    // Greeting, then the association, on the same connection.
    //
    // `none` is offered alongside userpass, not replaced by it — the same
    // correction the TCP handshake carries, and the same shape Mori, nxrth and
    // GTProxy use. Offering only 0x02 means a proxy that does not require auth
    // (or whose credentials were mistyped) refuses the greeting or answers 0x00,
    // which this side could not accept, and the association never forms. That is
    // the failure that reads as "the proxy is configured and nothing works".
    const bool needsAuth = !options_.username.empty();
    const std::array<uint8_t, 4> greeting{
        0x05, static_cast<uint8_t>(needsAuth ? 0x02 : 0x01), 0x00,
        static_cast<uint8_t>(needsAuth ? 0x02 : 0x00)};
    Result<size_t> sent = control->sendBlocking(
        std::span<const uint8_t>(greeting.data(), needsAuth ? 4u : 3u), timeoutMs);
    if (sent.hasError()) {
        lastError_ = "the SOCKS5 greeting could not be sent: " + sent.error().toString();
        return false;
    }
    std::array<uint8_t, 2> methodReply{};
    if (!readExact(methodReply)) {
        lastError_ = "the SOCKS5 proxy did not answer the greeting";
        return false;
    }
    if (methodReply[0] != 0x05) {
        lastError_ = "the proxy is not SOCKS5";
        return false;
    }
    if (methodReply[1] == 0xFF) {
        probe_.capability = ProxyCapability::AuthenticationFailed;
        lastError_ = "the proxy rejected every authentication method";
        return false;
    }
    if (methodReply[1] == 0x02) {
        if (!needsAuth) {
            // Distinct from a capability failure: the proxy is fine, the
            // configuration is not, and the two deserve different messages.
            probe_.capability = ProxyCapability::AuthenticationFailed;
            lastError_ = "the proxy demands credentials but none are configured";
            return false;
        }
        std::vector<uint8_t> auth;
        auth.push_back(0x01);
        auth.push_back(static_cast<uint8_t>(options_.username.size()));
        auth.insert(auth.end(), options_.username.begin(), options_.username.end());
        auth.push_back(static_cast<uint8_t>(options_.password.size()));
        auth.insert(auth.end(), options_.password.begin(), options_.password.end());
        if (control->sendBlocking(std::span<const uint8_t>(auth.data(), auth.size()), timeoutMs).hasError()) {
            lastError_ = "the SOCKS5 credentials could not be sent";
            return false;
        }
        std::array<uint8_t, 2> authReply{};
        if (!readExact(authReply) || authReply[0] != 0x01 || authReply[1] != 0x00) {
            probe_.capability = ProxyCapability::AuthenticationFailed;
            lastError_ = "the SOCKS5 proxy rejected the credentials";
            return false;
        }
    } else if (methodReply[1] != 0x00) {
        lastError_ = "the proxy selected an unsupported authentication method";
        return false;
    }

    // The associate request, with the address deliberately zeroed: the proxy
    // picks the source address, and sending a non-zero one is the classic
    // "association succeeded but nothing arrives" failure.
    const std::array<uint8_t, 10> associate{0x05, kCmdUdpAssociate, 0x00, kAtypIpv4,
                                            0, 0, 0, 0, 0, 0};
    if (control->sendBlocking(std::span<const uint8_t>(associate.data(), associate.size()), timeoutMs)
            .hasError()) {
        lastError_ = "the UDP associate request could not be sent";
        return false;
    }

    std::array<uint8_t, 4> replyHeader{};
    if (!readExact(replyHeader)) {
        lastError_ = "the proxy did not answer the UDP associate request";
        return false;
    }
    if (replyHeader[0] != 0x05 || replyHeader[2] != 0x00) {
        lastError_ = "the proxy returned an invalid UDP associate reply";
        return false;
    }
    if (replyHeader[1] != 0x00) {
        // REP 1..8. Every one of them means the same thing for us: this proxy
        // cannot carry the game's UDP traffic, however well the HTTP works.
        static const char* kReasons[] = {"succeeded",
                                         "general failure",
                                         "not allowed",
                                         "network unreachable",
                                         "host unreachable",
                                         "connection refused",
                                         "TTL expired",
                                         "command not supported",
                                         "address type not supported"};
        const size_t index = replyHeader[1] < 9 ? replyHeader[1] : 0;
        probe_.capability = ProxyCapability::NoUdpAssociation;
        lastError_ = std::string("the proxy refused the UDP association: ") + kReasons[index];
        return false;
    }

    // BND.ADDR / BND.PORT: where to send the wrapped datagrams.
    Endpoint bound;
    switch (replyHeader[3]) {
    case kAtypIpv4: {
        std::array<uint8_t, 6> rest{};
        if (!readExact(rest)) {
            lastError_ = "the associate reply was truncated";
            return false;
        }
        const std::string address = std::to_string(rest[0]) + '.' + std::to_string(rest[1]) + '.' +
                                    std::to_string(rest[2]) + '.' + std::to_string(rest[3]);
        if (address == "0.0.0.0") {
            // Legal and common, and it means "same host as the control
            // connection". Substituting the proxy's own address is what makes it
            // work; leaving it at 0.0.0.0 works on Linux and silently goes
            // nowhere on Windows.
            bound.host = options_.host;
        } else {
            bound.host = address;
        }
        bound.port = static_cast<uint16_t>((rest[4] << 8) | rest[5]);
        break;
    }
    case kAtypIpv6: {
        std::array<uint8_t, 18> rest{};
        if (!readExact(rest)) {
            lastError_ = "the associate reply was truncated";
            return false;
        }
        std::array<uint8_t, 16> raw{};
        std::memcpy(raw.data(), rest.data(), 16);
        std::array<char, INET6_ADDRSTRLEN> text{};
        if (::inet_ntop(AF_INET6, raw.data(), text.data(), text.size()) == nullptr) {
            lastError_ = "the proxy returned an unreadable IPv6 relay address";
            return false;
        }
        bound.host = text.data();
        bound.port = static_cast<uint16_t>((rest[16] << 8) | rest[17]);
        break;
    }
    case kAtypDomain: {
        std::array<uint8_t, 1> length{};
        if (!readExact(length) || length[0] == 0) {
            lastError_ = "the associate reply was truncated";
            return false;
        }
        std::vector<uint8_t> name(length[0]);
        std::array<uint8_t, 2> port{};
        if (!readExact(name) || !readExact(port)) {
            lastError_ = "the associate reply was truncated";
            return false;
        }
        bound.host.assign(name.begin(), name.end());
        bound.port = static_cast<uint16_t>((port[0] << 8) | port[1]);
        break;
    }
    default:
        probe_.capability = ProxyCapability::NoUdpAssociation;
        lastError_ = "the associate reply has an unknown address type";
        return false;
    }

    proxyRelay_ = bound;

    // The relay address must be resolvable before any traffic, and doing it now
    // means a bad one is reported as a start-up failure rather than as a session
    // that never receives anything.
    Result<std::vector<ResolvedAddress>> addresses = resolve(bound.host, bound.port);
    if (addresses.hasError()) {
        lastError_ = "the proxy's UDP relay address could not be resolved: " +
                     addresses.error().toString();
        return false;
    }
    bool hasIpv4 = false;
    for (const ResolvedAddress& address : addresses.value()) {
        if (address.family == "ipv4") {
            proxyRelay_.host = address.address;
            hasIpv4 = true;
            break;
        }
    }
    if (!hasIpv4) {
        lastError_ = "the proxy's UDP relay has no IPv4 address";
        return false;
    }

    // Ownership moves to the member so the pump keeps the association alive for
    // the whole session; dropping it here would end the association immediately.
    control_ = std::move(control);
    return true;
}

bool Socks5UdpRelay::bindRelaySocket() {
    NativeUdp handle = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (handle == kInvalidUdp) {
        lastError_ = socketError("the UDP relay socket could not be created").toString();
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0; // an ephemeral port
    if (::bind(handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        lastError_ = socketError("the UDP relay could not bind to loopback").toString();
        closeUdp(handle);
        return false;
    }
#if defined(_WIN32)
    u_long nonBlocking = 1;
    const bool nonBlockingFailed = ::ioctlsocket(handle, static_cast<long>(FIONBIO), &nonBlocking) != 0;
#else
    const int flags = ::fcntl(handle, F_GETFL, 0);
    const bool nonBlockingFailed = flags < 0 || ::fcntl(handle, F_SETFL, flags | O_NONBLOCK) != 0;
#endif
    if (nonBlockingFailed) {
        lastError_ = socketError("the UDP relay could not be set non-blocking").toString();
        NativeUdp failed = handle;
        closeUdp(failed);
        return false;
    }
    sockaddr_in bound{};
    // socklen_t on POSIX, int on Windows; the two spellings do not exist in each
    // other's headers.
    socket_length_type length = sizeof(bound);
    if (::getsockname(handle, reinterpret_cast<sockaddr*>(&bound), &length) != 0) {
        lastError_ = socketError("the UDP relay port could not be read").toString();
        closeUdp(handle);
        return false;
    }
    localEndpoint_.host = "127.0.0.1";
    localEndpoint_.port = ntohs(bound.sin_port);
    relay_ = static_cast<NativeUdpSocket>(handle);

    return true;
}

bool Socks5UdpRelay::bindReplySocket() {
    // The socket the proxy's relay sends to. It is separate from the one ENet
    // talks to, and it has to stay open for the whole session.
    //
    // Using one socket for both directions does not work: the proxy records the
    // source address of the announcement and sends replies there, which would be
    // ENet's socket, and a reply arriving on it is then indistinguishable from a
    // packet ENet sent. Every reply would be wrapped and sent back to the proxy,
    // forever. Two sockets make the direction a property of the descriptor.
    NativeUdp handle = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (handle == kInvalidUdp) {
        lastError_ = socketError("the UDP reply socket could not be created").toString();
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        lastError_ = socketError("the UDP reply socket could not bind to loopback").toString();
        closeUdp(handle);
        return false;
    }
#if defined(_WIN32)
    u_long nonBlocking = 1;
    const bool nonBlockingFailed = ::ioctlsocket(handle, static_cast<long>(FIONBIO), &nonBlocking) != 0;
#else
    const int flags = ::fcntl(handle, F_GETFL, 0);
    const bool nonBlockingFailed = flags < 0 || ::fcntl(handle, F_SETFL, flags | O_NONBLOCK) != 0;
#endif
    if (nonBlockingFailed) {
        lastError_ = socketError("the UDP reply socket could not be set non-blocking").toString();
        NativeUdp failed = handle;
        closeUdp(failed);
        return false;
    }

    // The zero length announcement tells the proxy where to send replies. It is
    // sent from this socket so the address it records is this one, which is the
    // socket the pump then reads the replies from.
    if (!proxyRelay_.host.empty()) {
        sockaddr_in target{};
        target.sin_family = AF_INET;
        target.sin_port = htons(proxyRelay_.port);
        std::array<uint8_t, 4> raw{};
        if (::inet_pton(AF_INET, proxyRelay_.host.c_str(), raw.data()) == 1) {
            std::memcpy(&target.sin_addr, raw.data(), 4);
            ::sendto(handle, "", 0, 0, reinterpret_cast<sockaddr*>(&target), sizeof(target));
        }
    }

    reply_ = static_cast<NativeUdpSocket>(handle);
    return true;
}

void Socks5UdpRelay::pump() {
    if (relay_ == kInvalidUdpSocket || reply_ == kInvalidUdpSocket || control_ == nullptr) {
        lastError_ = "the UDP relay was torn down before its pump started";
        running_.store(false);
        return;
    }
    const NativeUdp relaySocket = static_cast<NativeUdp>(
        relay_
    );
    const NativeUdp replySocket = static_cast<NativeUdp>(
        reply_
    );
    const NativeUdp controlSocket = static_cast<NativeUdp>(control_->nativeHandle());

    sockaddr_in proxyAddress{};
    proxyAddress.sin_family = AF_INET;
    proxyAddress.sin_port = htons(proxyRelay_.port);
    std::array<uint8_t, 4> proxyRaw{};
    ::inet_pton(AF_INET, proxyRelay_.host.c_str(), proxyRaw.data());
    std::memcpy(&proxyAddress.sin_addr, proxyRaw.data(), 4);

    const Result<std::vector<uint8_t>> headerResult = buildDatagramHeader(destination_);
    if (headerResult.hasError()) {
        lastError_ = headerResult.error().toString();
        running_.store(false);
        return;
    }
    const std::vector<uint8_t> header = headerResult.value();

    std::vector<uint8_t> outbound;
    outbound.reserve(header.size() + kMaxDatagram);
    std::vector<uint8_t> inbound(kMaxDatagram);
    // Reused rather than per-datagram allocated: this runs for every packet in
    // both directions for the life of the session.
    std::vector<uint8_t> payload;
    payload.reserve(kMaxDatagram);
    /// ENet's source port on loopback, learned from its first packet.
    sockaddr_in peerAddress{};
    bool learnedPeer = false;

    while (running_.load()) {
        // Three descriptors: ENet's side, the proxy's side, and the control
        // connection. The reply socket is separate from ENet's on purpose (see
        // bindRelaySocket), so a datagram's direction is decided by which socket
        // it arrived on rather than by guessing.
        WSAPOLLFD fds[3]{};
        fds[0].fd = relaySocket;
        fds[0].events = kPollIn;
        fds[1].fd = replySocket;
        fds[1].events = kPollIn;
        fds[2].fd = controlSocket;
        // The control socket is watched for hangup only. A proxy that closes it
        // has ended the association, and every ENet packet after that is dropped
        // by the proxy, so the session has to be torn down rather than left
        // looking alive.
        fds[2].events = 0;
        fd_set readSockets;
        fd_set errorSockets;
        FD_ZERO(&readSockets);
        FD_ZERO(&errorSockets);
        FD_SET(relaySocket, &readSockets);
        FD_SET(replySocket, &readSockets);
        FD_SET(controlSocket, &readSockets);
        FD_SET(relaySocket, &errorSockets);
        FD_SET(replySocket, &errorSockets);
        FD_SET(controlSocket, &errorSockets);
        timeval timeout{};
        timeout.tv_sec = kPollTimeoutMs / 1000;
        timeout.tv_usec = (kPollTimeoutMs % 1000) * 1000;
        #if defined(_WIN32)
        const int ready = ::select(0, &readSockets, nullptr, &errorSockets, &timeout);
#else
        const int ready = ::select(std::max({relaySocket, replySocket, controlSocket}) + 1,
                                   &readSockets, nullptr, &errorSockets, &timeout);
#endif
        if (ready > 0) {
            for (int index = 0; index < 3; ++index) {
                const NativeUdp socket = static_cast<NativeUdp>(fds[index].fd);
                if (FD_ISSET(socket, &readSockets)) {
                    fds[index].revents = kPollIn;
                }
                if (FD_ISSET(socket, &errorSockets)) {
                    fds[index].revents = static_cast<short>(fds[index].revents | kPollErr);
                }
            }
        }
        if (ready < 0) {
            lastError_ = socketError("the UDP relay poll failed").toString();
            break;
        }
        if (ready == 0) {
            continue;
        }

        if (fds[2].revents != 0) {
            // POLLHUP or POLLERR: the association is gone. Not recoverable by
            // retrying inside this loop, because the control connection is what
            // held it, and reconnecting is the caller's decision.
            lastError_ = "the SOCKS5 proxy closed the control connection; the UDP association ended";
            LUM_WARN(kSubsystem, "%s", lastError_.c_str());
            break;
        }

        // From the proxy: unwrap and hand to ENet.
        if (fds[1].revents & kPollIn) {
            for (;;) {
                const receive_length_type length = ::recvfrom(
                    replySocket, reinterpret_cast<char*>(inbound.data()), static_cast<int>(inbound.size()),
                    0, nullptr, nullptr);
                if (length == SOCKET_ERROR) {
                    if (WSAGetLastError() == WSAEWOULDBLOCK) {
                        break;
                    }
                    lastError_ = socketError("the proxy UDP reply could not be read").toString();
                    running_.store(false);
                    break;
                }
                if (length <= 0) {
                    break;
                }
                const Result<std::vector<uint8_t>> stripped =
                    stripDatagramHeader(inbound.data(), static_cast<size_t>(length));
                if (stripped.hasError()) {
                    // One bad datagram must not end the relay: drop it and keep going.
                    LUM_DEBUG(kSubsystem, "dropping a relayed datagram: %s",
                              stripped.error().toString().c_str());
                    continue;
                }
                if (!learnedPeer) {
                    // Nothing from ENet yet, so there is no port to answer on.
                    // Dropping it is correct: ENet cannot have sent anything, so
                    // this is a stray.
                    continue;
                }
                payload = stripped.value();
                const int written = ::sendto(relaySocket, reinterpret_cast<const char*>(payload.data()),
                                             static_cast<int>(payload.size()), 0,
                                             reinterpret_cast<sockaddr*>(&peerAddress), sizeof(peerAddress));
                if (written > 0) {
                    ++fromProxy_;
                    bytesFromProxy_.fetch_add(payload.size());
                }
            }
            continue;
        }

        if (fds[0].revents & kPollIn) {
            // Drain everything ENet has queued. A burst should be moved in one
            // pass rather than one datagram per poll, and the loop is bounded by
            // MSG_DONTWAIT hitting EAGAIN.
            for (;;) {
                sockaddr_in peer{};
                socket_length_type peerLength = sizeof(peer);
                const receive_length_type length = ::recvfrom(
                    relaySocket, reinterpret_cast<char*>(inbound.data()), static_cast<int>(inbound.size()),
                    0, reinterpret_cast<sockaddr*>(&peer), &peerLength);
                if (length == SOCKET_ERROR) {
                    if (WSAGetLastError() == WSAEWOULDBLOCK) {
                        break;
                    }
                    lastError_ = socketError("the ENet UDP packet could not be read").toString();
                    running_.store(false);
                    break;
                }
                if (length <= 0) {
                    break;
                }
                if (!learnedPeer && peerLength >= static_cast<decltype(peerLength)>(sizeof(peer))) {
                    // ENet sends from its own ephemeral port to the relay, and the
                    // replies have to go back to exactly that port. There is no
                    // way to ask for it, so it is learned from the first packet.
                    // Sending to the wrong port is a session that appears to
                    // connect and then never receives anything.
                    peerAddress = peer;
                    learnedPeer = true;
                }
                outbound.clear();
                outbound.insert(outbound.end(), header.begin(), header.end());
                outbound.insert(outbound.end(), inbound.begin(),
                                inbound.begin() + static_cast<ptrdiff_t>(length));
                const receive_length_type written =
                    ::sendto(replySocket, reinterpret_cast<const char*>(outbound.data()),
                             static_cast<int>(outbound.size()), 0,
                             reinterpret_cast<sockaddr*>(&proxyAddress), sizeof(proxyAddress));
                if (written > 0) {
                    ++toProxy_;
                    bytesToProxy_.fetch_add(static_cast<uint64_t>(length));
                }
            }
        } else if (fds[0].revents & (kPollErr | kPollNval)) {
            lastError_ = socketError("the loopback relay socket failed").toString();
            break;
        }
    }
    running_.store(false);
}

void Socks5UdpRelay::stop() {
    running_.store(false);
    if (pumpThread_.joinable()) {
        // The pump polls with a timeout, so it notices the flag within
        // kPollTimeoutMs and exits on its own; the join is bounded.
        pumpThread_.join();
    }
    closeAll();
}

void Socks5UdpRelay::closeAll() noexcept {
    // Each descriptor is reset rather than assigned: leaving an optional engaged
    // with a stale value would let a later closeAll close a recycled descriptor.
    if (relay_ != kInvalidUdpSocket) {
        NativeUdp handle = static_cast<NativeUdp>(relay_);
        closeUdp(handle);
        relay_ = kInvalidUdpSocket;
    }
    if (reply_ != kInvalidUdpSocket) {
        NativeUdp handle = static_cast<NativeUdp>(reply_);
        closeUdp(handle);
        reply_ = kInvalidUdpSocket;
    }
    if (control_ != nullptr) {
        control_->close();
        control_.reset();
    }
    localEndpoint_ = Endpoint{};
    proxyRelay_ = Endpoint{};
}

} // namespace zephyr::net
