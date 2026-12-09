#pragma once

// Non blocking TCP socket.

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Network/NetworkUtils.hpp"
#include "Network/Socket.hpp"

namespace zephyr::net {

class TcpSocket final : public Socket {
public:
    TcpSocket() = default;
    ~TcpSocket() override;

    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;

    /// Creates the handle without connecting, so a caller can bind or listen.
    static Result<std::unique_ptr<TcpSocket>> create();

    Status connect(const Endpoint& endpoint, const SocketOptions& options = {}) override;
    void close() override;

    Result<size_t> send(std::span<const uint8_t> data) override;
    Result<size_t> receive(std::span<uint8_t> buffer) override;

    /// Writes every byte, waiting for writability instead of giving up when
    /// the kernel buffer is momentarily full.
    Result<size_t> sendBlocking(std::span<const uint8_t> data, int timeoutMs) override;

    /// Waits for data instead of reporting EAGAIN as end of stream. Returns 0
    /// only on a real peer close, and SOCKET_TIMEOUT when nothing arrived.
    Result<size_t> receiveBlocking(std::span<uint8_t> buffer, int timeoutMs) override;

    /// Blocking accept of a pending connection. Returns null when nothing is
    /// queued; never blocks.
    Result<std::unique_ptr<TcpSocket>> accept();

    /// Waits until the socket becomes readable or the timeout expires.
    [[nodiscard]] bool waitReadable(int timeoutMs) const;

    /// Waits until the socket becomes writable or the timeout expires.
    [[nodiscard]] bool waitWritable(int timeoutMs) const;

    /// Binds and starts listening. backlog of 0 selects the system default.
    Status listen(std::string_view bindAddress, uint16_t port, int backlog = 128);

    [[nodiscard]] bool readable() const override;
    [[nodiscard]] bool writable() const override;
    [[nodiscard]] SocketState state() const override { return state_.load(); }
    [[nodiscard]] bool connected() const override { return state_.load() == SocketState::Connected; }
    [[nodiscard]] NativeSocket nativeHandle() const override { return handle_; }
    [[nodiscard]] std::string peerDescription() const override;
    [[nodiscard]] std::string lastError() const override { return lastError_; }
    [[nodiscard]] uint16_t localPort() const;
    [[nodiscard]] const Endpoint& endpoint() const noexcept { return endpoint_; }

    /// Half close so the peer observes EOF while we can still send.
    void shutdownSend();
    /// Returns true once the peer sent FIN.
    [[nodiscard]] bool peerClosed() const;

    /// Completes a non blocking connect once the socket reports writability.
    /// Returns SOCKET_TIMEOUT when the deadline passed, or the connect error.
    Status finishConnect();

    /// connect() plus a wait for the handshake. Use from thread based callers
    /// (proxy, HTTP client, bot login); connect() alone only starts it.
    Status connectBlocking(const Endpoint& endpoint, const SocketOptions& options = {});

private:
    /// Runs one full blocking handshake against a single resolved address.
    /// Returns "no address was reachable" style errors so the caller can try
    /// the next candidate.
    Status connectToAddress(const ResolvedAddress& address, const Endpoint& endpoint,
                            const SocketOptions& options, std::chrono::steady_clock::time_point deadline);

    Status applyOptions(const SocketOptions& options);
    void fail(const Error& error);

    NativeSocket handle_ = kInvalidSocket;
    std::atomic<SocketState> state_{SocketState::Closed};
    Endpoint endpoint_;
    std::string lastError_;
    std::chrono::steady_clock::time_point connectStarted_{};
    uint32_t connectTimeoutMs_ = 10000;
    SocketOptions options_{};
};

using TcpSocketPtr = std::unique_ptr<TcpSocket>;

} // namespace zephyr::net
