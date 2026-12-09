#pragma once

// ENet transport for the game server connection.
//
// ENet is polled, not event driven, so the socket registers a short reactor
// timer that calls service(). That keeps the whole bot network loop on the same
// Reactor as the TCP login socket.

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <mutex>

#include "Network/Reactor.hpp"
#include "Network/Socket.hpp"
#include "Network/Socks5UdpRelay.hpp"

namespace zephyr::net {

struct EnetOptions {
    uint32_t connectTimeoutMs = 10000;
    uint32_t serviceIntervalMs = 5;
    size_t receiveBufferBytes = 32u * 1024u * 1024u;
    size_t sendBufferBytes = 32u * 1024u * 1024u;
    size_t maxPacketSize = 16u * 1024u * 1024u;
    bool useCompression = true;
};

class EnetSocket final : public Socket {
public:
    EnetSocket();
    ~EnetSocket() override;

    EnetSocket(const EnetSocket&) = delete;
    EnetSocket& operator=(const EnetSocket&) = delete;

    Status connect(const Endpoint& endpoint, const SocketOptions& options = {}) override;
    void setSocks5Proxy(std::optional<Socks5Options> proxy) { proxyOptions_ = std::move(proxy); }
    void close() override;

    Result<size_t> send(std::span<const uint8_t> data) override;
    Result<size_t> receive(std::span<uint8_t> buffer) override;

    /// ENet delivers whole datagrams through the reactor, so there is no
    /// stream to block on: the non blocking receive is the whole answer.
    Result<size_t> receiveBlocking(std::span<uint8_t> buffer, int timeoutMs) override;

    /// Datagrams are copied straight into the send buffer, so there is nothing
    /// to wait for.
    Result<size_t> sendBlocking(std::span<const uint8_t> data, int timeoutMs) override;

    /// Pulls completed packets out of the receive queue.
    [[nodiscard]] bool readable() const override;
    [[nodiscard]] bool writable() const override;

    [[nodiscard]] SocketState state() const override { return state_; }
    [[nodiscard]] bool connected() const override { return state_ == SocketState::Connected; }
    [[nodiscard]] NativeSocket nativeHandle() const override { return kInvalidSocket; }
    [[nodiscard]] std::string peerDescription() const override { return peer_; }
    [[nodiscard]] std::string lastError() const override { return lastError_; }
    [[nodiscard]] uint64_t transportPacketsSent() const noexcept;
    [[nodiscard]] uint64_t transportPacketsReceived() const noexcept;
    [[nodiscard]] uint64_t transportBytesSent() const noexcept;

    /// Mean ENet round trip in ms for the game peer (enet.h roundTripTime);
    /// 0 = no ack yet, i.e. not measured. Read on the reactor/pump thread only
    /// (the same thread that runs service()), never from Bot::tick/UI.
    [[nodiscard]] uint32_t peerRttMs() const noexcept;

    /// Attaches the socket to a reactor; service() is then driven automatically.
    void attach(Reactor* reactor);
    void detach();

    /// Pumps the ENet host. Called by the reactor timer, or manually in tests.
    void service();

    /// Last-resort disconnect: tells the peer (ENet DISCONNECT command) and
    /// flushes it onto the wire, then forgets the peer. This exists for the
    /// crash path: with nothing sent, the server keeps the session until its own
    /// timeout expires. Best effort and deliberately not thread safe with
    /// service() -- losing that race in a dying process is better than leaving
    /// every bot visibly online for a minute after the app is gone.
    void disconnectNow();

    /// Bandwidth parameters used when the connection is created.
    void setBandwidth(uint32_t incomingKbps, uint32_t outgoingKbps);

    /// Range coded "extended" payload support, used by the world transfer.
    void sendExtended(std::span<const uint8_t> data, uint32_t channel = 0);
    [[nodiscard]] std::vector<uint8_t> lastExtended() const { return lastExtended_; }

    /// Returns the most recent channel 1 payload and clears it, so a consumer
    /// (the event wrapper) observes each payload exactly once instead of on
    /// every service tick.
    [[nodiscard]] std::vector<uint8_t> takeExtended();

    /// Takes one complete channel-zero ENet message.
    [[nodiscard]] std::vector<uint8_t> takePacket();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    SocketState state_ = SocketState::Closed;
    EnetOptions options_{};
    std::string peer_;
    std::string lastError_;
    std::deque<std::vector<uint8_t>> receiveQueue_;
    size_t receiveOffset_ = 0;
    std::vector<uint8_t> lastExtended_;
    Reactor* reactor_ = nullptr;
    Reactor::TimerId serviceTimer_ = 0;
    uint32_t connectAttempts_ = 0;
    std::optional<Socks5Options> proxyOptions_;
    Socks5UdpRelay association_;
};

} // namespace zephyr::net
