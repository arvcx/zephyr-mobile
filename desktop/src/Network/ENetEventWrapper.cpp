#include "Network/ENetEventWrapper.hpp"

#include "Core/Logger.hpp"
#include "Protocol/GamePacket.hpp"

namespace zephyr::net {

namespace {
constexpr const char* kSubsystem = "net.enet.wrapper";
}

const char* toString(ENetEventType type) noexcept {
    switch (type) {
    case ENetEventType::Connecting: return "Connecting";
    case ENetEventType::Connected: return "Connected";
    case ENetEventType::Disconnecting: return "Disconnecting";
    case ENetEventType::Disconnected: return "Disconnected";
    case ENetEventType::ConnectionFailed: return "ConnectionFailed";
    case ENetEventType::ConnectionTimeout: return "ConnectionTimeout";
    case ENetEventType::PacketReceived: return "PacketReceived";
    case ENetEventType::PacketSent: return "PacketSent";
    case ENetEventType::ExtendedReceived: return "ExtendedReceived";
    }
    return "Unknown";
}

ENetEventWrapper::ENetEventWrapper() : lastSeenState_(socket_.state()) {}

Status ENetEventWrapper::connect(const Endpoint& endpoint, const SocketOptions& options) {
    close();
    lastSeenState_ = SocketState::Closed;
    lastConnectEmitted_ = false;

    Status result = socket_.connect(endpoint, options);
    if (!result.isOk()) {
        LUM_WARN(kSubsystem, "connect failed: %s", result.error().toString().c_str());
        emitConnectionEvent(ENetEventType::ConnectionFailed, result.error().toString());
        return result;
    }

    LUM_DEBUG(kSubsystem, "connecting to %s", endpoint.toString().c_str());
    emitConnectionEvent(ENetEventType::Connecting, endpoint.toString());
    return Status::ok();
}

void ENetEventWrapper::close() {
    if (socket_.connected() || socket_.state() == SocketState::Connecting) {
        LUM_DEBUG(kSubsystem, "closing connection to %s", socket_.peerDescription().c_str());
        emitConnectionEvent(ENetEventType::Disconnecting);
    }
    socket_.close();
    deframer_.clear();
    lastSeenState_ = SocketState::Closed;
    lastConnectEmitted_ = false;
}

Result<size_t> ENetEventWrapper::send(std::span<const uint8_t> data) {
    if (!socket_.connected()) {
        return Error(ErrorCode::ENET_NOT_CONNECTED, "socket not connected");
    }

    Result<size_t> result = socket_.send(data);
    if (result.hasError()) {
        LUM_WARN(kSubsystem, "send failed: %s", result.error().toString().c_str());
        return result;
    }

    LUM_DEBUG(kSubsystem, "sent %zu bytes", result.value());
    return result;
}

core::Status ENetEventWrapper::sendPacket(const protocol::GamePacket& packet) {
    auto serialized = packet.serialize();
    Result<size_t> result = send(serialized);
    if (result.hasError()) {
        return result.error();
    }
    emitPacketEvent(ENetEventType::PacketSent, packet);
    return Status::ok();
}

Result<size_t> ENetEventWrapper::receive(std::span<uint8_t> buffer) {
    Result<size_t> result = socket_.receive(buffer);
    if (result.hasError() || result.value() == 0) {
        return result;
    }

    // Feed the de-framer and emit one event per complete frame. A single
    // receive() may carry several concatenated datagrams, and a frame may be
    // split across calls, so the de-framer owns the boundary logic.
    deframer_.append(std::span<const uint8_t>(buffer.data(), result.value()));

    protocol::GamePacket packet;
    while (deframer_.next(packet)) {
        LUM_DEBUG(kSubsystem, "received packet netId=%u size=%zu",
                  static_cast<uint32_t>(packet.netId()), packet.size());
        emitPacketEvent(ENetEventType::PacketReceived, packet);
    }

    return result;
}

std::optional<protocol::GamePacket> ENetEventWrapper::receivePacket() {
    for (;;) {
        const auto frame = socket_.takePacket();
        if (frame.empty()) return std::nullopt;
        auto parsed = protocol::GamePacket::parse(frame);
        if (parsed.hasError()) continue;
        auto packet = std::move(parsed.value());
        emitPacketEvent(ENetEventType::PacketReceived, packet);
        return packet;
    }
}

void ENetEventWrapper::service() {
    socket_.service();

    // Detect state transitions and emit corresponding events.
    SocketState current = socket_.state();

    if (current != lastSeenState_) {
        switch (current) {
        case SocketState::Connected:
            if (!lastConnectEmitted_) {
                LUM_INFO(kSubsystem, "connected to %s", socket_.peerDescription().c_str());
                emitConnectionEvent(ENetEventType::Connected, socket_.peerDescription());
                lastConnectEmitted_ = true;
            }
            break;

        case SocketState::Failed:
            LUM_WARN(kSubsystem, "connection failed: %s", socket_.lastError().c_str());
            emitConnectionEvent(ENetEventType::ConnectionTimeout, socket_.lastError());
            break;

        case SocketState::Closed:
            if (lastConnectEmitted_) {
                LUM_INFO(kSubsystem, "disconnected from %s", socket_.peerDescription().c_str());
                emitConnectionEvent(ENetEventType::Disconnected, socket_.lastError());
            }
            lastConnectEmitted_ = false;
            break;

        case SocketState::Connecting:
            break;
        }

        lastSeenState_ = current;
    }

    // Check for extended payload (range coded) on channel 1. takeExtended
    // clears it, so each payload fires exactly once rather than every tick.
    auto extended = socket_.takeExtended();
    if (!extended.empty()) {
        LUM_DEBUG(kSubsystem, "extended payload received: %zu bytes", extended.size());
        emitExtendedEvent(std::move(extended));
    }
}

void ENetEventWrapper::sendExtended(std::span<const uint8_t> data, uint32_t channel) {
    socket_.sendExtended(data, channel);
}

std::vector<uint8_t> ENetEventWrapper::lastExtended() const {
    return socket_.lastExtended();
}

void ENetEventWrapper::emitConnectionEvent(ENetEventType type, std::string detail) {
    ENetConnectionEvent event(type, socket_.peerDescription(), std::move(detail));
    dispatcher_.dispatch(event);
}

void ENetEventWrapper::emitPacketEvent(ENetEventType type, const protocol::GamePacket& packet) {
    // Two dispatches per packet: the generic PacketReceived/PacketSent type,
    // and the per-message-type event so a listener can subscribe to one kind
    // (e.g. packetEventType(netid::ServerHello)) without filtering.
    ENetPacketEvent generic(type, packet);
    dispatcher_.dispatch(generic);

    ENetPacketEvent specific(packetEventType(packet.netId()), packet);
    dispatcher_.dispatch(specific);
}

void ENetEventWrapper::emitExtendedEvent(std::vector<uint8_t> data) {
    ENetExtendedEvent event(std::move(data));
    dispatcher_.dispatch(event);
}

} // namespace zephyr::net
