#pragma once

// Wraps EnetSocket and emits typed events on state changes and packet arrival.
//
// Owns the dispatcher and socket; intercepts connect, disconnect, packet
// receive and extended receive. Useful for debugging, scripting, and test
// fixtures that need to observe network flow without callbacks.
//
// Example:
//   ENetEventWrapper wrapper;
//   wrapper.on(ENetEventType::PacketReceived, [](const ENetEvent& e) {
//       auto* pkt = dynamic_cast<const ENetPacketEvent*>(&e);
//       fprintf(stderr, "Got packet %u\n", pkt->packet.netId());
//   });
//   wrapper.connect(...);

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "Network/ENetEventDispatcher.hpp"
#include "Network/EnetSocket.hpp"
#include "Protocol/GamePacket.hpp"

namespace zephyr::net {

class ENetEventWrapper {
public:
    ENetEventWrapper();
    ~ENetEventWrapper() = default;

    ENetEventWrapper(const ENetEventWrapper&) = delete;
    ENetEventWrapper& operator=(const ENetEventWrapper&) = delete;

    // Register handler for event type. Stored in the dispatcher, ordered by
    // priority and removable via the returned stable id.
    ENetEventDispatcher::Handle on(ENetEventType type,
                                    ENetEventDispatcher::Callback handler,
                                    int8_t priority = Priority::Normal) {
        return dispatcher_.on(type, std::move(handler), priority);
    }

    bool off(ENetEventType type, ENetEventDispatcher::Handle handle) {
        return dispatcher_.off(type, handle);
    }

    // Direct access to the dispatcher, for ScopedENetListener and advanced use.
    ENetEventDispatcher& dispatcher() { return dispatcher_; }
    const ENetEventDispatcher& dispatcher() const { return dispatcher_; }

    // Lifecycle - delegates to wrapped socket.
    Status connect(const Endpoint& endpoint, const SocketOptions& options = {});
    void setSocks5Proxy(std::optional<Socks5Options> proxy) {
        socket_.setSocks5Proxy(std::move(proxy));
    }
    void close();

    /// Crash-path only: see EnetSocket::disconnectNow. No events are emitted.
    void disconnectNow() { socket_.disconnectNow(); }

    // Send - delegates and emits PacketSent if successful.
    Result<size_t> send(std::span<const uint8_t> data);
    core::Status sendPacket(const protocol::GamePacket& packet);

    // Receive - delegates, parses GamePacket, emits PacketReceived.
    Result<size_t> receive(std::span<uint8_t> buffer);

    // Extended payload (range coded) on channel 1.
    void sendExtended(std::span<const uint8_t> data, uint32_t channel = 0);
    std::vector<uint8_t> lastExtended() const;

    // Pump the socket and emit events for state changes.
    // Call from network thread or reactor timer.
    void service();
    [[nodiscard]] std::optional<protocol::GamePacket> receivePacket();

    // Reactor attachment (delegates to socket).
    void attach(Reactor* reactor) { socket_.attach(reactor); }
    void detach() { socket_.detach(); }

    // Query state.
    SocketState state() const { return socket_.state(); }
    bool connected() const { return socket_.connected(); }
    uint32_t peerRttMs() const noexcept { return socket_.peerRttMs(); }
    std::string peerDescription() const { return socket_.peerDescription(); }
    std::string lastError() const { return socket_.lastError(); }

    // Raw socket access for special cases.
    EnetSocket& underlying() { return socket_; }
    const EnetSocket& underlying() const { return socket_; }

    void setBandwidth(uint32_t incomingKbps, uint32_t outgoingKbps) {
        socket_.setBandwidth(incomingKbps, outgoingKbps);
    }

private:
    EnetSocket socket_;
    ENetEventDispatcher dispatcher_;

    // ENet preserves datagram boundaries, but the socket's receive queue
    // concatenates whatever datagrams arrived, so parse with the incremental
    // de-framer rather than assuming one receive() is exactly one frame.
    protocol::GamePacket::Deframer deframer_;

    SocketState lastSeenState_ = SocketState::Closed;
    bool lastConnectEmitted_ = false;

    // Helpers to emit typed events.
    void emitConnectionEvent(ENetEventType type, std::string detail = {});
    void emitPacketEvent(ENetEventType type, const protocol::GamePacket& packet);
    void emitExtendedEvent(std::vector<uint8_t> data);
};

} // namespace zephyr::net
