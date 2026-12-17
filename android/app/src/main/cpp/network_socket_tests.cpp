#include "Network/Socks5.hpp"
#include "Network/Socks5UdpRelay.hpp"
#include "Network/TcpSocket.hpp"
#include "Network/EnetSocket.hpp"
#include <enet/enet.h>
#include <chrono>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <poll.h>
#include <unistd.h>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
using namespace zephyr::net;
namespace {
bool readAll(int fd, void* dst, size_t n) {
    auto* p = static_cast<unsigned char*>(dst);
    while (n) { auto r = ::recv(fd, p, n, 0); if (r <= 0) return false; p += r; n -= static_cast<size_t>(r); }
    return true;
}
bool sendAll(int fd, const void* src, size_t n) {
    const auto* p = static_cast<const unsigned char*>(src);
    while (n) { auto r = ::send(fd, p, n, MSG_NOSIGNAL); if (r <= 0) return false; p += r; n -= static_cast<size_t>(r); }
    return true;
}
struct Server {
    int listener = -1; uint16_t port = 0; bool reject = false; std::atomic<bool> good{false}; std::thread worker;
    explicit Server(bool refuse) : reject(refuse) {
        listener = ::socket(AF_INET, SOCK_STREAM, 0); sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (listener < 0 || ::bind(listener, reinterpret_cast<sockaddr*>(&a), sizeof(a)) || ::listen(listener, 1)) return;
        socklen_t len = sizeof(a); if (::getsockname(listener, reinterpret_cast<sockaddr*>(&a), &len)) return; port = ntohs(a.sin_port);
        worker = std::thread([this] {
            int fd = ::accept(listener, nullptr, nullptr); if (fd < 0) return;
            timeval timeout{3, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            std::array<unsigned char, 4> hello{};
            bool ok = readAll(fd, hello.data(), hello.size()) && hello == std::array<unsigned char,4>{5,2,0,2};
            const unsigned char method[]{5,2}; ok = ok && sendAll(fd, method, sizeof(method));
            std::array<unsigned char, 8> auth{}; ok = ok && readAll(fd, auth.data(), auth.size()) && auth == std::array<unsigned char,8>{1,2,'u','s',3,'p','w','d'};
            const unsigned char authReply[]{1,static_cast<unsigned char>(reject ? 1 : 0)};
            ok = ok && sendAll(fd, authReply, sizeof(authReply));
            if (reject) { good = ok; ::close(fd); return; }
            std::array<unsigned char, 5> header{}; ok = ok && readAll(fd, header.data(), header.size()) && header == std::array<unsigned char,5>{5,1,0,3,12};
            std::array<unsigned char, 14> dest{}; ok = ok && readAll(fd, dest.data(), dest.size());
            ok = ok && std::memcmp(dest.data(), "example.test", 12) == 0 && dest[12] == 0x1f && dest[13] == 0x90;
            const unsigned char reply[]{5,0,0,1,127,0,0,1,0,1};
            for (auto c : reply) ok = ok && sendAll(fd, &c, 1);
            std::array<char, 4> payload{}; ok = ok && readAll(fd, payload.data(), payload.size()) && std::memcmp(payload.data(), "ping", 4) == 0;
            ok = ok && sendAll(fd, "pong", 4); good = ok; ::close(fd);
        });
    }
    ~Server() { if (listener >= 0) ::close(listener); if (worker.joinable()) worker.join(); }
};
bool runProxyTest(bool reject) {
    Server server(reject); if (!server.port) return false;
    Socks5Options options; options.host = "127.0.0.1"; options.port = server.port; options.username = "us"; options.password = "pwd"; options.timeoutMs = 3000;
    SocketOptions socketOptions; socketOptions.connectTimeoutMs = 3000;
    auto socket = connectViaSocks5({"example.test", 8080}, options, socketOptions);
    if (reject) { if (!socket.hasError()) return false; }
    else {
        if (socket.hasError()) { std::printf("proxy error: %s\n",socket.error().toString().c_str()); return false; }
        std::array<uint8_t,4> request{'p','i','n','g'}, reply{};
        if (socket.value()->sendBlocking(request, 2000).hasError()) return false;
        auto n = socket.value()->receiveBlocking(reply, 2000);
        if (n.hasError() || n.value() != 4 || reply != std::array<uint8_t,4>{'p','o','n','g'}) return false;
    }
    if (server.worker.joinable()) server.worker.join(); return server.good;
}
bool runUdpTest() {
    int tcp = ::socket(AF_INET, SOCK_STREAM, 0), udp = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (tcp < 0 || udp < 0) return false;
    sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(tcp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) || ::listen(tcp, 1) ||
        ::bind(udp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))) return false;
    socklen_t len = sizeof(addr); ::getsockname(tcp, reinterpret_cast<sockaddr*>(&addr), &len); const auto tcpPort = ntohs(addr.sin_port);
    ::getsockname(udp, reinterpret_cast<sockaddr*>(&addr), &len); const auto udpPort = ntohs(addr.sin_port);
    timeval timeout{3,0}; setsockopt(udp, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    std::atomic<bool> serverOk{false};
    std::thread server([&] {
        int client = ::accept(tcp, nullptr, nullptr); if (client < 0) return;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        std::array<unsigned char, 3> hello{}; bool ok = readAll(client, hello.data(), hello.size()) && hello == std::array<unsigned char,3>{5,1,0};
        const unsigned char method[]{5,0}; ok = ok && sendAll(client, method, sizeof(method));
        std::array<unsigned char,10> command{}; ok = ok && readAll(client, command.data(), command.size()) && command == std::array<unsigned char,10>{5,3,0,1,0,0,0,0,0,0};
        const unsigned char reply[]{5,0,0,1,127,0,0,1,static_cast<unsigned char>(udpPort >> 8), static_cast<unsigned char>(udpPort)};
        ok = ok && sendAll(client, reply, sizeof(reply));
        std::array<unsigned char, 128> packet{}; sockaddr_in sender{}; socklen_t senderLen = sizeof(sender);
        ssize_t n = ::recvfrom(udp, packet.data(), packet.size(), 0, reinterpret_cast<sockaddr*>(&sender), &senderLen);
        if (n == 0) n = ::recvfrom(udp, packet.data(), packet.size(), 0, reinterpret_cast<sockaddr*>(&sender), &senderLen);
        const std::array<unsigned char,10> prefix{0,0,0,1,127,0,0,1,0x1f,0x90};
        ok = ok && n == 14 && std::memcmp(packet.data(), prefix.data(), prefix.size()) == 0 && std::memcmp(packet.data()+10, "ping", 4) == 0;
        if (ok) { std::memcpy(packet.data()+10, "pong", 4); ok = ::sendto(udp, packet.data(), n, 0, reinterpret_cast<sockaddr*>(&sender), senderLen) == n; }
        serverOk = ok; char dummy{}; ::recv(client, &dummy, 1, 0); ::close(client);
    });
    Socks5Options opts; opts.host = "127.0.0.1"; opts.port = tcpPort; opts.timeoutMs = 3000;
    Socks5UdpRelay relay; bool ok = relay.start(opts, {"127.0.0.1", 8080});
    if (!ok) std::printf("UDP relay: %s\n", relay.lastError().c_str());
    int peer = ::socket(AF_INET, SOCK_DGRAM, 0); setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    sockaddr_in target{}; target.sin_family = AF_INET; target.sin_addr.s_addr = htonl(INADDR_LOOPBACK); target.sin_port = htons(relay.localEndpoint().port);
    if (ok) ok = ::sendto(peer, "ping", 4, 0, reinterpret_cast<sockaddr*>(&target), sizeof(target)) == 4;
    std::array<char,4> data{}; if (ok) ok = ::recv(peer, data.data(), data.size(), 0) == 4 && std::memcmp(data.data(), "pong", 4) == 0;
    relay.stop(); ::close(peer); if (server.joinable()) server.join(); ::close(tcp); ::close(udp);
    return ok && serverOk;
}

struct EnetProxy {
    int listener = -1, udp = -1; uint16_t port = 0, gamePort = 0; std::atomic<int> forwarded{0}; std::atomic<bool> closeControl{false}; std::thread worker;
    explicit EnetProxy(uint16_t destination) : gamePort(destination) {
        listener = ::socket(AF_INET, SOCK_STREAM, 0); udp = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (listener < 0 || udp < 0) return;
        sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) || ::listen(listener, 1) ||
            ::bind(udp, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))) return;
        socklen_t len = sizeof(addr); ::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len); port = ntohs(addr.sin_port);
        ::getsockname(udp, reinterpret_cast<sockaddr*>(&addr), &len); auto relayPort = ntohs(addr.sin_port);
        worker = std::thread([this, relayPort] {
            int control = ::accept(listener, nullptr, nullptr); if (control < 0) return;
            timeval timeout{5,0}; setsockopt(control, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            std::array<unsigned char,3> hello{}; const unsigned char method[]{5,0};
            std::array<unsigned char,10> command{};
            const unsigned char reply[]{5,0,0,1,127,0,0,1,static_cast<unsigned char>(relayPort >> 8),static_cast<unsigned char>(relayPort)};
            bool ok = readAll(control, hello.data(), hello.size()) && hello == std::array<unsigned char,3>{5,1,0} &&
                sendAll(control, method, sizeof(method)) && readAll(control, command.data(), command.size()) && command[1] == 3 && sendAll(control, reply, sizeof(reply));
            sockaddr_in client{}, game{}; bool haveClient = false;
            game.sin_family = AF_INET; game.sin_addr.s_addr = htonl(INADDR_LOOPBACK); game.sin_port = htons(gamePort);
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (ok && !closeControl && std::chrono::steady_clock::now() < deadline) {
                pollfd fds[]{{control,POLLIN,0},{udp,POLLIN,0}};
                int ready = ::poll(fds, 2, 50); if (ready < 0 || fds[0].revents) break;
                if (ready == 0) continue;
                if (!(fds[1].revents & POLLIN)) continue;
                std::array<unsigned char, 65536> packet{}; sockaddr_in source{}; socklen_t sourceLen = sizeof(source);
                ssize_t n = ::recvfrom(udp, packet.data(), packet.size(), 0, reinterpret_cast<sockaddr*>(&source), &sourceLen);
                if (n <= 0) continue;
                if (ntohs(source.sin_port) == gamePort && haveClient) {
                    const unsigned char head[]{0,0,0,1,127,0,0,1,static_cast<unsigned char>(gamePort >> 8),static_cast<unsigned char>(gamePort)};
                    std::vector<unsigned char> wrapped(head, head + sizeof(head)); wrapped.insert(wrapped.end(), packet.begin(), packet.begin() + n);
                    ::sendto(udp, wrapped.data(), wrapped.size(), 0, reinterpret_cast<sockaddr*>(&client), sizeof(client));
                } else if (n >= 10 && packet[0] == 0 && packet[1] == 0 && packet[2] == 0 && packet[3] == 1 &&
                           packet[4] == 127 && packet[5] == 0 && packet[6] == 0 && packet[7] == 1 &&
                           packet[8] == (gamePort >> 8) && packet[9] == (gamePort & 255)) {
                    client = source; haveClient = true; ++forwarded;
                    ::sendto(udp, packet.data()+10, static_cast<size_t>(n-10), 0, reinterpret_cast<sockaddr*>(&game), sizeof(game));
                } else if (n > 7 && packet[0] == 0 && packet[1] == 0 && packet[2] == 0 && packet[3] == 3) {
                    const size_t size = packet[4];
                    const size_t header = 7 + size;
                    const std::string domain(reinterpret_cast<const char*>(packet.data() + 5), size);
                    if (static_cast<size_t>(n) > header && domain == "game.invalid" &&
                        packet[header-2] == (gamePort >> 8) && packet[header-1] == (gamePort & 255)) {
                        client = source; haveClient = true; ++forwarded;
                        ::sendto(udp, packet.data()+header, static_cast<size_t>(n)-header, 0,
                                 reinterpret_cast<sockaddr*>(&game), sizeof(game));
                    }
                }
            }
            ::close(control);
        });
    }
    ~EnetProxy() { if (worker.joinable()) worker.join(); if (udp >= 0) ::close(udp); if (listener >= 0) ::close(listener); }
};

bool runEnetTest(bool viaProxy, bool domain = false) {
    EnetSocket client;
    ENetAddress bind{}; bind.host = ENET_HOST_TO_NET_32(0x7f000001); bind.port = 0;
    ENetHost* server = enet_host_create(&bind, 1, 2, 0, 0);
    if (!server) return false;
    if (enet_host_compress_with_range_coder(server) != 0) { enet_host_destroy(server); return false; }
    server->checksum = enet_crc32; server->usingNewPacketForServer = 1;
    std::unique_ptr<EnetProxy> proxy;
    if (viaProxy) {
        proxy = std::make_unique<EnetProxy>(server->address.port);
        if (!proxy->port) { enet_host_destroy(server); return false; }
        Socks5Options options; options.host = "127.0.0.1"; options.port = proxy->port; options.timeoutMs = 3000;
        client.setSocks5Proxy(options);
    }
    bool started = client.connect({domain ? "game.invalid" : "127.0.0.1", server->address.port}).isOk();
    ::ENetPeer* peer = nullptr; std::vector<uint8_t> received;
    auto pump = [&] {
        client.service(); ::ENetEvent event{};
        while (enet_host_service(server, &event, 0) > 0) {
            if (event.type == ENET_EVENT_TYPE_CONNECT) peer = event.peer;
            if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                received.assign(event.packet->data, event.packet->data + event.packet->dataLength);
                enet_packet_destroy(event.packet);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (started && (!client.connected() || !peer) && std::chrono::steady_clock::now() < deadline) pump();
    bool ok = started && client.connected() && peer;
    std::vector<uint8_t> payload(65536);
    uint32_t x = 0x12345678;
    for (auto& byte : payload) { x = x * 1664525u + 1013904223u; byte = x >> 24; }
    if (ok) ok = client.send(payload).hasValue();
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (ok && received.empty() && std::chrono::steady_clock::now() < deadline) pump();
    ok = ok && received == payload;
    if (ok) {
        auto* packet = enet_packet_create(payload.data(), payload.size(), ENET_PACKET_FLAG_RELIABLE);
        if (!packet) ok = false;
        else if (enet_peer_send(peer, 0, packet) != 0) { enet_packet_destroy(packet); ok = false; }
    }
    std::vector<uint8_t> reply(payload.size()); size_t total = 0;
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (ok && total < reply.size() && std::chrono::steady_clock::now() < deadline) {
        pump(); auto read = client.receive(std::span<uint8_t>(reply).subspan(total));
        if (read.hasError()) ok = false; else total += read.value();
    }
    ok = ok && total == payload.size() && reply == payload;
    if (ok && proxy) {
        proxy->closeControl = true;
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (client.state() != SocketState::Failed && std::chrono::steady_clock::now() < deadline) pump();
        ok = client.state() == SocketState::Failed && client.lastError().find("association") != std::string::npos;
    }
    client.close(); if (proxy) ok = ok && proxy->forwarded.load() > 0; enet_host_destroy(server); return ok;
}
bool runReactorTest() {
    Reactor reactor; std::atomic<bool> fired{false};
    reactor.addTimer(10, 0, [&] { fired = true; reactor.stop(); });
    std::thread thread([&] { reactor.run(); });
    thread.join();
    if (!fired || reactor.running()) return false;
    Reactor wakeReactor; std::atomic<bool> entered{false};
    const auto start = std::chrono::steady_clock::now();
    std::thread waiter([&] { entered = true; wakeReactor.poll(2000); });
    while (!entered) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    wakeReactor.wake(); waiter.join();
    if (std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(1500)) return false;
    TcpSocket listener;
    if (!listener.listen("127.0.0.1", 0).isOk()) return false;
    TcpSocket client; if (!client.connectBlocking({"127.0.0.1", listener.localPort()}).isOk()) return false;
    auto accepted = listener.accept();
    const auto acceptDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!accepted.hasError() && !accepted.value() && std::chrono::steady_clock::now() < acceptDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        accepted = listener.accept();
    }
    if (accepted.hasError() || !accepted.value()) return false;
    Reactor io; bool received = false;
    io.watch(accepted.value().get(), [&](Socket& socket) {
        std::array<uint8_t, 1> data{}; auto result = socket.receive(data);
        received = result.hasValue() && result.value() == 1 && data[0] == 42;
    });
    const std::array<uint8_t, 1> data{42};
    if (client.sendBlocking(data, 1000).hasError()) return false;
    io.poll(1000);
    return received;
}

}
int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--enet-only") {
        if (!runEnetTest(false) || !runEnetTest(true) || !runEnetTest(true, true)) return 1;
        std::puts("PASS ENet direct, SOCKS5 IPv4, and SOCKS5 hostname");
        return 0;
    }
    if (!runProxyTest(false)) { std::puts("FAIL SOCKS5 authenticated relay"); return 1; }
    std::puts("PASS SOCKS5 authenticated relay and remote DNS");
    if (!runProxyTest(true)) { std::puts("FAIL proxy authentication rejection"); return 1; }
    std::puts("PASS proxy authentication rejection");
    if (!runUdpTest()) { std::puts("FAIL SOCKS5 UDP relay"); return 1; }
    std::puts("PASS SOCKS5 UDP association and datagram roundtrip");
    Socks5Options invalid; invalid.username.assign(256, 'x');
    TcpSocket disconnected;
    if (socks5Handshake(disconnected, {"example.test", 8080}, invalid).isOk()) { std::puts("FAIL oversized TCP credentials"); return 1; }
    Socks5UdpRelay invalidRelay;
    if (invalidRelay.startAssociation(invalid)) { std::puts("FAIL oversized UDP credentials"); return 1; }
    std::puts("PASS oversized SOCKS5 credentials rejected");
    if (!runReactorTest()) { std::puts("FAIL reactor timer/wake"); return 1; }
    std::puts("PASS reactor timer, cross-thread wake and socket events");
    if (!runEnetTest(false)) { std::puts("FAIL patched ENet loopback"); return 1; }
    std::puts("PASS patched ENet handshake and 64 KiB roundtrip");
    if (!runEnetTest(true)) { std::puts("FAIL ENet through SOCKS5 UDP"); return 1; }
    if (!runEnetTest(true, true)) { std::puts("FAIL ENet SOCKS5 remote hostname"); return 1; }
    std::puts("PASS ENet SOCKS5 remote hostname");
    std::puts("PASS ENet through SOCKS5 UDP, 64 KiB roundtrip, and control disconnect");
    { EnetSocket blocked; Socks5Options missing; missing.host = "127.0.0.1"; missing.port = 1; missing.timeoutMs = 1000;
      blocked.setSocks5Proxy(missing);
      if (blocked.connect({"127.0.0.1", 17091}).isOk()) { std::puts("FAIL ENet proxy fail-closed"); return 1; }
      std::puts("PASS ENet proxy fail-closed"); }
    { EnetSocket blocked; Socks5Options options; options.host = "127.0.0.1"; options.port = 1;
      blocked.setSocks5Proxy(options);
      auto attempt = blocked.connect({"example.test", 17091});
      if (attempt.isOk()) {
          std::puts("FAIL proxied hostname without proxy"); return 1;
      }
      std::puts("PASS proxied hostname fails closed without proxy"); }
    auto bad = parseEndpoint("[::1]:999999999999999999999999");
    if (!bad.hasError()) { std::puts("FAIL invalid port"); return 1; }
    if (!resolve("example.test", 443, true).hasError()) { std::puts("FAIL DNS-only resolution (example.test must not resolve)"); return 1; }
    std::puts("PASS endpoint validation and DNS-only resolution");
    return 0;
}

