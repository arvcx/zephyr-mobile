#include <winsock2.h>
#include <ws2tcpip.h>

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "Network/Socks5UdpRelay.hpp"
#include "Network/EnetSocket.hpp"
#include "Network/TcpSocket.hpp"
#include "TestHarness.hpp"

namespace {

class StrictUdpProxy {
public:
    explicit StrictUdpProxy(bool requireAuth, bool requireAnnouncement = true)
        : requireAuth_(requireAuth), requireAnnouncement_(requireAnnouncement) {}

    bool start() {
        if (!listener_.listen("127.0.0.1", 0, 1).isOk()) return false;
        port_ = listener_.localPort();
        udp_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (udp_ == INVALID_SOCKET) return false;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(udp_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) return false;
        int length = sizeof(address);
        if (::getsockname(udp_, reinterpret_cast<sockaddr*>(&address), &length) != 0) return false;
        udpPort_ = ntohs(address.sin_port);
        DWORD timeout = 250;
        ::setsockopt(udp_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        running_ = true;
        worker_ = std::thread([this] { serve(); });
        return true;
    }

    ~StrictUdpProxy() {
        running_ = false;
        if (worker_.joinable()) worker_.join();
        if (udp_ != INVALID_SOCKET) ::closesocket(udp_);
        listener_.close();
    }

    uint16_t port() const { return port_; }
    bool matchedSource() const { return matchedSource_.load(); }
    bool sawSocksHeader() const { return sawSocksHeader_.load(); }

private:
    void serve() {
        std::unique_ptr<zephyr::net::TcpSocket> control;
        while (running_ && !control) {
            auto accepted = listener_.accept();
            if (accepted.hasValue()) control = std::move(accepted.value());
            else std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (!control) return;
        const auto read = [&](std::span<uint8_t> bytes) {
            size_t done = 0;
            while (done < bytes.size() && running_) {
                const auto part = control->receiveBlocking(bytes.subspan(done), 2000);
                if (part.hasError() || part.value() == 0) return false;
                done += part.value();
            }
            return done == bytes.size();
        };
        const auto send = [&](std::span<const uint8_t> bytes) {
            const auto sent = control->sendBlocking(bytes, 2000);
            return sent.hasValue() && sent.value() == bytes.size();
        };
        std::array<uint8_t, 2> greeting{};
        if (!read(greeting) || greeting[0] != 5) return;
        std::vector<uint8_t> methods(greeting[1]);
        if (!read(methods)) return;
        // Split the reply: a SOCKS5 client must read two bytes, not one recv().
        const std::array<uint8_t, 1> version{5}, method{static_cast<uint8_t>(requireAuth_ ? 2 : 0)};
        if (!send(version)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (!send(method)) return;
        if (requireAuth_) {
            std::array<uint8_t, 2> authHead{};
            if (!read(authHead) || authHead[0] != 1) return;
            std::vector<uint8_t> user(authHead[1]);
            std::array<uint8_t, 1> passwordLength{};
            if (!read(user) || !read(passwordLength)) return;
            std::vector<uint8_t> password(passwordLength[0]);
            if (!read(password)) return;
            const std::array<uint8_t, 2> accepted{1, 0};
            if (!send(accepted)) return;
        }
        std::array<uint8_t, 10> associate{};
        if (!read(associate) || associate[1] != 3) return;
        const std::array<uint8_t, 4> replyHead{5, 0, 0, 1};
        const std::array<uint8_t, 6> replyTail{127, 0, 0, 1,
            static_cast<uint8_t>(udpPort_ >> 8), static_cast<uint8_t>(udpPort_)};
        if (!send(replyHead)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (!send(replyTail)) return;

        sockaddr_in announced{};
        bool haveAnnouncement = false;
        std::array<char, 2048> packet{};
        while (running_) {
            sockaddr_in sender{};
            int senderLength = sizeof(sender);
            const int count = ::recvfrom(udp_, packet.data(), static_cast<int>(packet.size()), 0,
                reinterpret_cast<sockaddr*>(&sender), &senderLength);
            if (count == SOCKET_ERROR) continue;
            if (count == 0) {
                announced = sender;
                haveAnnouncement = true;
                continue;
            }
            if (requireAnnouncement_ && (!haveAnnouncement || sender.sin_port != announced.sin_port ||
                sender.sin_addr.s_addr != announced.sin_addr.s_addr)) continue;
            if (haveAnnouncement && (sender.sin_port != announced.sin_port ||
                sender.sin_addr.s_addr != announced.sin_addr.s_addr)) continue;
            sawSocksHeader_ = count > 10 && packet[0] == 0 && packet[1] == 0 &&
                              packet[2] == 0 && packet[3] == 1 &&
                              static_cast<uint8_t>(packet[4]) == 127 && packet[5] == 0 &&
                              packet[6] == 0 && static_cast<uint8_t>(packet[7]) == 1 &&
                              static_cast<uint8_t>(packet[8]) == (17001 >> 8) &&
                              static_cast<uint8_t>(packet[9]) == (17001 & 0xff);
            matchedSource_ = true;
            ::sendto(udp_, packet.data(), count, 0,
                     reinterpret_cast<sockaddr*>(&sender), senderLength);
            break;
        }
        while (running_) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    zephyr::net::TcpSocket listener_;
    SOCKET udp_ = INVALID_SOCKET;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<bool> matchedSource_{false};
    std::atomic<bool> sawSocksHeader_{false};
    bool requireAuth_ = false;
    bool requireAnnouncement_ = true;
    uint16_t port_ = 0;
    uint16_t udpPort_ = 0;
};

} // namespace

LUM_TEST(Socks5UdpRelay, keepsUdpSourcePortForTheAssociation) {
    for (bool authenticated : {false, true}) {
        StrictUdpProxy proxy(authenticated);
        LUM_CHECK(proxy.start());
        zephyr::net::Socks5Options options;
        options.host = "127.0.0.1";
        options.port = proxy.port();
        options.timeoutMs = 3000;
        if (authenticated) { options.username = "user"; options.password = "pass"; }
        zephyr::net::Socks5UdpRelay relay;
        LUM_CHECK_MSG(relay.start(options, {"127.0.0.1", 17001}), relay.lastError().c_str());

        SOCKET client = ::socket(AF_INET, SOCK_DGRAM, 0);
        LUM_CHECK(client != INVALID_SOCKET);
        DWORD timeout = 2500;
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO,
                     reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        sockaddr_in target{};
        target.sin_family = AF_INET;
        target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        target.sin_port = htons(relay.localEndpoint().port);
        constexpr char message[] = "enet-packet";
        ::sendto(client, message, sizeof(message) - 1, 0,
                 reinterpret_cast<sockaddr*>(&target), sizeof(target));
        std::array<char, 64> answer{};
        const int received = ::recv(client, answer.data(), static_cast<int>(answer.size()), 0);
        ::closesocket(client);
        LUM_CHECK(proxy.matchedSource());
        LUM_CHECK_EQ(received, static_cast<int>(sizeof(message) - 1));
        if (received > 0) LUM_CHECK_EQ(std::string(answer.data(), received), std::string(message));
        relay.stop();
    }
}

LUM_TEST(EnetSocket, sendsGrowtopiaThroughNativeSocks5Udp) {
    StrictUdpProxy proxy(true, false);
    LUM_CHECK(proxy.start());
    zephyr::net::Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    options.username = "user";
    options.password = "pass";
    options.timeoutMs = 3000;
    zephyr::net::EnetSocket socket;
    socket.setSocks5Proxy(options);
    const auto connected = socket.connect({"127.0.0.1", 17001});
    LUM_CHECK_MSG(connected.isOk(), connected.isOk() ? "" : connected.error().toString().c_str());
    for (int attempt = 0; attempt < 100 && !proxy.matchedSource(); ++attempt) {
        socket.service();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    LUM_CHECK(proxy.matchedSource());
    LUM_CHECK(proxy.sawSocksHeader());
    socket.close();
}
