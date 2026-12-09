#include "Network/EnetSocket.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <deque>

#include <enet/enet.h>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

#include "Core/Logger.hpp"

namespace zephyr::net {

namespace {
constexpr const char* kSubsystem = "net.enet";

int globalInitCount = 0;
std::mutex g_enetMutex;

void acquireEnet() {
    std::lock_guard lock(g_enetMutex);
    if (globalInitCount == 0) {
        if (enet_initialize() != 0) {
            LUM_ERROR(kSubsystem, "enet_initialize() failed");
        }
    }
    ++globalInitCount;
}

void releaseEnet() {
    std::lock_guard lock(g_enetMutex);
    if (globalInitCount > 0) {
        --globalInitCount;
        if (globalInitCount == 0) {
            enet_deinitialize();
        }
    }
}

} // namespace

struct EnetSocket::Impl {
    ENetHost* host = nullptr;
    ENetPeer* peer = nullptr;
    std::deque<enet_uint8> outgoing;
};

EnetSocket::EnetSocket() : impl_(std::make_unique<Impl>()) {
    acquireEnet();
}

EnetSocket::~EnetSocket() {
    close();
    releaseEnet();
}

void EnetSocket::setBandwidth(uint32_t incomingKbps, uint32_t outgoingKbps) {
    if (impl_->host != nullptr) {
        enet_host_bandwidth_limit(impl_->host, incomingKbps, outgoingKbps);
    }
}

uint64_t EnetSocket::transportPacketsSent() const noexcept {
    return impl_->host != nullptr ? impl_->host->totalSentPackets : 0;
}

uint64_t EnetSocket::transportPacketsReceived() const noexcept {
    return impl_->host != nullptr ? impl_->host->totalReceivedPackets : 0;
}

uint64_t EnetSocket::transportBytesSent() const noexcept {
    return impl_->host != nullptr ? impl_->host->totalSentData : 0;
}

uint32_t EnetSocket::peerRttMs() const noexcept {
    return impl_->peer != nullptr ? impl_->peer->roundTripTime : 0;
}

Status EnetSocket::connect(const Endpoint& endpoint, const SocketOptions& options) {
    close();
    options_.connectTimeoutMs = options.connectTimeoutMs == 0 ? 10000 : options.connectTimeoutMs;

    // enet_host_create(address, peerCount, channelLimit, incomingBandwidth,
    // outgoingBandwidth). The second and third arguments are *counts*, not byte
    // sizes: passing the socket buffer sizes here asked for 262144 peers, which
    // is above ENET_PROTOCOL_MAXIMUM_PEER_ID (0xFFF), so the call returned NULL
    // every time and the bot never got as far as the network.
    //
    // One peer and two channels, which is what the game client and GrowNest
    // both use. Bandwidth 0 means unlimited, which is also what a game server
    // expects from a client that is not rate limiting itself.
    impl_->host = enet_host_create(nullptr, 1, 2, 0, 0);
    if (impl_->host == nullptr) {
        lastError_ = "cannot create an ENet host";
        return Error(ErrorCode::ENET_INIT_FAILED, lastError_);
    }

    // The three settings the game's own ENet is configured with, in the order
    // GTProxy's client host uses them (GTProxy/src/network/client.cpp:26-39).
    // A host left at vanilla defaults is not a slower connect, it is no connect
    // at all: the server verifies the trailing enet_crc32 of every datagram and
    // parses the header as ENetNewProtocolHeader (integrity[3] + peerID +
    // sentTime, 10 bytes once the sent time is present, 8 without it), so a
    // vanilla packet is dropped without a reply and the socket just times out.
    // Mori (bot/core.rs:537-541) and GrowNest set the same three. The
    // usingNewPacketForServer sibling is left at the 0 memset gave it: it
    // describes how to parse an *incoming* header from a client, and this host
    // never accepts a connection. It also has to stay 0 because the game
    // server answers with the four byte header (GTProxy's Server only sets
    // usingNewPacketForServer), so this side has to keep reading that shape.
    if (enet_host_compress_with_range_coder(impl_->host) != 0) {
        lastError_ = "the range coder could not be installed on the ENet host";
        close();
        return Error(ErrorCode::ENET_INIT_FAILED, lastError_);
    }
    impl_->host->checksum = enet_crc32;
    impl_->host->usingNewPacket = 1;

    // The buffer options are socket options, not host constructor arguments.
    // ENet sets defaults of its own in enet_host_create; this is where the
    // configured values actually get applied. The API takes a plain int, and the
    // defaults are 32 MiB, so they are clamped rather than truncated.
    constexpr size_t kMaxSocketBuffer = 1u * 1024u * 1024u;
    const auto clampBuffer = [](size_t value) {
        return static_cast<int>(value > kMaxSocketBuffer ? kMaxSocketBuffer : value);
    };
    enet_socket_set_option(impl_->host->socket, ENET_SOCKOPT_RCVBUF,
                           clampBuffer(options_.receiveBufferBytes));
    enet_socket_set_option(impl_->host->socket, ENET_SOCKOPT_SNDBUF,
                           clampBuffer(options_.sendBufferBytes));

    ENetAddress address{};
    address.port = endpoint.port;
    if (::inet_pton(AF_INET, endpoint.host.c_str(), &address.host) != 1) {
        // For proxied hostnames ENet uses a synthetic peer address; the real
        // hostname travels only in the SOCKS UDP envelope to the proxy.
        if (proxyOptions_) {
            if (endpoint.host.empty() || endpoint.host.size() > 255 ||
                endpoint.host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos) {
                lastError_ = "invalid SOCKS5 game server hostname";
                close();
                return Error(ErrorCode::SOCKS5_FAILED, lastError_);
            }
            address.host = ENET_HOST_TO_NET_32(0x7f000001);
        } else {
        Result<std::vector<ResolvedAddress>> resolved = resolve(endpoint.host, endpoint.port,
                                                                 options.ignoreHostsFile);
        if (resolved.hasError()) {
            lastError_ = resolved.error().toString();
            close();
            return resolved.error();
        }
        for (const auto& candidate : resolved.value()) {
            if (candidate.family == "ipv4") {
                ::inet_pton(AF_INET, candidate.address.c_str(), &address.host);
                break;
            }
        }
        }
    }
    if (address.host == 0) {
        lastError_ = "the game server has no IPv4 address";
        close();
        return Error(ErrorCode::ENET_CONNECT_FAILED, lastError_);
    }

    if (proxyOptions_) {
        if (!association_.startAssociation(*proxyOptions_)) {
            lastError_ = "the SOCKS5 UDP association failed: " + association_.lastError();
            close();
            return Error(ErrorCode::SOCKS5_FAILED, lastError_);
        }
        const Endpoint relay = association_.proxyRelayEndpoint();
        ENetAddress relayAddress{};
        relayAddress.port = relay.port;
        if (::inet_pton(AF_INET, relay.host.c_str(), &relayAddress.host) != 1 || relay.port == 0) {
            lastError_ = "the SOCKS5 UDP relay has no usable IPv4 endpoint";
            close();
            return Error(ErrorCode::SOCKS5_FAILED, lastError_);
        }
        enet_host_set_socks5_udp(impl_->host, &relayAddress, &address);
        in_addr numericTarget{};
        if (::inet_pton(AF_INET, endpoint.host.c_str(), &numericTarget) != 1) {
            if (enet_host_set_socks5_domain(impl_->host, endpoint.host.data(), endpoint.host.size()) != 0) {
                lastError_ = "invalid SOCKS5 game server hostname"; close();
                return Error(ErrorCode::SOCKS5_FAILED, lastError_);
            }
            impl_->host->mtu -= static_cast<enet_uint32>(7 + endpoint.host.size());
        } else impl_->host->mtu -= 10;
    }

    impl_->peer = enet_host_connect(impl_->host, &address, 2, 0);
    if (impl_->peer == nullptr) {
        lastError_ = "no available ENet peers";
        close();
        return Error(ErrorCode::ENET_CONNECT_FAILED, lastError_);
    }

    peer_ = endpoint.toString();
    state_ = SocketState::Connecting;
    return Status::ok();
}

void EnetSocket::disconnectNow() {
    if (impl_->host == nullptr || impl_->peer == nullptr) {
        return;
    }
    // `enet_peer_disconnect_now` queues a DISCONNECT and resets the peer without
    // waiting for an acknowledgement; the flush is what actually puts it on the
    // wire, because nothing services this host on the crash path.
    enet_peer_disconnect_now(impl_->peer, 0);
    enet_host_flush(impl_->host);
    impl_->peer = nullptr;
    state_ = SocketState::Closed;
}

void EnetSocket::close() {
    detach();
    if (impl_->peer != nullptr) {
        // Tell the server before the host goes away. enet_peer_reset (what this
        // used to do) closes without a DISCONNECT, so a Stop in the app left the
        // bot looking online on the server until its own timeout expired.
        disconnectNow();
    }
    if (impl_->host != nullptr) {
        enet_host_destroy(impl_->host);
        impl_->host = nullptr;
    }
    association_.stop();
    receiveQueue_.clear();
    receiveOffset_ = 0;
    state_ = SocketState::Closed;
}

void EnetSocket::attach(Reactor* reactor) {
    detach();
    reactor_ = reactor;
    if (reactor_ == nullptr) {
        return;
    }
    serviceTimer_ = reactor_->addNamedTimer("enet", options_.serviceIntervalMs, options_.serviceIntervalMs,
                                            [this] { service(); });
}

void EnetSocket::detach() {
    if (reactor_ != nullptr && serviceTimer_ != 0) {
        reactor_->cancelTimer(serviceTimer_);
    }
    reactor_ = nullptr;
    serviceTimer_ = 0;
}

void EnetSocket::service() {
    if (impl_->host == nullptr) {
        return;
    }
    if (proxyOptions_ && !association_.associationAlive()) {
        close();
        state_ = SocketState::Failed;
        lastError_ = "SOCKS5 UDP association control connection closed";
        return;
    }

    ENetEvent event;
    int serviced = 0;
    while ((serviced = enet_host_service(impl_->host, &event, 0)) > 0) {
        switch (event.type) {
        case ENET_EVENT_TYPE_CONNECT: {
            impl_->peer = event.peer;
            peer_ = std::to_string(event.peer->address.host) + ':' +
                    std::to_string(event.peer->address.port);
            state_ = SocketState::Connected;
            connectAttempts_ = 0;
            LUM_INFO(kSubsystem, "ENet connected to %s", peer_.c_str());
            break;
        }
        case ENET_EVENT_TYPE_RECEIVE: {
            std::vector<uint8_t> payload(event.packet->data,
                                         event.packet->data + event.packet->dataLength);
            if (event.packet->flags & ENET_PACKET_FLAG_RELIABLE) {
                enet_packet_destroy(event.packet);
            } else {
                enet_packet_destroy(event.packet); // unsequenced packets need an explicit destroy
            }
            if (event.channelID == 1) {
                lastExtended_ = std::move(payload);
            } else {
                if (!payload.empty()) receiveQueue_.push_back(std::move(payload));
            }
            break;
        }
        case ENET_EVENT_TYPE_DISCONNECT:
            impl_->peer = nullptr;
            state_ = SocketState::Closed;
            lastError_ = "ENet peer disconnected";
            // Logged rather than stored silently: every login failure reaches
            // this point and "ENet peer disconnected" with no log line made it
            // impossible to tell a refused logon from a dropped socket.
            LUM_WARN(kSubsystem, "ENet peer %s disconnected", peer_.c_str());
            enet_peer_reset(event.peer);
            break;
        default:
            break;
        }
    }

    if (state_ == SocketState::Connecting) {
        ++connectAttempts_;
        if (connectAttempts_ * options_.serviceIntervalMs > options_.connectTimeoutMs) {
            lastError_ = "ENet connect timed out";
            state_ = SocketState::Failed;
        }
    }
}

Result<size_t> EnetSocket::send(std::span<const uint8_t> data) {
    if (impl_->peer == nullptr) {
        return Error(ErrorCode::ENET_NOT_CONNECTED, "ENet peer is not connected");
    }
    if (data.empty()) {
        return static_cast<size_t>(0);
    }
    ENetPacket* packet =
        enet_packet_create(data.data(), data.size(), ENET_PACKET_FLAG_RELIABLE);
    if (packet == nullptr) {
        return Error(ErrorCode::ENET_INIT_FAILED, "cannot allocate an ENet packet");
    }
    if (enet_peer_send(impl_->peer, 0, packet) < 0) {
        enet_packet_destroy(packet);
        return Error(ErrorCode::ENET_INIT_FAILED, "ENet refused the packet (peer is not ready)");
    }
    accountSent(data.size());
    return data.size();
}

void EnetSocket::sendExtended(std::span<const uint8_t> data, uint32_t channel) {
    if (impl_->peer == nullptr) {
        return;
    }
    ENetPacket* packet = enet_packet_create(data.data(), data.size(), ENET_PACKET_FLAG_RELIABLE);
    if (packet == nullptr) {
        return;
    }
    if (enet_peer_send(impl_->peer, static_cast<enet_uint8>(channel), packet) < 0) {
        enet_packet_destroy(packet);
    }
}

Result<size_t> EnetSocket::receive(std::span<uint8_t> buffer) {
    size_t copied = 0;
    while (copied < buffer.size() && !receiveQueue_.empty()) {
        const auto& packet = receiveQueue_.front();
        const size_t count = std::min(buffer.size() - copied, packet.size() - receiveOffset_);
        std::memcpy(buffer.data() + copied, packet.data() + receiveOffset_, count);
        copied += count;
        receiveOffset_ += count;
        if (receiveOffset_ == packet.size()) {
            receiveQueue_.pop_front();
            receiveOffset_ = 0;
        }
    }
    accountReceived(copied);
    return copied;
}

std::vector<uint8_t> EnetSocket::takePacket() {
    if (receiveQueue_.empty()) return {};
    auto packet = std::move(receiveQueue_.front());
    receiveQueue_.pop_front();
    if (receiveOffset_ != 0) {
        packet.erase(packet.begin(), packet.begin() + static_cast<ptrdiff_t>(receiveOffset_));
        receiveOffset_ = 0;
    }
    accountReceived(packet.size());
    return packet;
}

Result<size_t> EnetSocket::sendBlocking(std::span<const uint8_t> data, int timeoutMs) {
    static_cast<void>(timeoutMs);
    return send(data);
}

Result<size_t> EnetSocket::receiveBlocking(std::span<uint8_t> buffer, int timeoutMs) {
    static_cast<void>(timeoutMs);
    return receive(buffer);
}

bool EnetSocket::readable() const { return !receiveQueue_.empty(); }
bool EnetSocket::writable() const { return impl_->peer != nullptr; }

std::vector<uint8_t> EnetSocket::takeExtended() {
    std::vector<uint8_t> out;
    out.swap(lastExtended_);
    return out;
}

} // namespace zephyr::net
