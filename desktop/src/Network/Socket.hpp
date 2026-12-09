#pragma once

// Socket abstraction shared by TCP, TLS and ENet connections.
//
// The interface is intentionally small: connect, send, receive, readiness and
// close. Every implementation must be usable from a non blocking event loop.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "Core/Error.hpp"
#include "Network/NetworkUtils.hpp"

namespace zephyr::net {

enum class SocketState : uint8_t {
    Closed = 0,
    Connecting,
    Connected,
    Failed,
};

const char* toString(SocketState state) noexcept;

struct SocketOptions {
    bool tcpNoDelay = true;
    bool keepAlive = true;
    int receiveBufferBytes = 256 * 1024;
    int sendBufferBytes = 256 * 1024;
    uint32_t connectTimeoutMs = 10000;
    uint32_t readTimeoutMs = 15000;
    bool ignoreHostsFile = false;
};

class Socket {
public:
    virtual ~Socket() = default;

    virtual Status connect(const Endpoint& endpoint, const SocketOptions& options = {}) = 0;
    virtual void close() = 0;

    /// Non blocking send. Returns the number of bytes accepted by the kernel.
    virtual Result<size_t> send(std::span<const uint8_t> data) = 0;

    /// Non blocking receive. An empty result with isOk() means "no data yet".
    virtual Result<size_t> receive(std::span<uint8_t> buffer) = 0;

    /// Blocking send for thread based pumps: writes everything it is given and
    /// only reports 0 bytes on a real peer close, never on EAGAIN.
    virtual Result<size_t> sendBlocking(std::span<const uint8_t> data, int timeoutMs) = 0;

    /// Blocking receive used by thread based pumps: waits for data and only
    /// reports 0 bytes on a real peer close, never on EAGAIN.
    virtual Result<size_t> receiveBlocking(std::span<uint8_t> buffer, int timeoutMs) = 0;

    /// True when the socket has data (or a pending error) available.
    [[nodiscard]] virtual bool readable() const = 0;
    [[nodiscard]] virtual bool writable() const = 0;

    [[nodiscard]] virtual SocketState state() const = 0;
    [[nodiscard]] virtual bool connected() const = 0;
    [[nodiscard]] virtual NativeSocket nativeHandle() const = 0;
    [[nodiscard]] virtual std::string peerDescription() const = 0;
    [[nodiscard]] virtual std::string lastError() const = 0;

    [[nodiscard]] uint64_t bytesSent() const noexcept { return bytesSent_; }
    [[nodiscard]] uint64_t bytesReceived() const noexcept { return bytesReceived_; }
    void resetCounters() noexcept {
        bytesSent_ = 0;
        bytesReceived_ = 0;
    }

protected:
    void accountSent(size_t bytes) noexcept { bytesSent_ += bytes; }
    void accountReceived(size_t bytes) noexcept { bytesReceived_ += bytes; }

private:
    uint64_t bytesSent_ = 0;
    uint64_t bytesReceived_ = 0;
};

} // namespace zephyr::net
