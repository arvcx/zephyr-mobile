#include "Network/TcpSocket.hpp"

#include <algorithm>
#include <cstring>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <io.h>
#define LUM_CLOSE(value) ::closesocket(static_cast<SOCKET>(value))
#define LUM_SOCKET_HANDLE(value) static_cast<SOCKET>(value)
#define LUM_LAST_SOCKET_ERROR WSAGetLastError()
#define LUM_GAI_STRERROR(status) ::gai_strerrorA(status)
#define LUM_SEND_FLAGS 0
using socket_length_type = int;
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SOCKET = int;
using socket_length_type = socklen_t;
using WSAPOLLFD = pollfd;
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
#define WSAGetLastError() errno
#define WSAEWOULDBLOCK EWOULDBLOCK
#define WSAEINPROGRESS EINPROGRESS
#define WSAEINTR EINTR
#define WSAPoll poll
#define SD_SEND SHUT_WR
#define LUM_CLOSE(value) ::close(static_cast<int>(value))
#define LUM_SOCKET_HANDLE(value) static_cast<int>(value)
#define LUM_LAST_SOCKET_ERROR errno
#define LUM_GAI_STRERROR(status) ::gai_strerror(status)
#define LUM_SEND_FLAGS MSG_NOSIGNAL
#endif

namespace zephyr::net {

const char* toString(SocketState state) noexcept {
    switch (state) {
    case SocketState::Closed: return "closed";
    case SocketState::Connecting: return "connecting";
    case SocketState::Connected: return "connected";
    case SocketState::Failed: return "failed";
    }
    return "unknown";
}

namespace {

Error errnoToStatus(int code, ErrorCode fallback, std::string_view what) {
    std::string text;
    const int normalised = code;
    text = "socket error " + std::to_string(normalised);
    return Error(fallback, std::string(what) + ": " + text);
}

bool setNonBlocking(NativeSocket handle) {
#if defined(_WIN32)
    u_long mode = 1;
    return ::ioctlsocket(static_cast<SOCKET>(handle), static_cast<long>(FIONBIO), &mode) == 0;
#else
    const int fd = static_cast<int>(handle);
    const int flags = ::fcntl(fd, F_GETFL, 0);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

Status bindAndListen(NativeSocket handle, std::string_view address, uint16_t port, int backlog) {
    const std::string addressText = address.empty() ? "0.0.0.0" : std::string(address);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE | AI_NUMERICHOST;

    addrinfo* results = nullptr;
    const int status = ::getaddrinfo(addressText.c_str(), nullptr, &hints, &results);
    if (status != 0 || results == nullptr) {
        return Error(ErrorCode::PROXY_BIND_FAILED,
                     "cannot resolve bind address " + addressText + ": " + LUM_GAI_STRERROR(status));
    }

    Status result = Error(ErrorCode::PROXY_BIND_FAILED, "no usable bind address for " + addressText);
    for (addrinfo* entry = results; entry != nullptr; entry = entry->ai_next) {
        const int reuse = 1;
        ::setsockopt(LUM_SOCKET_HANDLE(handle), SOL_SOCKET, SO_REUSEADDR,
                     reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        if (entry->ai_family == AF_INET) {
            auto* v4 = reinterpret_cast<sockaddr_in*>(entry->ai_addr);
            v4->sin_port = htons(port);
        } else if (entry->ai_family == AF_INET6) {
            auto* v6 = reinterpret_cast<sockaddr_in6*>(entry->ai_addr);
            v6->sin6_port = htons(port);
        }
        if (::bind(LUM_SOCKET_HANDLE(handle), entry->ai_addr, static_cast<socket_length_type>(entry->ai_addrlen)) == 0 &&
            ::listen(LUM_SOCKET_HANDLE(handle), backlog > 0 ? backlog : 128) == 0) {
            result = Status::ok();
            break;
        }
        result = errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::PROXY_BIND_FAILED, "bind/listen failed");
    }
    ::freeaddrinfo(results);
    return result;
}

} // namespace

TcpSocket::~TcpSocket() { close(); }

Result<TcpSocketPtr> TcpSocket::create() {
    Status init = initializeNetworking();
    if (!init.isOk()) {
        return init.error();
    }
    auto socket = std::make_unique<TcpSocket>();
    const NativeSocket handle = static_cast<NativeSocket>(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (handle == kInvalidSocket) {
        return errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::SOCKET_CREATE_FAILED, "cannot create socket");
    }
    socket->handle_ = static_cast<NativeSocket>(handle);
    socket->state_.store(SocketState::Connected);
    if (!setNonBlocking(socket->handle_)) {
        socket->close();
        return errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::SOCKET_CREATE_FAILED, "cannot enable non blocking mode");
    }
    return socket;
}

Status TcpSocket::applyOptions(const SocketOptions& options) {
    if (options.tcpNoDelay) {
        const int enable = 1;
        ::setsockopt(LUM_SOCKET_HANDLE(handle_), IPPROTO_TCP, TCP_NODELAY,
                     reinterpret_cast<const char*>(&enable), sizeof(enable));
    }
    if (options.keepAlive) {
        const int enable = 1;
        ::setsockopt(LUM_SOCKET_HANDLE(handle_), SOL_SOCKET, SO_KEEPALIVE,
                     reinterpret_cast<const char*>(&enable), sizeof(enable));
    }
    if (options.receiveBufferBytes > 0) {
        const int size = options.receiveBufferBytes;
        ::setsockopt(LUM_SOCKET_HANDLE(handle_), SOL_SOCKET, SO_RCVBUF,
                     reinterpret_cast<const char*>(&size), sizeof(size));
    }
    if (options.sendBufferBytes > 0) {
        const int size = options.sendBufferBytes;
        ::setsockopt(LUM_SOCKET_HANDLE(handle_), SOL_SOCKET, SO_SNDBUF,
                     reinterpret_cast<const char*>(&size), sizeof(size));
    }
    return Status::ok();
}

void TcpSocket::fail(const Error& error) {
    lastError_ = error.toString();
    state_.store(SocketState::Failed);
    close();
}

Status TcpSocket::connect(const Endpoint& endpoint, const SocketOptions& options) {
    Status init = initializeNetworking();
    if (!init.isOk()) {
        return init.error();
    }
    close();
    endpoint_ = endpoint;
    options_ = options;
    connectTimeoutMs_ = options.connectTimeoutMs == 0 ? 10000 : options.connectTimeoutMs;
    lastError_.clear();

    Result<std::vector<ResolvedAddress>> addresses = resolve(endpoint.host, endpoint.port,
                                                              options.ignoreHostsFile);
    if (addresses.hasError()) {
        fail(addresses.error());
        return addresses.error();
    }

    Error lastFailure = Error(ErrorCode::SOCKET_CONNECT_FAILED, "no address was reachable");

    for (const auto& address : addresses.value()) {
        const NativeSocket handle = static_cast<NativeSocket>(::socket(address.family == "ipv4" ? AF_INET : AF_INET6,
                                                                         SOCK_STREAM, IPPROTO_TCP));
        if (handle == kInvalidSocket) {
            lastFailure = errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::SOCKET_CREATE_FAILED, "cannot create socket");
            continue;
        }
        if (!setNonBlocking(static_cast<NativeSocket>(handle))) {
            lastFailure = errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::SOCKET_CREATE_FAILED, "cannot enable non blocking");
            LUM_CLOSE(handle);
            continue;
        }

        sockaddr_storage storage{};
        socket_length_type storageSize = 0;
        if (address.family == "ipv4") {
            auto* v4 = reinterpret_cast<sockaddr_in*>(&storage);
            v4->sin_family = AF_INET;
            v4->sin_port = htons(endpoint.port);
            ::inet_pton(AF_INET, address.address.c_str(), &v4->sin_addr);
            storageSize = sizeof(sockaddr_in);
        } else {
            auto* v6 = reinterpret_cast<sockaddr_in6*>(&storage);
            v6->sin6_family = AF_INET6;
            v6->sin6_port = htons(endpoint.port);
            ::inet_pton(AF_INET6, address.address.c_str(), &v6->sin6_addr);
            storageSize = sizeof(sockaddr_in6);
        }

        handle_ = static_cast<NativeSocket>(handle);
        const int result =
            ::connect(LUM_SOCKET_HANDLE(handle), reinterpret_cast<sockaddr*>(&storage), storageSize);
        if (result == 0) {
            state_.store(SocketState::Connected);
            connectStarted_ = std::chrono::steady_clock::now();
            return applyOptions(options);
        }

        const int code = WSAGetLastError();
        if (code == WSAEWOULDBLOCK || code == WSAEINPROGRESS) {
            state_.store(SocketState::Connecting);
            connectStarted_ = std::chrono::steady_clock::now();
            return applyOptions(options);
        }
        lastFailure = Error(ErrorCode::SOCKET_CONNECT_FAILED,
                           "connect failed (WSA code " + std::to_string(code) + ')');
        LUM_CLOSE(handle);
        handle_ = kInvalidSocket;
    }

    fail(lastFailure);
    return lastFailure;
}

void TcpSocket::close() {
    if (handle_ != kInvalidSocket) {
        LUM_CLOSE(handle_);
        handle_ = kInvalidSocket;
    }
    if (state_.load() != SocketState::Failed) {
        state_.store(SocketState::Closed);
    }
}

Status TcpSocket::finishConnect() {
    if (state_.load() != SocketState::Connecting) {
        return state_.load() == SocketState::Connected ? Status::ok()
                                                       : Error(ErrorCode::SOCKET_CONNECT_FAILED,
                                                               "socket is not connecting");
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - connectStarted_);
    if (elapsed.count() > static_cast<int64_t>(connectTimeoutMs_)) {
        const auto error = Error(ErrorCode::SOCKET_TIMEOUT, "connect timed out")
                               .with("endpoint", endpoint_.toString());
        fail(error);
        return error;
    }

    int code = 0;
    socket_length_type length = sizeof(code);
    if (::getsockopt(LUM_SOCKET_HANDLE(handle_), SOL_SOCKET, SO_ERROR,
                     reinterpret_cast<char*>(&code), &length) != 0) {
        const auto error = errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::SOCKET_CONNECT_FAILED, "getsockopt failed");
        fail(error);
        return error;
    }
    if (code != 0) {
        const auto error = Error(ErrorCode::SOCKET_CONNECT_FAILED,
                                 "connect failed: " + std::to_string(code))
                               .with("endpoint", endpoint_.toString());
        fail(error);
        return error;
    }
    state_.store(SocketState::Connected);
    return Status::ok();
}

Status TcpSocket::connectToAddress(const ResolvedAddress& address, const Endpoint& endpoint,
                                   const SocketOptions& options,
                                   std::chrono::steady_clock::time_point deadline) {
    const int family = address.family == "ipv4" ? AF_INET : AF_INET6;
    const NativeSocket handle = static_cast<NativeSocket>(::socket(family, SOCK_STREAM, IPPROTO_TCP));
    if (handle == kInvalidSocket) {
        return errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::SOCKET_CREATE_FAILED, "cannot create socket");
    }
    if (!setNonBlocking(handle)) {
        const auto error = errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::SOCKET_CREATE_FAILED,
                                          "cannot enable non blocking");
        LUM_CLOSE(handle);
        return error;
    }

    sockaddr_storage storage{};
    socket_length_type storageSize = 0;
    if (family == AF_INET) {
        auto* v4 = reinterpret_cast<sockaddr_in*>(&storage);
        v4->sin_family = AF_INET;
        v4->sin_port = htons(endpoint.port);
        ::inet_pton(AF_INET, address.address.c_str(), &v4->sin_addr);
        storageSize = sizeof(sockaddr_in);
    } else {
        auto* v6 = reinterpret_cast<sockaddr_in6*>(&storage);
        v6->sin6_family = AF_INET6;
        v6->sin6_port = htons(endpoint.port);
        ::inet_pton(AF_INET6, address.address.c_str(), &v6->sin6_addr);
        storageSize = sizeof(sockaddr_in6);
    }

    handle_ = static_cast<NativeSocket>(handle);
    endpoint_ = endpoint;
    options_ = options;
    connectStarted_ = std::chrono::steady_clock::now();
    state_.store(SocketState::Connecting);

    const int result = ::connect(LUM_SOCKET_HANDLE(handle), reinterpret_cast<sockaddr*>(&storage), storageSize);
    if (result != 0) {
        const int code = WSAGetLastError();
        if (code != WSAEWOULDBLOCK && code != WSAEINPROGRESS) {
            LUM_CLOSE(handle);
            handle_ = kInvalidSocket;
            return Error(ErrorCode::SOCKET_CONNECT_FAILED,
                         "connect failed (WSA code " + std::to_string(code) + ')');
        }
    }

    // Handshake in progress: wait for writability, then read SO_ERROR.
    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            const auto error = Error(ErrorCode::SOCKET_TIMEOUT, "connect timed out")
                                   .with("endpoint", endpoint.toString());
            fail(error);
            return error;
        }
        const int slice = static_cast<int>(
            std::min<int64_t>(50, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count()));
        WSAPOLLFD descriptor{};
        descriptor.fd = static_cast<SOCKET>(handle);
        descriptor.events = POLLOUT;
        const int ready = ::WSAPoll(&descriptor, 1, slice);
        if (ready == 0) {
            continue;
        }
        if (ready == SOCKET_ERROR) {
            const int pollError = WSAGetLastError();
            const auto error = Error(ErrorCode::SOCKET_CONNECT_FAILED,
                                     "WSAPoll failed (WSA code " + std::to_string(pollError) + ')');
            fail(error);
            return error;
        }
        int code = 0;
        socket_length_type length = sizeof(code);
        if (::getsockopt(LUM_SOCKET_HANDLE(handle_), SOL_SOCKET, SO_ERROR,
                         reinterpret_cast<char*>(&code), &length) != 0) {
            const auto error = errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::SOCKET_CONNECT_FAILED,
                                              "getsockopt failed");
            fail(error);
            return error;
        }
        if (code == 0) {
            state_.store(SocketState::Connected);
            return applyOptions(options);
        }
        const auto error = Error(ErrorCode::SOCKET_CONNECT_FAILED,
                                 "connect failed: " + std::to_string(code))
                               .with("endpoint", endpoint.toString());
        fail(error);
        return error;
    }
}

Status TcpSocket::connectBlocking(const Endpoint& endpoint, const SocketOptions& options) {
    Status init = initializeNetworking();
    if (!init.isOk()) {
        return init.error();
    }
    close();
    endpoint_ = endpoint;
    options_ = options;
    connectTimeoutMs_ = options.connectTimeoutMs == 0 ? 10000 : options.connectTimeoutMs;
    lastError_.clear();

    Result<std::vector<ResolvedAddress>> addresses = resolve(endpoint.host, endpoint.port,
                                                              options.ignoreHostsFile);
    if (addresses.hasError()) {
        fail(addresses.error());
        return addresses.error();
    }

    // Happy eyeballs is overkill here; a deadline shared by every candidate
    // keeps the total bounded while still falling through to the next family
    // when one of them is unreachable.
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(connectTimeoutMs_);
    Error lastFailure = Error(ErrorCode::SOCKET_CONNECT_FAILED, "no address was reachable");

    const size_t total = addresses.value().size();
    for (size_t index = 0; index < total; ++index) {
        if (state_.load() == SocketState::Connected) {
            return Status::ok();
        }
        // An unreachable address family usually blackholes instead of refusing,
        // so every candidate but the last one only gets a short slice. The last
        // one may use whatever time is left.
        const auto now = std::chrono::steady_clock::now();
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const auto slice = std::min<int64_t>(remaining.count(), 1500);
        const auto attemptDeadline =
            now + std::chrono::milliseconds(index + 1 == total ? remaining.count() : slice);

        const Status status = connectToAddress(addresses.value()[index], endpoint, options, attemptDeadline);
        if (status.isOk()) {
            return status;
        }
        if (index + 1 == total) {
            fail(status.error());
            return status.error();
        }
        lastFailure = status.error();
    }

    fail(lastFailure);
    return lastFailure;
}

void TcpSocket::shutdownSend() {
    if (handle_ == kInvalidSocket) {
        return;
    }
    ::shutdown(static_cast<SOCKET>(handle_), SD_SEND);
}

bool TcpSocket::peerClosed() const {
    if (handle_ == kInvalidSocket) {
        return true;
    }
    u_char probe = 0;
    const int result = ::recv(static_cast<SOCKET>(handle_), reinterpret_cast<char*>(&probe), 1, MSG_PEEK);
    if (result >= 0) return result == 0;
    const int error = WSAGetLastError();
    return error != WSAEWOULDBLOCK && error != WSAEINTR;
}

Result<size_t> TcpSocket::send(std::span<const uint8_t> data) {
    if (handle_ == kInvalidSocket) {
        return Error(ErrorCode::SOCKET_CLOSED, "send on a closed socket");
    }
    if (data.empty()) {
        return static_cast<size_t>(0);
    }
    const int result = ::send(static_cast<SOCKET>(handle_), reinterpret_cast<const char*>(data.data()),
                              static_cast<int>(data.size()), LUM_SEND_FLAGS);
    if (result < 0) {
        const int code = WSAGetLastError();
        if (code == WSAEWOULDBLOCK) {
            return static_cast<size_t>(0);
        }
        const auto error = Error(ErrorCode::SOCKET_CLOSED,
                                 "send failed (WSA code " + std::to_string(code) + ')');
        fail(error);
        return error;
    }
    accountSent(static_cast<size_t>(result));
    return static_cast<size_t>(result);
}

bool TcpSocket::waitReadable(int timeoutMs) const {
    if (handle_ == kInvalidSocket) {
        return false;
    }
    WSAPOLLFD descriptor{};
    descriptor.fd = handle_;
    descriptor.events = POLLIN;
    const int result = ::WSAPoll(&descriptor, 1, timeoutMs);
    if (result < 0) {
        return false;
    }
    return result > 0 && (descriptor.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
}

bool TcpSocket::waitWritable(int timeoutMs) const {
    if (handle_ == kInvalidSocket) {
        return false;
    }
    WSAPOLLFD descriptor{};
    descriptor.fd = handle_;
    descriptor.events = POLLOUT;
    const int result = ::WSAPoll(&descriptor, 1, timeoutMs);
    if (result < 0) {
        return false;
    }
    return result > 0 && (descriptor.revents & (POLLOUT | POLLHUP | POLLERR)) != 0;
}

Result<size_t> TcpSocket::sendBlocking(std::span<const uint8_t> data, int timeoutMs) {
    if (handle_ == kInvalidSocket) {
        return Error(ErrorCode::SOCKET_CLOSED, "send on a closed socket");
    }
    if (data.empty()) {
        return static_cast<size_t>(0);
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    size_t written = 0;
    while (written < data.size()) {
        const int result = ::send(static_cast<SOCKET>(handle_),
                                  reinterpret_cast<const char*>(data.data() + written),
                                  static_cast<int>(data.size() - written), LUM_SEND_FLAGS);
        if (result > 0) {
            written += static_cast<size_t>(result);
            accountSent(static_cast<size_t>(result));
            continue;
        }
        if (result == 0) {
            return written;
        }
        const int code = WSAGetLastError();
        if (code == WSAEINTR || code == WSAEWOULDBLOCK) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       deadline - std::chrono::steady_clock::now())
                                       .count();
            if (remaining <= 0) {
                return Error(ErrorCode::SOCKET_TIMEOUT, "timed out while writing");
            }
            if (!waitWritable(static_cast<int>(remaining))) {
                return Error(ErrorCode::SOCKET_TIMEOUT, "timed out while writing");
            }
            continue;
        }
        const auto error = Error(ErrorCode::SOCKET_CLOSED,
                                 "send failed (WSA code " + std::to_string(code) + ')');
        fail(error);
        return error;
    }
    return written;
}

Result<size_t> TcpSocket::receiveBlocking(std::span<uint8_t> buffer, int timeoutMs) {
    if (handle_ == kInvalidSocket) {
        return Error(ErrorCode::SOCKET_CLOSED, "receive on a closed socket");
    }
    if (buffer.empty()) {
        return static_cast<size_t>(0);
    }
    if (!waitReadable(timeoutMs)) {
        return Error(ErrorCode::SOCKET_TIMEOUT, "timed out waiting for data");
    }
    const int result = ::recv(static_cast<SOCKET>(handle_), reinterpret_cast<char*>(buffer.data()),
                              static_cast<int>(buffer.size()), 0);
    if (result < 0) {
        const int code = WSAGetLastError();
        if (code == WSAEWOULDBLOCK) {
            return receiveBlocking(buffer, timeoutMs);
        }
        const auto error =
            Error(ErrorCode::SOCKET_CLOSED, "receive failed (WSA code " + std::to_string(code) + ')');
        fail(error);
        return error;
    }
    return static_cast<size_t>(result);
}

Result<size_t> TcpSocket::receive(std::span<uint8_t> buffer) {
    if (handle_ == kInvalidSocket) {
        return Error(ErrorCode::SOCKET_CLOSED, "receive on a closed socket");
    }
    if (buffer.empty()) {
        return static_cast<size_t>(0);
    }
    const int result = ::recv(static_cast<SOCKET>(handle_), reinterpret_cast<char*>(buffer.data()),
                              static_cast<int>(buffer.size()), 0);
    if (result < 0) {
        const int code = WSAGetLastError();
        if (code == WSAEWOULDBLOCK) {
            return static_cast<size_t>(0);
        }
        const auto error =
            Error(ErrorCode::SOCKET_CLOSED, "receive failed (WSA code " + std::to_string(code) + ')');
        fail(error);
        return error;
    }
    if (result == 0) {
        // Clean EOF. Keep the handle so the reactor can flush pending writes.
        state_.store(SocketState::Closed);
        return static_cast<size_t>(0);
    }
    accountReceived(static_cast<size_t>(result));
    return static_cast<size_t>(result);
}

bool TcpSocket::readable() const { return waitReadable(0); }

bool TcpSocket::writable() const { return waitWritable(0); }

Result<TcpSocketPtr> TcpSocket::accept() {
    if (handle_ == kInvalidSocket) {
        return Error(ErrorCode::SOCKET_CLOSED, "accept on a closed listener");
    }
    const SOCKET accepted = ::accept(static_cast<SOCKET>(handle_), nullptr, nullptr);
    if (accepted == INVALID_SOCKET) {
        return static_cast<TcpSocketPtr>(nullptr);
    }

    auto client = std::make_unique<TcpSocket>();
    client->handle_ = static_cast<NativeSocket>(accepted);
    client->state_.store(SocketState::Connected);
    if (!setNonBlocking(client->handle_)) {
        client->close();
        return errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::SOCKET_CREATE_FAILED, "cannot enable non blocking mode");
    }
    SocketOptions defaults;
    applyOptions(defaults);
    return client;
}

Status TcpSocket::listen(std::string_view bindAddress, uint16_t port, int backlog) {
    Status init = initializeNetworking();
    if (!init.isOk()) {
        return init.error();
    }
    close();

    const NativeSocket handle = static_cast<NativeSocket>(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (handle == kInvalidSocket) {
        return errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::SOCKET_CREATE_FAILED, "cannot create listener socket");
    }
    handle_ = static_cast<NativeSocket>(handle);
    if (!setNonBlocking(handle_)) {
        const auto error = errnoToStatus(LUM_LAST_SOCKET_ERROR, ErrorCode::PROXY_LISTEN_FAILED, "cannot enable non blocking");
        close();
        return error;
    }
    Status status = bindAndListen(handle_, bindAddress, port, backlog);
    if (!status.isOk()) {
        lastError_ = status.error().toString();
        close();
        return status;
    }
    state_.store(SocketState::Connected);
    return Status::ok();
}

std::string TcpSocket::peerDescription() const {
    if (handle_ == kInvalidSocket) {
        return "disconnected";
    }
    sockaddr_storage storage{};
    socket_length_type length = sizeof(storage);
    if (::getpeername(LUM_SOCKET_HANDLE(handle_), reinterpret_cast<sockaddr*>(&storage), &length) != 0) {
        return endpoint_.valid() ? endpoint_.toString() : "unknown";
    }
    char buffer[INET6_ADDRSTRLEN] = {};
    uint16_t port = 0;
    if (storage.ss_family == AF_INET) {
        const auto* v4 = reinterpret_cast<sockaddr_in*>(&storage);
        ::inet_ntop(AF_INET, &v4->sin_addr, buffer, sizeof(buffer));
        port = ntohs(v4->sin_port);
    } else {
        const auto* v6 = reinterpret_cast<sockaddr_in6*>(&storage);
        ::inet_ntop(AF_INET6, &v6->sin6_addr, buffer, sizeof(buffer));
        port = ntohs(v6->sin6_port);
    }
    return std::string(buffer) + ':' + std::to_string(port);
}

uint16_t TcpSocket::localPort() const {
    if (handle_ == kInvalidSocket) {
        return 0;
    }
    sockaddr_storage storage{};
    socket_length_type length = sizeof(storage);
    if (::getsockname(LUM_SOCKET_HANDLE(handle_), reinterpret_cast<sockaddr*>(&storage), &length) != 0) {
        return 0;
    }
    if (storage.ss_family == AF_INET) {
        return ntohs(reinterpret_cast<sockaddr_in*>(&storage)->sin_port);
    }
    return ntohs(reinterpret_cast<sockaddr_in6*>(&storage)->sin6_port);
}

} // namespace zephyr::net
