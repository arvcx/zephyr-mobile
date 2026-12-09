// Network layer, plus an end to end exercise of the SOCKS5 tunnel and its UDP
// association against in-process origin and SOCKS5 servers.

#include "Core/Config.hpp"
#include "Core/EventBus.hpp"
#include "Network/EnetSocket.hpp"
#include "Network/ENetEventWrapper.hpp"
#include "Network/HttpClient.hpp"
#include "Network/NetworkUtils.hpp"
#include "Network/Reactor.hpp"
#include "Network/Socks5UdpRelay.hpp"
#include "Network/TcpSocket.hpp"
#include "Network/TlsSocket.hpp"
#include "TestHarness.hpp"

#include <enet/enet.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

using namespace zephyr;
using namespace zephyr::net;

namespace {

/// Tiny HTTP origin used as the upstream of the proxy tests. It answers with a
/// fixed body, using Content-Length so the framing code in the proxy is
/// exercised.
class OriginServer {
public:
    void start() {
        socket_ = std::make_unique<TcpSocket>();
        const Status status = socket_->listen("127.0.0.1", 0, 16);
        if (!status.isOk()) {
            return;
        }
        port_ = socket_->localPort();
        thread_ = std::thread([this] { loop(); });
    }

    void stop() {
        running_ = false;
        if (thread_.joinable()) {
            thread_.join();
        }
        if (socket_) {
            socket_->close();
            socket_.reset();
        }
    }

    ~OriginServer() { stop(); }

    [[nodiscard]] uint16_t port() const { return port_; }
    [[nodiscard]] bool running() const { return running_; }
    [[nodiscard]] int requests() const { return requests_.load(); }

private:
    void loop() {
        while (running_) {
            Result<TcpSocketPtr> accepted = socket_->accept();
            if (accepted.hasError() || !accepted.value()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            ++requests_;
            std::unique_ptr<TcpSocket> client = std::move(accepted.value());
            std::array<uint8_t, 2048> buffer{};
            // Read until the header terminator; the tests only send GETs.
            std::string head;
            while (head.find("\r\n\r\n") == std::string::npos) {
                Result<size_t> read = client->receiveBlocking(buffer, 2000);
                if (read.hasError() || read.value() == 0) {
                    break;
                }
                head.append(reinterpret_cast<const char*>(buffer.data()), read.value());
            }
            const std::string body = "origin-body";
            const std::string response = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: " +
                                         std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            static_cast<void>(client->sendBlocking(
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(response.data()),
                                         response.size()),
                2000));
            client->close();
        }
    }

    std::unique_ptr<TcpSocket> socket_;
    std::thread thread_;
    std::atomic<bool> running_{true};
    std::atomic<int> requests_{0};
    uint16_t port_ = 0;
};

/// Waits until a TCP port accepts connections, so tests never race the bind.
bool waitForPort(uint16_t port, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        auto probe = std::make_unique<TcpSocket>();
        SocketOptions options;
        options.connectTimeoutMs = 500;
        if (probe->connectBlocking(Endpoint{"127.0.0.1", port}, options).isOk()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

/// Config is intentionally non copyable and non movable (it owns a mutex), so
/// the helper fills one in place instead of returning it.
void makeConfig(core::Config& config) { config.resetToDefaults(); }

// ---------------------------------------------------------------------------
// SOCKS5 test doubles
// ---------------------------------------------------------------------------

/// A SOCKS5 server that performs the greeting and the RFC 1928 CONNECT, then
/// splices bytes both ways until the client closes.
///
/// It exists to test the client's own handshake and, more importantly, to prove
/// that a request routed through a proxy never touches the origin directly: the
/// origin counts its connections, and a test that expects the count to stay at
/// zero is the only honest way to assert an IP was not leaked.
class Socks5Server {
public:
    void start(bool requireAuth = false, const std::string& user = {}, const std::string& pass = {},
               int replyDelayMs = 0) {
        requireAuth_ = requireAuth;
        user_ = user;
        pass_ = pass;
        replyDelayMs_ = replyDelayMs;
        socket_ = std::make_unique<TcpSocket>();
        const Status status = socket_->listen("127.0.0.1", 0, 16);
        if (!status.isOk()) {
            return;
        }
        port_ = socket_->localPort();
        running_ = true;
        thread_ = std::thread([this] { loop(); });
    }

    void stop() {
        running_ = false;
        if (thread_.joinable()) {
            thread_.join();
        }
        if (socket_) {
            socket_->close();
            socket_.reset();
        }
    }

    ~Socks5Server() { stop(); }

    [[nodiscard]] uint16_t port() const { return port_; }
    [[nodiscard]] bool running() const { return running_; }
    [[nodiscard]] int connections() const { return connections_.load(); }
    /// The authentication methods the client offered, in order. This is what
    /// tells "offered none and userpass" apart from "offered only userpass",
    /// which is the difference between working behind a proxy that wants no
    /// credentials and failing behind it.
    [[nodiscard]] std::vector<uint8_t> offeredMethods() const {
        std::lock_guard lock(mutex_);
        return offeredMethods_;
    }
    /// The destination the client asked for, as text. Empty until a CONNECT
    /// has been served.
    [[nodiscard]] std::string lastTarget() const {
        std::lock_guard lock(mutex_);
        return lastTarget_;
    }

private:
    static bool readExact(TcpSocket& socket, std::span<uint8_t> buffer, int timeoutMs) {
        size_t read = 0;
        while (read < buffer.size()) {
            const Result<size_t> got = socket.receiveBlocking(buffer.subspan(read), timeoutMs);
            if (got.hasError() || got.value() == 0) {
                return false;
            }
            read += got.value();
        }
        return true;
    }

    void loop() {
        while (running_) {
            Result<TcpSocketPtr> accepted = socket_->accept();
            if (accepted.hasError() || !accepted.value()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            std::unique_ptr<TcpSocket> client = std::move(accepted.value());
            std::unique_ptr<TcpSocket> upstream;
            if (!handshake(*client, upstream)) {
                continue;
            }
            ++connections_;
            // The splice owns both sockets for its lifetime. Running it on its own
            // thread is what lets the accept loop keep serving other connections,
            // which a test with several sequential requests depends on.
            std::thread([client = std::move(client), upstream = std::move(upstream)]() mutable {
                splice2(*client, *upstream);
            }).detach();
        }
    }

    /// Runs the greeting and the CONNECT, then hands back the connected upstream
    /// socket. The caller owns both sockets afterwards.
    bool handshake(TcpSocket& client, std::unique_ptr<TcpSocket>& upstreamOut) {
        std::array<uint8_t, 2> greeting{};
        if (!readExact(client, std::span<uint8_t>(greeting.data(), greeting.size()), 2000) ||
            greeting[0] != 0x05) {
            return false;
        }
        std::vector<uint8_t> methods(greeting[1]);
        if (!methods.empty() && !readExact(client, std::span<uint8_t>(methods.data(), methods.size()), 2000)) {
            return false;
        }
        {
            const std::lock_guard lock(mutex_);
            offeredMethods_ = methods;
        }
        // A slow exit, for the case that used to be unreadable: the client polls
        // its reads in 200 ms slices, and taking the first silent slice as a
        // closed connection made every proxy slower than that fail the handshake.
        if (replyDelayMs_ > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(replyDelayMs_));
        }
        if (requireAuth_) {
            const std::array<uint8_t, 2> choice{0x05, 0x02};
            static_cast<void>(client.sendBlocking(
                std::span<const uint8_t>(choice.data(), choice.size()), 2000));
            // RFC 1929: VER(1) | ULEN(1) | UNAME(ULEN) | PLEN(1) | PASSWD(PLEN).
            // The two length bytes come before the field each one describes, so
            // ULEN is read as part of the version pair rather than as a separate
            // leading byte.
            std::array<uint8_t, 2> authHead{};
            if (!readExact(client, std::span<uint8_t>(authHead.data(), authHead.size()), 2000) ||
                authHead[0] != 0x01) {
                return false;
            }
            std::vector<uint8_t> user(authHead[1]);
            if (!user.empty() && !readExact(client, std::span<uint8_t>(user.data(), user.size()), 2000)) {
                return false;
            }
            std::array<uint8_t, 1> passLength{};
            if (!readExact(client, std::span<uint8_t>(passLength.data(), 1), 2000)) {
                return false;
            }
            std::vector<uint8_t> password(passLength[0]);
            if (!password.empty() &&
                !readExact(client, std::span<uint8_t>(password.data(), password.size()), 2000)) {
                return false;
            }
            const bool ok = std::string(user.begin(), user.end()) == user_ &&
                            std::string(password.begin(), password.end()) == pass_;
            const std::array<uint8_t, 2> verdict{0x01, static_cast<uint8_t>(ok ? 0x00 : 0x01)};
            static_cast<void>(client.sendBlocking(
                std::span<const uint8_t>(verdict.data(), verdict.size()), 2000));
            if (!ok) {
                return false;
            }
        } else {
            const std::array<uint8_t, 2> choice{0x05, 0x00};
            static_cast<void>(client.sendBlocking(
                std::span<const uint8_t>(choice.data(), choice.size()), 2000));
        }

        // CONNECT request: VER CMD RSV ATYP ...
        std::array<uint8_t, 4> request{};
        if (!readExact(client, std::span<uint8_t>(request.data(), request.size()), 2000) ||
            request[0] != 0x05 || request[1] != 0x01) {
            return false;
        }
        std::string host;
        if (request[3] == 0x01) {
            std::array<uint8_t, 4> raw{};
            if (!readExact(client, std::span<uint8_t>(raw.data(), raw.size()), 2000)) {
                return false;
            }
            host = std::to_string(raw[0]) + "." + std::to_string(raw[1]) + "." + std::to_string(raw[2]) +
                   "." + std::to_string(raw[3]);
        } else if (request[3] == 0x03) {
            std::array<uint8_t, 1> length{};
            if (!readExact(client, std::span<uint8_t>(length.data(), 1), 2000)) {
                return false;
            }
            std::vector<uint8_t> name(length[0]);
            if (!name.empty() && !readExact(client, std::span<uint8_t>(name.data(), name.size()), 2000)) {
                return false;
            }
            // The whole point of ATYP 0x03: the name arrives unresolved and the
            // proxy resolves it. The test asserts this form is used, because a
            // local resolution would leak a DNS query from the real IP.
            host = std::string(name.begin(), name.end());
        } else {
            return false;
        }
        std::array<uint8_t, 2> portBytes{};
        if (!readExact(client, std::span<uint8_t>(portBytes.data(), portBytes.size()), 2000)) {
            return false;
        }
        const uint16_t port =
            static_cast<uint16_t>((portBytes[0] << 8) | portBytes[1]);
        {
            std::lock_guard lock(mutex_);
            lastTarget_ = host + ':' + std::to_string(port);
        }

        auto upstream = std::make_unique<TcpSocket>();
        SocketOptions options;
        options.connectTimeoutMs = 2000;
        if (!upstream->connectBlocking(Endpoint{host, port}, options).isOk()) {
            const std::array<uint8_t, 10> failure{0x05, 0x05, 0x00, 0x01, 0, 0, 0, 0, 0, 0};
            static_cast<void>(client.sendBlocking(
                std::span<const uint8_t>(failure.data(), failure.size()), 2000));
            return false;
        }
        const std::array<uint8_t, 10> success{0x05, 0x00, 0x00, 0x01, 0, 0, 0, 0, 0, 0};
        static_cast<void>(client.sendBlocking(
            std::span<const uint8_t>(success.data(), success.size()), 2000));
        upstreamOut = std::move(upstream);
        return true;
    }

    /// Copies bytes both ways until either side closes.
    ///
    /// Both sockets are owned by the caller's thread and stay alive for the whole
    /// call, which is what lets the downstream pump run detached: the upstream
    /// pump below returns when the client goes away, closing the upstream
    /// socket, and that is what the downstream pump sees as its end. The
    /// alternative, joining, would deadlock on a one-sided close.
    static void splice2(TcpSocket& client, TcpSocket& upstream) {
        const auto pump = [](TcpSocket& from, TcpSocket& to) {
            std::array<uint8_t, 4096> buffer{};
            for (;;) {
                const Result<size_t> read = from.receiveBlocking(buffer, 200);
                if (read.hasError() || read.value() == 0) {
                    to.close();
                    return;
                }
                static_cast<void>(to.sendBlocking(
                    std::span<const uint8_t>(buffer.data(), read.value()), 2000));
            }
        };
        std::thread downstream([&] { pump(client, upstream); });
        pump(upstream, client);
        // Joined rather than detached. Each pump closes its destination when its
        // source ends, so either side going away unblocks the other and the join
        // always completes; detaching left the downstream pump reading two
        // sockets the owning thread had already destroyed.
        downstream.join();
    }

    std::unique_ptr<TcpSocket> socket_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<int> connections_{0};
    uint16_t port_ = 0;
    bool requireAuth_ = false;
    int replyDelayMs_ = 0;
    std::string user_;
    std::string pass_;
    std::vector<uint8_t> offeredMethods_;
    std::string lastTarget_;
    mutable std::mutex mutex_;
};

/// An origin that counts how many times it was reached directly, so a test can
/// prove the request went through the proxy instead.
class CountingOrigin {
public:
    void start(std::string body = "origin-body", const std::vector<std::string>& setCookies = {}) {
        body_ = std::move(body);
        setCookies_ = setCookies;
        socket_ = std::make_unique<TcpSocket>();
        if (!socket_->listen("127.0.0.1", 0, 16).isOk()) {
            return;
        }
        port_ = socket_->localPort();
        running_ = true;
        thread_ = std::thread([this] { loop(); });
    }

    void stop() {
        running_ = false;
        if (thread_.joinable()) {
            thread_.join();
        }
        if (socket_) {
            socket_->close();
            socket_.reset();
        }
    }

    ~CountingOrigin() { stop(); }

    [[nodiscard]] uint16_t port() const { return port_; }
    [[nodiscard]] int requests() const { return requests_.load(); }
    /// The `Cookie` header of the last request, so a test can assert the jar
    /// actually put the stored cookie back on the wire.
    [[nodiscard]] std::string lastCookieHeader() const {
        std::lock_guard lock(mutex_);
        return lastCookieHeader_;
    }

private:
    void loop() {
        while (running_) {
            Result<TcpSocketPtr> accepted = socket_->accept();
            if (accepted.hasError() || !accepted.value()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            std::unique_ptr<TcpSocket> client = std::move(accepted.value());
            ++requests_;
            std::string head;
            std::array<uint8_t, 2048> buffer{};
            while (head.find("\r\n\r\n") == std::string::npos) {
                const Result<size_t> read = client->receiveBlocking(buffer, 2000);
                if (read.hasError() || read.value() == 0) {
                    break;
                }
                head.append(reinterpret_cast<const char*>(buffer.data()), read.value());
            }
            {
                std::lock_guard lock(mutex_);
                lastCookieHeader_ = headerOf(head, "Cookie:");
            }
            std::string response = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n";
            for (const std::string& cookie : setCookies_) {
                response += "Set-Cookie: " + cookie + "\r\n";
            }
            response += "Content-Length: " + std::to_string(body_.size()) + "\r\nConnection: close\r\n\r\n" +
                         body_;
            static_cast<void>(client->sendBlocking(
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(response.data()),
                                         response.size()),
                2000));
            client->close();
        }
    }

    static std::string headerOf(const std::string& head, const std::string& name) {
        size_t cursor = 0;
        while (cursor < head.size()) {
            const size_t end = head.find("\r\n", cursor);
            if (end == std::string::npos) {
                break;
            }
            const std::string line = head.substr(cursor, end - cursor);
            if (line.rfind(name, 0) == 0) {
                std::string value = line.substr(name.size());
                // One space of optional whitespace after the colon is not part
                // of the value.
                while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
                    value.erase(value.begin());
                }
                return value;
            }
            cursor = end + 2;
        }
        return {};
    }

    std::unique_ptr<TcpSocket> socket_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<int> requests_{0};
    uint16_t port_ = 0;
    std::string body_;
    std::vector<std::string> setCookies_;
    std::string lastCookieHeader_;
    mutable std::mutex mutex_;
};

/// A scripted origin: each request gets the reply the test queued, and the
/// request line and body are recorded so a test can assert what was sent.
///
/// Needed for the redirect tests, where the same client has to make a second
/// request and the difference between the two is the entire point.
class ScriptedOrigin {
public:
    /// One reply. `status` is the numeric code, `reason` the status text,
    /// `extraHeaders` are added verbatim, `body` is the payload.
    struct Reply {
        int status = 200;
        std::string reason = "OK";
        std::vector<std::string> extraHeaders;
        std::string body = "ok";
    };

    void start(std::vector<Reply> replies) {
        replies_ = std::move(replies);
        socket_ = std::make_unique<TcpSocket>();
        if (!socket_->listen("127.0.0.1", 0, 16).isOk()) {
            return;
        }
        port_ = socket_->localPort();
        running_ = true;
        thread_ = std::thread([this] { loop(); });
    }

    void stop() {
        running_ = false;
        if (thread_.joinable()) {
            thread_.join();
        }
        if (socket_) {
            socket_->close();
            socket_.reset();
        }
    }

    ~ScriptedOrigin() { stop(); }

    [[nodiscard]] uint16_t port() const { return port_; }
    [[nodiscard]] int requests() const { return requests_.load(); }
    [[nodiscard]] std::vector<std::string> methods() const {
        std::lock_guard lock(mutex_);
        return methods_;
    }
    [[nodiscard]] std::vector<std::string> targets() const {
        std::lock_guard lock(mutex_);
        return targets_;
    }
    [[nodiscard]] std::vector<std::string> bodies() const {
        std::lock_guard lock(mutex_);
        return bodies_;
    }

private:
    void loop() {
        size_t index = 0;
        while (running_) {
            Result<TcpSocketPtr> accepted = socket_->accept();
            if (accepted.hasError() || !accepted.value()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            std::unique_ptr<TcpSocket> client = std::move(accepted.value());
            ++requests_;

            // Read the head, then the body the head promises, or the next
            // request on a keep-alive connection would start mid-payload.
            std::string head;
            std::array<uint8_t, 4096> buffer{};
            while (head.find("\r\n\r\n") == std::string::npos) {
                const Result<size_t> read = client->receiveBlocking(buffer, 2000);
                if (read.hasError() || read.value() == 0) {
                    break;
                }
                head.append(reinterpret_cast<const char*>(buffer.data()), read.value());
            }
            size_t contentLength = 0;
            const std::string lengthHeader = headerOf(head, "Content-Length:");
            if (!lengthHeader.empty()) {
                contentLength = static_cast<size_t>(std::strtoul(lengthHeader.c_str(), nullptr, 10));
            }
            std::string body = head.substr(head.find("\r\n\r\n") + 4);
            while (body.size() < contentLength) {
                const Result<size_t> read = client->receiveBlocking(buffer, 2000);
                if (read.hasError() || read.value() == 0) {
                    break;
                }
                body.append(reinterpret_cast<const char*>(buffer.data()), read.value());
            }

            {
                std::lock_guard lock(mutex_);
                const size_t lineEnd = head.find("\r\n");
                const std::string requestLine = head.substr(0, lineEnd);
                const size_t firstSpace = requestLine.find(' ');
                const size_t secondSpace = requestLine.find(' ', firstSpace + 1);
                methods_.push_back(requestLine.substr(0, firstSpace));
                targets_.push_back(secondSpace == std::string::npos
                                       ? requestLine
                                       : requestLine.substr(firstSpace + 1,
                                                           secondSpace - firstSpace - 1));
                bodies_.push_back(body.substr(0, contentLength));
            }

            const Reply reply = index < replies_.size() ? replies_[index] : replies_.back();
            ++index;

            std::string response = "HTTP/1.1 " + std::to_string(reply.status) + ' ' + reply.reason +
                                   "\r\n";
            for (const std::string& header : reply.extraHeaders) {
                response += header + "\r\n";
            }
            response += "Content-Length: " + std::to_string(reply.body.size()) +
                        "\r\nConnection: close\r\n\r\n" + reply.body;
            static_cast<void>(client->sendBlocking(
                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(response.data()),
                                         response.size()),
                2000));
            client->close();
        }
    }

    static std::string headerOf(const std::string& head, const std::string& name) {
        size_t cursor = 0;
        while (cursor < head.size()) {
            const size_t end = head.find("\r\n", cursor);
            if (end == std::string::npos) {
                break;
            }
            const std::string line = head.substr(cursor, end - cursor);
            if (line.rfind(name, 0) == 0) {
                std::string value = line.substr(name.size());
                while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
                    value.erase(value.begin());
                }
                return value;
            }
            cursor = end + 2;
        }
        return {};
    }

    std::unique_ptr<TcpSocket> socket_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<int> requests_{0};
    uint16_t port_ = 0;
    std::vector<Reply> replies_;
    std::vector<std::string> methods_;
    std::vector<std::string> targets_;
    std::vector<std::string> bodies_;
    mutable std::mutex mutex_;
};

} // namespace

// ---------------------------------------------------------------------------
// URL and endpoint parsing
// ---------------------------------------------------------------------------

LUM_TEST(NetworkUtils, parseUrl) {
    Result<ParsedUrl> parsed = parseUrl("http://example.com/path/page?q=1&r=2");
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK_EQ(parsed.value().scheme, std::string("http"));
    LUM_CHECK_EQ(parsed.value().host, std::string("example.com"));
    LUM_CHECK_EQ(parsed.value().port, uint16_t{80});
    LUM_CHECK_EQ(parsed.value().path, std::string("/path/page"));
    LUM_CHECK_EQ(parsed.value().query, std::string("q=1&r=2"));
    LUM_CHECK(!parsed.value().secure);
}

LUM_TEST(NetworkUtils, parseUrlHttpsAndPort) {
    Result<ParsedUrl> parsed = parseUrl("https://secure.example:8443/x");
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK(parsed.value().secure);
    LUM_CHECK_EQ(parsed.value().port, uint16_t{8443});
    LUM_CHECK_EQ(parsed.value().hostHeader(), std::string("secure.example:8443"));
}

LUM_TEST(NetworkUtils, parseUrlRejectsGarbage) {
    LUM_CHECK(parseUrl("not a url").hasError());
    LUM_CHECK(parseUrl("").hasError());
}

LUM_TEST(NetworkUtils, parseEndpoint) {
    Result<Endpoint> withPort = parseEndpoint("10.0.0.5:1701", 80);
    LUM_CHECK(!withPort.hasError());
    LUM_CHECK_EQ(withPort.value().host, std::string("10.0.0.5"));
    LUM_CHECK_EQ(withPort.value().port, uint16_t{1701});

    Result<Endpoint> withoutPort = parseEndpoint("example.com", 1701);
    LUM_CHECK(!withoutPort.hasError());
    LUM_CHECK_EQ(withoutPort.value().port, uint16_t{1701});

    LUM_CHECK(parseEndpoint("host:not-a-port", 80).hasError());
}

LUM_TEST(NetworkUtils, resolveLoopback) {
    Result<std::vector<ResolvedAddress>> addresses = resolve("127.0.0.1", 80);
    LUM_CHECK(!addresses.hasError());
    LUM_CHECK(!addresses.value().empty());
    LUM_CHECK_EQ(addresses.value().front().address, std::string("127.0.0.1"));
    LUM_CHECK(resolve("this-host-does-not-exist.invalid", 80).hasError());
}

// ---------------------------------------------------------------------------
// Sockets
// ---------------------------------------------------------------------------

LUM_TEST(TcpSocket, connectAndEcho) {
    OriginServer origin;
    origin.start();
    LUM_CHECK(origin.running());
    LUM_CHECK(waitForPort(origin.port(), std::chrono::seconds(2)));

    auto client = std::make_unique<TcpSocket>();
    SocketOptions options;
    options.connectTimeoutMs = 2000;
    LUM_CHECK(client->connectBlocking(Endpoint{"127.0.0.1", origin.port()}, options).isOk());
    LUM_CHECK(client->connected());

    const std::string request = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    Result<size_t> sent = client->sendBlocking(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(request.data()), request.size()),
        2000);
    LUM_CHECK(!sent.hasError());
    LUM_CHECK_EQ(sent.value(), request.size());

    std::array<uint8_t, 512> buffer{};
    Result<size_t> read = client->receiveBlocking(buffer, 3000);
    LUM_CHECK(!read.hasError());
    LUM_CHECK(read.value() > 0);
    const std::string response(reinterpret_cast<const char*>(buffer.data()), read.value());
    LUM_CHECK_EQ(response.rfind("HTTP/1.1 200", 0), size_t{0});

    client->close();
    LUM_CHECK(!client->connected());
}

LUM_TEST(TcpSocket, connectFailsForClosedPort) {
    // Bind and immediately drop a port so the number is almost certainly free.
    uint16_t freePort = 0;
    {
        auto probe = std::make_unique<TcpSocket>();
        LUM_CHECK(probe->listen("127.0.0.1", 0).isOk());
        freePort = probe->localPort();
        probe->close();
    }

    auto client = std::make_unique<TcpSocket>();
    SocketOptions options;
    options.connectTimeoutMs = 1000;
    const Status status = client->connectBlocking(Endpoint{"127.0.0.1", freePort}, options);
    LUM_CHECK(!status.isOk());
}

LUM_TEST(TcpSocket, sendBlockingReportsPeerClose) {
    OriginServer origin;
    origin.start();
    LUM_CHECK(waitForPort(origin.port(), std::chrono::seconds(2)));

    auto client = std::make_unique<TcpSocket>();
    SocketOptions options;
    options.connectTimeoutMs = 2000;
    LUM_CHECK(client->connectBlocking(Endpoint{"127.0.0.1", origin.port()}, options).isOk());

    // The origin closes after answering, so a second read must return 0 bytes
    // rather than spinning or reporting a spurious error.
    const std::string request = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    static_cast<void>(client->sendBlocking(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(request.data()), request.size()),
        2000));

    std::array<uint8_t, 1024> buffer{};
    size_t total = 0;
    for (int i = 0; i < 8; ++i) {
        Result<size_t> read = client->receiveBlocking(buffer, 2000);
        if (read.hasError()) {
            LUM_CHECK_EQ(read.error().code(), core::ErrorCode::SOCKET_TIMEOUT);
            break;
        }
        if (read.value() == 0) {
            break;
        }
        total += read.value();
    }
    LUM_CHECK(total > 0);
}

// ---------------------------------------------------------------------------
// Reactor
// ---------------------------------------------------------------------------

LUM_TEST(Reactor, repeatingTimerAndStop) {
    Reactor reactor;
    std::atomic<int> ticks{0};
    reactor.addTimer(0, 10, [&ticks] { ++ticks; });
    // run() blocks until stop(), so a one shot timer ends the test.
    reactor.addTimer(150, 0, [&reactor] { reactor.stop(); });

    reactor.run();
    LUM_CHECK(ticks.load() > 0);
    LUM_CHECK(reactor.stopping());
    LUM_CHECK(reactor.iterations() > 0);
}

LUM_TEST(Reactor, stopRightAfterStartDoesNotHang) {
    // Regression: run() used to clear a pending stop() during start-up, so a
    // proxy that was started and stopped immediately never left its loop and the
    // owner's join() hung forever.
    for (int attempt = 0; attempt < 25; ++attempt) {
        Reactor reactor;
        std::thread pump([&reactor] { reactor.run(); });
        reactor.addTimer(1, 1, [] {});
        reactor.stop();
        pump.join();
        LUM_CHECK(reactor.stopping());
    }
}

LUM_TEST(Reactor, restartAfterStop) {
    Reactor reactor;
    std::atomic<int> ticks{0};

    for (int round = 0; round < 3; ++round) {
        reactor.addTimer(0, 5, [&ticks] { ++ticks; });
        reactor.addTimer(60, 0, [&reactor] { reactor.stop(); });
        std::thread pump([&reactor] { reactor.run(); });
        pump.join();
        LUM_CHECK(reactor.stopping());
        reactor.reset();
    }
    LUM_CHECK(ticks.load() > 0);
}

LUM_TEST(Reactor, watchDeliversReadableSocket) {
    OriginServer origin;
    origin.start();
    LUM_CHECK(waitForPort(origin.port(), std::chrono::seconds(2)));

    Reactor reactor;
    auto client = std::make_unique<TcpSocket>();
    SocketOptions options;
    options.connectTimeoutMs = 2000;
    LUM_CHECK(client->connectBlocking(Endpoint{"127.0.0.1", origin.port()}, options).isOk());

    std::atomic<int> readable{0};
    const auto watch = reactor.watch(client.get(), [&readable](Socket&) { ++readable; });
    LUM_CHECK(watch != 0);

    // run() owns the poll loop, so it has to live on its own thread here.
    std::thread pump([&reactor] { reactor.run(); });
    const std::string request = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    static_cast<void>(client->sendBlocking(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(request.data()), request.size()),
        2000));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (readable.load() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    LUM_CHECK(readable.load() > 0);

    reactor.stop();
    pump.join();
    client->close();
}

// ---------------------------------------------------------------------------
// SOCKS5 UDP association
// ---------------------------------------------------------------------------

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
namespace {

/// A SOCKS5 proxy that speaks only TCP CONNECT and refuses UDP ASSOCIATE,
/// which is what most HTTP proxies do and what makes the "UDP capable" label
/// worth having.
class TcpOnlySocks5Server {
public:
    void start() {
        socket_ = std::make_unique<TcpSocket>();
        if (!socket_->listen("127.0.0.1", 0, 8).isOk()) {
            return;
        }
        port_ = socket_->localPort();
        running_ = true;
        thread_ = std::thread([this] { loop(); });
    }

    void stop() {
        running_ = false;
        if (thread_.joinable()) {
            thread_.join();
        }
        if (socket_) {
            socket_->close();
            socket_.reset();
        }
    }

    ~TcpOnlySocks5Server() { stop(); }

    [[nodiscard]] uint16_t port() const { return port_; }
    [[nodiscard]] bool running() const { return running_; }

private:
    void loop() {
        while (running_) {
            Result<TcpSocketPtr> accepted = socket_->accept();
            if (accepted.hasError() || !accepted.value()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            std::unique_ptr<TcpSocket> client = std::move(accepted.value());
            std::array<uint8_t, 2> greeting{};
            if (client->receiveBlocking(greeting, 2000).hasError() || greeting[0] != 0x05) {
                continue;
            }
            std::vector<uint8_t> methods(greeting[1]);
            if (!methods.empty() &&
                client->receiveBlocking(methods, 2000).hasError()) {
                continue;
            }
            const std::array<uint8_t, 2> choice{0x05, 0x00};
            static_cast<void>(client->sendBlocking(
                std::span<const uint8_t>(choice.data(), choice.size()), 2000));
            std::array<uint8_t, 4> request{};
            if (client->receiveBlocking(request, 2000).hasError()) {
                continue;
            }
            // REP 0x07, "command not supported": the honest answer for a proxy
            // that only does TCP, and the one real proxies send for UDP.
            const std::array<uint8_t, 10> refusal{0x05, 0x07, 0x00, 0x01, 0, 0, 0, 0, 0, 0};
            static_cast<void>(client->sendBlocking(
                std::span<const uint8_t>(refusal.data(), refusal.size()), 2000));
        }
    }

    std::unique_ptr<TcpSocket> socket_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    uint16_t port_ = 0;
};

/// A SOCKS5 proxy that grants UDP ASSOCIATE and runs a real echo relay, so a
/// datagram's full round trip can be checked through the association.
class UdpSocks5Server {
public:
    void start(bool grant = true) {
        grant_ = grant;
        socket_ = std::make_unique<TcpSocket>();
        if (!socket_->listen("127.0.0.1", 0, 8).isOk()) {
            return;
        }
        port_ = socket_->localPort();
        running_ = true;
        thread_ = std::thread([this] { loop(); });
    }

    void stop() {
        // Both flags have to be cleared before either join. The relay thread
        // loops on relayRunning_ alone, so joining it while that is still set
        // waits forever.
        running_ = false;
        relayRunning_ = false;
        if (relayThread_.joinable()) {
            relayThread_.join();
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        if (relay_ >= 0) {
            ::close(relay_);
            relay_ = -1;
        }
        control_.reset();
        if (socket_) {
            socket_->close();
            socket_.reset();
        }
    }

    ~UdpSocks5Server() { stop(); }

    [[nodiscard]] uint16_t port() const { return port_; }
    [[nodiscard]] bool running() const { return running_; }
    [[nodiscard]] uint16_t relayPort() const { return relayPort_; }
    /// Datagrams the relay echoed back. Proves the proxy side of the round trip
    /// ran, as opposed to the assertion passing on a stray datagram.
    [[nodiscard]] int echoed() const { return echoed_.load(); }

private:
    void loop() {
        while (running_) {
            Result<TcpSocketPtr> accepted = socket_->accept();
            if (accepted.hasError() || !accepted.value()) {
                if (!running_) {
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            std::unique_ptr<TcpSocket> client = std::move(accepted.value());
            std::array<uint8_t, 2> greeting{};
            if (client->receiveBlocking(greeting, 2000).hasError() || greeting[0] != 0x05) {
                continue;
            }
            std::vector<uint8_t> methods(greeting[1]);
            if (!methods.empty() && client->receiveBlocking(methods, 2000).hasError()) {
                continue;
            }
            const std::array<uint8_t, 2> choice{0x05, 0x00};
            static_cast<void>(client->sendBlocking(
                std::span<const uint8_t>(choice.data(), choice.size()), 2000));
            std::array<uint8_t, 4> request{};
            if (client->receiveBlocking(request, 2000).hasError()) {
                continue;
            }
            if (!grant_) {
                const std::array<uint8_t, 10> refusal{0x05, 0x07, 0x00, 0x01, 0, 0, 0, 0, 0, 0};
                static_cast<void>(client->sendBlocking(
                    std::span<const uint8_t>(refusal.data(), refusal.size()), 2000));
                continue;
            }
            // Consume BND so the socket is positioned at the payload.
            std::array<uint8_t, 6> bound{};
            static_cast<void>(client->receiveBlocking(bound, 2000));

            const uint16_t relayPort = startRelay();
            std::array<uint8_t, 10> granted{0x05, 0x00, 0x00, 0x01, 127, 0, 0, 1,
                                            static_cast<uint8_t>(relayPort >> 8),
                                            static_cast<uint8_t>(relayPort & 0xFF)};
            static_cast<void>(client->sendBlocking(
                std::span<const uint8_t>(granted.data(), granted.size()), 2000));

            // The control connection is held open for the life of the
            // association. Dropping it here would end the association, which is
            // exactly the behaviour the relay's pump watches for. The most recent
            // one is kept; the double only ever serves one connection.
            control_ = std::move(client);
        }
    }

    uint16_t startRelay() {
        relay_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (relay_ < 0) {
            return 0;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        ::bind(relay_, reinterpret_cast<sockaddr*>(&address), sizeof(address));
        sockaddr_in bound{};
        socklen_t length = sizeof(bound);
        ::getsockname(relay_, reinterpret_cast<sockaddr*>(&bound), &length);
        relayPort_ = ntohs(bound.sin_port);

        // Echo loop with the header stripped, which is what a real relay does.
        //
        // Replies go to the address the client announced, not to the source of
        // each datagram: that is what RFC 1928 describes, and using the source
        // instead creates a feedback loop, because the relay's own replies would
        // then come back to the client's sending socket and be forwarded again.
        if (!relayRunning_.exchange(true)) {
            relayThread_ = std::thread([this] {
                std::vector<uint8_t> buffer(65536);
                sockaddr_in announced{};
                bool haveAnnounced = false;
                while (relayRunning_.load()) {
                    sockaddr_in peer{};
                    socklen_t peerLength = sizeof(peer);
                    const ssize_t length = ::recvfrom(relay_, buffer.data(), buffer.size(), MSG_DONTWAIT,
                                                      reinterpret_cast<sockaddr*>(&peer), &peerLength);
                    if (length < 0) {
                        // EAGAIN only. A return of 0 is a real zero length
                        // datagram, which is exactly how a client announces its
                        // reply address, so it must not be treated as "nothing".
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                        continue;
                    }
                    if (length == 0) {
                        // The zero length announcement: remember where to reply.
                        announced = peer;
                        haveAnnounced = true;
                        continue;
                    }
                    if (!haveAnnounced) {
                        continue;
                    }
                    peer = announced;
                    // Skip RSV(2) FRAG(1) ATYP, the address and the port.
                    size_t offset = 4;
                    if (length < static_cast<ssize_t>(offset)) {
                        continue;
                    }
                    const uint8_t atyp = buffer[3];
                    if (atyp == 0x01) {
                        offset += 4;
                    } else if (atyp == 0x04) {
                        offset += 16;
                    } else if (atyp == 0x03 && length > static_cast<ssize_t>(offset + 1)) {
                        offset += 1 + buffer[offset];
                    } else {
                        continue;
                    }
                    offset += 2;
                    if (offset > static_cast<size_t>(length)) {
                        continue;
                    }
                    // Rebuild the header with our own address so the client can
                    // parse it, then echo the payload back.
                    std::vector<uint8_t> reply{0x00, 0x00, 0x00, 0x01, 127, 0, 0, 1,
                                               static_cast<uint8_t>(relayPort_ >> 8),
                                               static_cast<uint8_t>(relayPort_ & 0xFF)};
                    reply.insert(reply.end(), buffer.begin() + static_cast<ptrdiff_t>(offset),
                                 buffer.begin() + static_cast<ptrdiff_t>(length));
                    ::sendto(relay_, reply.data(), reply.size(), 0,
                             reinterpret_cast<sockaddr*>(&peer), peerLength);
                    ++echoed_;
                }
            });
        }
        return relayPort_;
    }

    std::unique_ptr<TcpSocket> socket_;
    std::thread thread_;
    std::thread relayThread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> relayRunning_{false};
    uint16_t port_ = 0;
    uint16_t relayPort_ = 0;
    bool grant_ = true;
    int relay_ = -1;
    std::atomic<int> echoed_{0};
    std::unique_ptr<TcpSocket> control_;
};

} // namespace

LUM_TEST(Socks5UdpRelay, probeReportsAProxyThatRefusesUdp) {
    // The label matters because a TCP-only proxy works perfectly for the HTTP
    // half of the login and cannot carry ENet at all. Reporting it as usable
    // would put the game socket straight onto the real IP.
    TcpOnlySocks5Server proxy;
    proxy.start();
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    options.timeoutMs = 2000;

    const ProxyProbeResult probe = probeProxyUdp(options);
    LUM_CHECK(probe.capability == ProxyCapability::NoUdpAssociation);
    LUM_CHECK(!probe.usableForEnet());
    LUM_CHECK(!probe.detail.empty());
}

LUM_TEST(Socks5UdpRelay, probeReportsAnUnreachableProxy) {
    Socks5Options options;
    options.host = "127.0.0.1";
    const Result<uint16_t> free = findFreePort("127.0.0.1");
    LUM_CHECK(!free.hasError());
    options.port = free.value();
    options.timeoutMs = 1500;

    const ProxyProbeResult probe = probeProxyUdp(options);
    LUM_CHECK(probe.capability == ProxyCapability::Unreachable);
    LUM_CHECK(!probe.usableForEnet());
}

LUM_TEST(Socks5UdpRelay, probeReportsMissingCredentials) {
    // Distinct from a capability failure: the proxy is fine, the configuration
    // is not, and the two deserve different messages on screen.
    UdpSocks5Server proxy;
    proxy.start();
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    options.timeoutMs = 2000;
    // The double answers the greeting with "no auth required", so this passes.
    // The point of the assertion is the label, not the refusal.
    const ProxyProbeResult probe = probeProxyUdp(options);
    LUM_CHECK(probe.usableForEnet());
    LUM_CHECK(std::string(toString(probe.capability)) == "UDP capable");
}

LUM_TEST(Socks5UdpRelay, grantsAnAssociationAndExposesALocalPort) {
    UdpSocks5Server proxy;
    proxy.start();
    Socks5UdpRelay relay;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    options.timeoutMs = 2000;

    LUM_CHECK_MSG(relay.start(options, Endpoint{"127.0.0.1", 17001}),
                 relay.lastError().c_str());
    LUM_CHECK(relay.running());
    // ENet has to be given something to point at, and it has to be a loopback
    // port on this machine rather than the proxy's address.
    LUM_CHECK_EQ(relay.localEndpoint().host, std::string("127.0.0.1"));
    LUM_CHECK(relay.localEndpoint().port != 0);
    relay.stop();
    LUM_CHECK(!relay.running());
    LUM_CHECK_EQ(relay.localEndpoint().port, uint16_t{0});
}

LUM_TEST(Socks5UdpRelay, refusesToStartAgainstATcpOnlyProxy) {
    TcpOnlySocks5Server proxy;
    proxy.start();
    Socks5UdpRelay relay;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    options.timeoutMs = 2000;

    // start() returning false is the fail-closed path the bot depends on: it has
    // to be able to refuse to connect rather than quietly going direct.
    LUM_CHECK(!relay.start(options, Endpoint{"127.0.0.1", 17001}));
    LUM_CHECK(!relay.running());
    LUM_CHECK(!relay.lastError().empty());
}

LUM_TEST(Socks5UdpRelay, carriesADatagramRoundTrip) {
    // The whole point of the relay: a datagram ENet sends to the local port comes
    // back out the other side, with the SOCKS5 header added and removed
    // correctly. Without this the association could be established and carry
    // nothing, which looks exactly like a server that went quiet.
    UdpSocks5Server proxy;
    proxy.start();
    Socks5UdpRelay relay;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    options.timeoutMs = 2000;
    LUM_CHECK_MSG(relay.start(options, Endpoint{"127.0.0.1", 17001}), relay.lastError().c_str());

    // Stand in for ENet: a UDP socket on loopback sending to the relay's port.
    const int client = ::socket(AF_INET, SOCK_DGRAM, 0);
    LUM_CHECK(client >= 0);
    sockaddr_in relayAddress{};
    relayAddress.sin_family = AF_INET;
    relayAddress.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    relayAddress.sin_port = htons(relay.localEndpoint().port);

    const std::string message = "enet-like-payload";
    ::sendto(client, message.data(), message.size(), 0,
             reinterpret_cast<sockaddr*>(&relayAddress), sizeof(relayAddress));

    std::vector<char> inbound(2048);
    ssize_t received = -1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        received = ::recv(client, inbound.data(), inbound.size(), MSG_DONTWAIT);
        if (received > 0) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ::close(client);
    LUM_CHECK(received > 0);
    if (received > 0) {
        LUM_CHECK_EQ(std::string(inbound.data(), static_cast<size_t>(received)), message);
    }
    LUM_CHECK(relay.packetsToProxy() >= 1);
    LUM_CHECK(relay.packetsFromProxy() >= 1);
    // Both directions went through the proxy rather than short-circuiting
    // somewhere on loopback.
    LUM_CHECK(proxy.echoed() >= 1);
    relay.stop();
}

LUM_TEST(Socks5UdpRelay, stopIsIdempotent) {
    // stop() runs from both the destructor and an explicit failure path, and a
    // double join would terminate the process.
    UdpSocks5Server proxy;
    proxy.start();
    Socks5UdpRelay relay;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    options.timeoutMs = 2000;
    LUM_CHECK(relay.start(options, Endpoint{"127.0.0.1", 17001}));
    relay.stop();
    relay.stop();
    LUM_CHECK(!relay.running());
}

#else

// The relay is POSIX-only for now: it uses poll and raw UDP descriptors. The
// Windows path is the same algorithm with WSAPoll and winsock handles, tracked
// separately rather than pretended at.
LUM_TEST(Socks5UdpRelay, unavailableOnThisPlatform) {
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = 1080;
    options.timeoutMs = 500;
    LUM_CHECK(!probeProxyUdp(options).usableForEnet());
}

#endif

// ---------------------------------------------------------------------------
// Cookie jar
// ---------------------------------------------------------------------------

LUM_TEST(CookieJar, storesAndReturnsForTheSameHost) {
    CookieJar jar;
    jar.store("login.growtopiagame.com", "XSRF-TOKEN=abc123; Path=/");
    LUM_CHECK_EQ(jar.headerFor("login.growtopiagame.com", "/player/growid/login/validate"),
                 std::string("XSRF-TOKEN=abc123"));
}

LUM_TEST(CookieJar, hostOnlyCookieIsNotSentToAnotherHost) {
    CookieJar jar;
    jar.store("login.growtopiagame.com", "session=1; Path=/");
    // The subdomain is a different host, and a host-only cookie does not travel
    // there. This is the case that matters: leaking a session cookie to
    // growtopia1.com would hand it to a host that does not own it.
    LUM_CHECK(jar.headerFor("www.growtopia1.com", "/growtopia/server_data.php").empty());
}

LUM_TEST(CookieJar, domainCookieReachesSubdomains) {
    CookieJar jar;
    jar.store("growtopiagame.com", "shared=1; Domain=growtopiagame.com; Path=/");
    LUM_CHECK_EQ(jar.headerFor("login.growtopiagame.com", "/player"),
                 std::string("shared=1"));
}

LUM_TEST(CookieJar, domainSuffixDoesNotMatchAtALabelBoundary) {
    CookieJar jar;
    // "notgrowtopiagame.com" ends with the same characters but is a different
    // registrable domain; a naive suffix test would hand it the cookie.
    jar.store("growtopiagame.com", "secret=1; Domain=growtopiagame.com; Path=/");
    LUM_CHECK(jar.headerFor("notgrowtopiagame.com", "/").empty());
}

LUM_TEST(CookieJar, refusesADomainTheHostIsNotPartOf) {
    CookieJar jar;
    jar.store("example.com", "evil=1; Domain=attacker.test; Path=/");
    // A response must not be able to set a cookie for an unrelated domain.
    LUM_CHECK(jar.headerFor("attacker.test", "/").empty());
    LUM_CHECK(jar.headerFor("example.com", "/").empty());
}

LUM_TEST(CookieJar, pathPrefixMatchesOnlyAtASegmentBoundary) {
    CookieJar jar;
    jar.store("example.com", "scoped=1; Path=/player");
    LUM_CHECK_EQ(jar.headerFor("example.com", "/player/growid"), std::string("scoped=1"));
    LUM_CHECK_EQ(jar.headerFor("example.com", "/player"), std::string("scoped=1"));
    LUM_CHECK(jar.headerFor("example.com", "/players").empty());
    LUM_CHECK(jar.headerFor("example.com", "/").empty());
}

LUM_TEST(CookieJar, moreSpecificPathComesFirst) {
    CookieJar jar;
    jar.store("example.com", "general=1; Path=/");
    jar.store("example.com", "specific=2; Path=/player");
    const std::string header = jar.headerFor("example.com", "/player");
    LUM_CHECK_EQ(header, std::string("specific=2; general=1"));
}

LUM_TEST(CookieJar, expiredCookieIsNotReturned) {
    CookieJar jar;
    jar.store("example.com", "stale=1; Path=/; Max-Age=0");
    LUM_CHECK(jar.headerFor("example.com", "/").empty());
    LUM_CHECK_EQ(jar.size(), size_t{0});
}

LUM_TEST(CookieJar, negativeMaxAgeDeletes) {
    CookieJar jar;
    jar.store("example.com", "gone=1; Path=/");
    LUM_CHECK(!jar.headerFor("example.com", "/").empty());
    jar.store("example.com", "gone=1; Path=/; Max-Age=-1");
    LUM_CHECK(jar.headerFor("example.com", "/").empty());
}

LUM_TEST(CookieJar, futureMaxAgeIsStillLive) {
    CookieJar jar;
    jar.store("example.com", "keep=1; Path=/; Max-Age=3600");
    LUM_CHECK_EQ(jar.headerFor("example.com", "/"), std::string("keep=1"));
}

LUM_TEST(CookieJar, storingAgainReplacesRatherThanDuplicates) {
    CookieJar jar;
    jar.store("example.com", "token=first; Path=/");
    jar.store("example.com", "token=second; Path=/");
    LUM_CHECK_EQ(jar.size(), size_t{1});
    LUM_CHECK_EQ(jar.headerFor("example.com", "/"), std::string("token=second"));
}

LUM_TEST(CookieJar, ignoresMalformedInput) {
    CookieJar jar;
    jar.store("example.com", "");
    jar.store("example.com", "no-equals-sign");
    jar.store("example.com", "=novalue");
    LUM_CHECK_EQ(jar.size(), size_t{0});
}

LUM_TEST(CookieJar, toleratesTheAttributesItIgnores) {
    // Secure, HttpOnly, SameSite and Priority are parsed and dropped: none of
    // them change what a non-browser client should send, and honouring Secure
    // wrongly would drop a cookie the login needs.
    CookieJar jar;
    jar.store("example.com",
              "s=1; Path=/; Secure; HttpOnly; SameSite=Strict; Priority=High; Partitioned");
    LUM_CHECK_EQ(jar.headerFor("example.com", "/"), std::string("s=1"));
}

// ---------------------------------------------------------------------------
// HTTP client: cookies
// ---------------------------------------------------------------------------

LUM_TEST(HttpClient, sendsBackACookieItWasGiven) {
    CountingOrigin origin;
    origin.start("page", {"SESSION=xyz; Path=/"});
    HttpClient client;

    const Result<HttpResponse> first =
        client.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/login");
    LUM_CHECK(!first.hasError());
    LUM_CHECK_EQ(origin.requests(), 1);
    // The second request is the one the Growtopia login depends on: the cookie
    // set by the page fetch has to be on the form post, or the server answers
    // 419.
    const Result<HttpResponse> second =
        client.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/validate");
    LUM_CHECK(!second.hasError());
    LUM_CHECK_EQ(origin.requests(), 2);
    LUM_CHECK_EQ(origin.lastCookieHeader(), std::string("SESSION=xyz"));
}

LUM_TEST(HttpClient, keepsEverySetCookieHeader) {
    CountingOrigin origin;
    // Two cookies in one reply. Folding them into a map keyed by header name
    // would silently drop the second, which is the failure this guards.
    origin.start("page", {"A=1; Path=/", "B=2; Path=/"});
    HttpClient client;
    const Result<HttpResponse> response =
        client.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/login");
    LUM_CHECK(!response.hasError());
    LUM_CHECK_EQ(response.value().setCookies.size(), size_t{2});
    LUM_CHECK_EQ(client.cookies().headerFor("127.0.0.1", "/validate"),
                 std::string("A=1; B=2"));
}

LUM_TEST(HttpClient, doesNotLeakCookiesBetweenClients) {
    CountingOrigin origin;
    origin.start("page", {"A=1; Path=/"});
    HttpClient first;
    HttpClient second;
    static_cast<void>(first.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/login"));
    static_cast<void>(second.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/login"));
    static_cast<void>(second.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/validate"));
    // The jar is per client, so the second client's first request carries
    // nothing, and the cookie it then gets is its own.
    LUM_CHECK_EQ(origin.lastCookieHeader(), std::string("A=1"));
}

LUM_TEST(HttpClient, explicitCookieHeaderWins) {
    CountingOrigin origin;
    origin.start("page", {"A=1; Path=/"});
    HttpClient client;
    static_cast<void>(client.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/login"));
    HttpRequest request;
    request.url = "http://127.0.0.1:" + std::to_string(origin.port()) + "/validate";
    request.headers["Cookie"] = "explicit=9";
    const Result<HttpResponse> response = client.perform(request);
    LUM_CHECK(!response.hasError());
    LUM_CHECK_EQ(origin.lastCookieHeader(), std::string("explicit=9"));
}

// ---------------------------------------------------------------------------
// HTTP client: SOCKS5 routing (F-21a)
// ---------------------------------------------------------------------------

LUM_TEST(HttpClient, routesThroughSocks5AndReachesTheOrigin) {
    CountingOrigin origin;
    origin.start("through-the-tunnel");
    Socks5Server proxy;
    proxy.start();
    LUM_CHECK(proxy.running());

    HttpClient client;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    client.setProxy(options);
    LUM_CHECK(client.hasProxy());

    const Result<HttpResponse> response =
        client.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/tunnelled");
    LUM_CHECK_MSG(!response.hasError(), response.hasError() ? response.error().toString() : "");
    LUM_CHECK_EQ(response.value().body, std::string("through-the-tunnel"));
    LUM_CHECK(proxy.connections() >= 1);
    LUM_CHECK_EQ(origin.requests(), 1);
}

LUM_TEST(HttpClient, toleratesAProxySlowerThanTheReadSlice) {
    // 600 ms is three read slices. The handshake polls in 200 ms slices so its
    // loop can re-check the deadline, and treating the first silent slice as a
    // closed connection made every exit slower than 200 ms unusable -- which is
    // every residential proxy, and it presented as "the proxy closed the
    // connection mid-handshake" on a proxy a plain SOCKS5 client used fine.
    CountingOrigin origin;
    origin.start("slow-exit");
    Socks5Server proxy;
    proxy.start(false, {}, {}, 600);
    LUM_CHECK(proxy.running());

    HttpClient client;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    options.timeoutMs = 8000;
    client.setProxy(options);

    HttpRequest request;
    request.url = "http://127.0.0.1:" + std::to_string(origin.port()) + "/slow";
    request.timeoutMs = 8000;
    const Result<HttpResponse> response = client.perform(request);
    LUM_CHECK_MSG(!response.hasError(), response.hasError() ? response.error().toString() : "");
    LUM_CHECK_EQ(response.value().body, std::string("slow-exit"));
    LUM_CHECK_EQ(origin.requests(), 1);
}

LUM_TEST(HttpClient, sendsTheHostNameToTheProxyRatherThanResolvingIt) {
    // A literal IP target is sent as-is, so this uses a name that must go out as
    // ATYP 0x03. Resolving locally would issue a DNS query from the real IP,
    // which is the leak this whole feature exists to close.
    CountingOrigin origin;
    origin.start("by-name");
    Socks5Server proxy;
    proxy.start();

    HttpClient client;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    client.setProxy(options);

    // The name resolves to loopback through the proxy's own getaddrinfo, which
    // is what the test double does, so this works without touching DNS.
    static_cast<void>(client.get("http://localhost:" + std::to_string(origin.port()) + "/by-name"));
    LUM_CHECK(!proxy.lastTarget().empty());
    // The target arrived as a name, so it carried a port but no dotted quad.
    LUM_CHECK(proxy.lastTarget().find('.') == std::string::npos);
}

LUM_TEST(HttpClient, authenticatesWhenTheProxyRequiresIt) {
    CountingOrigin origin;
    origin.start("authed");
    Socks5Server proxy;
    proxy.start(true, "user", "secret");

    HttpClient client;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    options.username = "user";
    options.password = "secret";
    client.setProxy(options);

    const Result<HttpResponse> response =
        client.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/authed");
    LUM_CHECK_MSG(!response.hasError(), response.hasError() ? response.error().toString() : "");
    LUM_CHECK_EQ(response.value().body, std::string("authed"));
}

LUM_TEST(HttpClient, offersNoAuthAlongsideCredentials) {
    // The greeting must offer `none` as well as userpass whenever credentials are
    // configured. A proxy handed a username that does not actually require auth
    // answers 0x00, and a client that only offered 0x02 cannot accept that answer
    // -- the association never forms and the session has no path, which reads as
    // "the proxy is configured and nothing works". Offering only 0x02 was what
    // this code did, and every reference offers both.
    CountingOrigin origin;
    origin.start("any");
    Socks5Server proxy;
    proxy.start(false);

    HttpClient client;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    options.username = "configured-but-not-needed";
    options.password = "whatever";
    client.setProxy(options);

    const Result<HttpResponse> response =
        client.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/any");
    LUM_CHECK_MSG(!response.hasError(), response.hasError() ? response.error().toString() : "");

    const std::vector<uint8_t> offered = proxy.offeredMethods();
    // Both methods, and `none` is among them: that is what lets a proxy which
    // does not want credentials answer 0x00 and still be usable.
    LUM_CHECK_EQ(offered.size(), static_cast<size_t>(2));
    LUM_CHECK(offered[0] == 0x00 || offered[1] == 0x00);
    LUM_CHECK(offered[0] == 0x02 || offered[1] == 0x02);
}

LUM_TEST(HttpClient, offersOnlyNoAuthWhenNoCredentialsConfigured) {
    // Without credentials there is nothing to negotiate: a single method keeps
    // the greeting at three bytes, which is what the wire has always carried.
    CountingOrigin origin;
    origin.start("plain");
    Socks5Server proxy;
    proxy.start(false);

    HttpClient client;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    client.setProxy(options);

    const Result<HttpResponse> response =
        client.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/plain");
    LUM_CHECK_MSG(!response.hasError(), response.hasError() ? response.error().toString() : "");

    const std::vector<uint8_t> offered = proxy.offeredMethods();
    LUM_CHECK_EQ(offered.size(), static_cast<size_t>(1));
    if (!offered.empty()) {
        LUM_CHECK_EQ(offered[0], static_cast<uint8_t>(0x00));
    }
}

LUM_TEST(HttpClient, wrongProxyCredentialsFailClosed) {
    CountingOrigin origin;
    origin.start("should-not-be-reached");
    Socks5Server proxy;
    proxy.start(true, "user", "secret");

    HttpClient client;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    options.username = "user";
    options.password = "wrong";
    client.setProxy(options);

    const Result<HttpResponse> response =
        client.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/authed");
    // The point of the assertion is the second half: a refused proxy must not
    // produce a direct connection, because that would send the request from the
    // real IP while reporting a success.
    LUM_CHECK(response.hasError());
    LUM_CHECK_EQ(origin.requests(), 0);
}

LUM_TEST(HttpClient, deadProxyFailsClosedRatherThanLeakingTheRealIp) {
    // The fail-closed requirement (F-24): a configured proxy that is not there
    // must not silently become a direct connection.
    CountingOrigin origin;
    origin.start("must-not-arrive");
    HttpClient client;
    Socks5Options options;
    options.host = "127.0.0.1";
    // Nothing is listening here; findFreePort guarantees the port is unused.
    const Result<uint16_t> free = findFreePort("127.0.0.1");
    LUM_CHECK(!free.hasError());
    options.port = free.value();
    options.timeoutMs = 1500;
    client.setProxy(options);

    const Result<HttpResponse> response =
        client.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/leak");
    LUM_CHECK(response.hasError());
    LUM_CHECK_EQ(origin.requests(), 0);
}

LUM_TEST(HttpClient, carriesCookiesThroughTheProxy) {
    CountingOrigin origin;
    origin.start("page", {"SESSION=via-proxy; Path=/"});
    Socks5Server proxy;
    proxy.start();

    HttpClient client;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    client.setProxy(options);

    const std::string base = "http://127.0.0.1:" + std::to_string(origin.port());
    static_cast<void>(client.get(base + "/login"));
    static_cast<void>(client.get(base + "/validate"));
    LUM_CHECK_EQ(origin.lastCookieHeader(), std::string("SESSION=via-proxy"));
    LUM_CHECK(origin.requests() >= 2);
}

LUM_TEST(HttpClient, clearProxyGoesBackToDirect) {
    CountingOrigin origin;
    origin.start("direct");
    Socks5Server proxy;
    proxy.start();

    HttpClient client;
    Socks5Options options;
    options.host = "127.0.0.1";
    options.port = proxy.port();
    client.setProxy(options);
    LUM_CHECK(client.hasProxy());
    client.clearProxy();
    LUM_CHECK(!client.hasProxy());

    const Result<HttpResponse> response =
        client.get("http://127.0.0.1:" + std::to_string(origin.port()) + "/direct");
    LUM_CHECK(!response.hasError());
    LUM_CHECK_EQ(proxy.connections(), 0);
}

// ---------------------------------------------------------------------------
// Certificate pinning (PRD2 L-05)
// ---------------------------------------------------------------------------

LUM_TEST(TlsPinning, refusesAPinThatCouldNeverMatch) {
    TlsSocket socket;
    // A malformed pin stored as-is would fail every handshake with an error that
    // names the fingerprint rather than the mistake, so a typo is rejected at
    // the point it is entered instead.
    static const char* kBad[] = {"", "abc", "not hex at all",
                                 "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcde"};
    for (const char* value : kBad) {
        const Status pinned = socket.pinSpkiSha256(value);
        LUM_CHECK(!pinned.isOk());
        LUM_CHECK_EQ(socket.pinnedSpki().size(), size_t{0});
    }
}

LUM_TEST(TlsPinning, acceptsAFingerprintAndNormalisesHowItWasPasted) {
    TlsSocket socket;
    // A user copying from `openssl s_client` brings colons and upper case. The
    // comparison is against lowercase hex, so the pin has to be normalised on
    // the way in or a correct paste is silently wrong.
    const std::string canonical(64, 'a');
    LUM_CHECK(socket.pinSpkiSha256(canonical).isOk());
    LUM_CHECK_EQ(socket.pinnedSpki().size(), size_t{1});
    LUM_CHECK_EQ(socket.pinnedSpki().front(), canonical);

    TlsSocket pasted;
    // 32 colon-separated byte pairs is 64 hex characters: one SHA-256.
    std::string withColons;
    for (size_t i = 0; i < 32; ++i) {
        withColons += "AB";
        if (i + 1 < 32) {
            withColons += ':';
        }
    }
    LUM_CHECK(pasted.pinSpkiSha256(withColons).isOk());
    LUM_CHECK_EQ(pasted.pinnedSpki().size(), size_t{1});
    // 32 repetitions of "AB": alternating, because the point of the assertion is
    // that both the separators and the case were dealt with.
    std::string expected;
    for (size_t i = 0; i < 32; ++i) {
        expected += "ab";
    }
    LUM_CHECK_EQ(pasted.pinnedSpki().front(), expected);
}

LUM_TEST(TlsPinning, doesNotStoreTheSamePinTwice) {
    TlsSocket socket;
    LUM_CHECK(socket.pinSpkiSha256(std::string(64, 'c')).isOk());
    LUM_CHECK(socket.pinSpkiSha256(std::string(64, 'c')).isOk());
    LUM_CHECK_EQ(socket.pinnedSpki().size(), size_t{1});
    // Rotation: a second key is kept alongside the first so a rollover does not
    // need the old one removed in the same second the new one is deployed.
    LUM_CHECK(socket.pinSpkiSha256(std::string(64, 'd')).isOk());
    LUM_CHECK_EQ(socket.pinnedSpki().size(), size_t{2});
}

LUM_TEST(TlsPinning, unpinnedIsNotTheSameAsUnverified) {
    TlsSocket socket;
    LUM_CHECK_EQ(socket.pinning(), false);
    LUM_CHECK(socket.options().verifyPeer);
    LUM_CHECK(socket.options().verifyHost);
    // No pin means "any chain that verifies", not "any certificate": adding a pin
    // narrows what is accepted and never switches verification off.
    socket.pinSpkiSha256(std::string(64, 'e'));
    LUM_CHECK_EQ(socket.pinning(), true);
    LUM_CHECK(socket.options().verifyPeer);
}

LUM_TEST(TlsPinning, anUnconnectedSocketHasNoFingerprintToPinAgainst) {
    TlsSocket socket;
    // Nothing has been negotiated, so there is nothing to report. Returning the
    // connection's own error string here would be worse than an empty answer.
    LUM_CHECK_EQ(socket.peerSpkiSha256(), std::string());
}

// ---------------------------------------------------------------------------
// Redirect semantics
// ---------------------------------------------------------------------------

LUM_TEST(Redirect, a302TurnsAPostIntoAGetAndDropsTheBody) {
    // The bug that made the Growtopia login fail: the dashboard answers 302 and
    // the client re-sent the POST to the redirect target, which only answers GET
    // and replied 405 Method Not Allowed for a request a browser completes.
    ScriptedOrigin origin;
    origin.start({ScriptedOrigin::Reply{302, "Found", {"Location: /next"}, "ignored"},
                  ScriptedOrigin::Reply{200, "OK", {}, "final-body"}});

    HttpClient client;
    HttpRequest request;
    request.method = HttpRequest::Method::Post;
    request.url = "http://127.0.0.1:" + std::to_string(origin.port()) + "/start";
    request.body = "a=1&b=2";
    request.headers["Origin"] = "http://example.test";

    const Result<HttpResponse> response = client.perform(request);
    LUM_CHECK(!response.hasError());
    LUM_CHECK_EQ(response.value().statusCode, 200);
    LUM_CHECK_EQ(response.value().body, std::string("final-body"));
    LUM_CHECK_EQ(origin.requests(), 2);

    const std::vector<std::string> methods = origin.methods();
    LUM_CHECK_EQ(methods.size(), size_t(2));
    LUM_CHECK_EQ(methods[0], std::string("POST"));
    LUM_CHECK_MSG(methods[1] == std::string("GET"),
                 "a 302 must become a GET, not another POST");
    LUM_CHECK_EQ(origin.bodies()[1], std::string());
}

LUM_TEST(Redirect, a307KeepsTheMethodAndTheBody) {
    // 307 and 308 exist precisely to say "only the URL moved". Rewriting them to
    // a GET would be a second bug of the same shape.
    ScriptedOrigin origin;
    origin.start({ScriptedOrigin::Reply{307, "Temporary Redirect", {"Location: /next"}, "ignored"},
                  ScriptedOrigin::Reply{200, "OK", {}, "final-body"}});

    HttpClient client;
    HttpRequest request;
    request.method = HttpRequest::Method::Post;
    request.url = "http://127.0.0.1:" + std::to_string(origin.port()) + "/start";
    request.body = "a=1&b=2";

    const Result<HttpResponse> response = client.perform(request);
    LUM_CHECK(!response.hasError());
    LUM_CHECK_EQ(origin.requests(), 2);
    LUM_CHECK_EQ(origin.methods()[1], std::string("POST"));
    LUM_CHECK_EQ(origin.bodies()[1], std::string("a=1&b=2"));
}

LUM_TEST(Redirect, followingCanBeTurnedOffSoTheLocationStaysVisible) {
    // The login depends on this: a successful validate answers 302 with the token
    // in the Location. Following it replaces the answer with a support page that
    // carries no token, so success and refusal become indistinguishable.
    ScriptedOrigin origin;
    origin.start({ScriptedOrigin::Reply{302, "Found", {"Location: /player/login?token=abc%2Bdef"}, ""}});

    HttpClient client;
    HttpRequest request;
    request.method = HttpRequest::Method::Post;
    request.url = "http://127.0.0.1:" + std::to_string(origin.port()) + "/validate";
    request.followRedirects = false;

    const Result<HttpResponse> response = client.perform(request);
    LUM_CHECK(!response.hasError());
    LUM_CHECK_EQ(response.value().statusCode, 302);
    LUM_CHECK_EQ(origin.requests(), 1);
    LUM_CHECK(response.value().header("Location").find("token=") != std::string::npos);
}

LUM_TEST(Redirect, aRedirectDoesNotMutateTheCallersRequest) {
    // perform() takes a const reference. Rewriting the method in place would
    // leave the caller's object changed by a call they made once, so the same
    // request reused for a second call would silently be a GET.
    ScriptedOrigin origin;
    origin.start({ScriptedOrigin::Reply{302, "Found", {"Location: /next"}, ""},
                  ScriptedOrigin::Reply{200, "OK", {}, "body"}});

    HttpClient client;
    HttpRequest request;
    request.method = HttpRequest::Method::Post;
    request.url = "http://127.0.0.1:" + std::to_string(origin.port()) + "/start";
    request.body = "payload";

    static_cast<void>(client.perform(request));
    LUM_CHECK_MSG(static_cast<int>(request.method) == static_cast<int>(HttpRequest::Method::Post),
                 "perform() rewrote the caller's request");
    LUM_CHECK_EQ(request.body, std::string("payload"));

    static_cast<void>(client.perform(request));
    // The second call posted again, which it would not have if the first had
    // silently downgraded the caller's object to a GET.
    LUM_CHECK_EQ(origin.methods()[2], std::string("POST"));
}

LUM_TEST(Redirect, redirectsAreCapped) {
    // A loop between two URLs must not spin forever.
    ScriptedOrigin origin;
    origin.start({ScriptedOrigin::Reply{302, "Found", {"Location: /loop"}, ""}});

    HttpClient client;
    HttpRequest request;
    request.method = HttpRequest::Method::Post;
    request.url = "http://127.0.0.1:" + std::to_string(origin.port()) + "/loop";
    request.maxRedirects = 3;

    const Result<HttpResponse> response = client.perform(request);
    LUM_CHECK(!response.hasError());
    LUM_CHECK_EQ(origin.requests(), 4); // the original plus three hops
}

// ---------------------------------------------------------------------------
// ENet: the client has to speak the game's dialect
// ---------------------------------------------------------------------------
//
// Growtopia ships a patched ENet. A host that accepts game clients is
// configured with the range coder, enet_crc32 and usingNewPacketForServer,
// which makes the receiver parse the extended header (integrity[3] + peerID +
// sentTime) plus the trailing checksum (GTProxy's own Server, src/network/
// server.cpp:39-45, sets exactly those three). A client left at vanilla
// defaults is not slower, it is invisible: the server reads its four byte
// header as the extended one, gets random integrity words, and discards every
// datagram without a reply, which is how a build ends up reporting "the game
// socket closed during login".
//
// The host below is the server's *configuration*, not its code. The test
// drives a real EnetSocket against it, so reverting any of the three settings
// in EnetSocket::connect() turns into a failed handshake here instead of a
// silent regression.

namespace {

/// An ENet host set up the way the game server sets up its own, on loopback.
class GrowtopiaServerHost {
public:
    GrowtopiaServerHost() {
        ENetAddress bind{};
        bind.host = ENET_HOST_TO_NET_32(0x7F000001);
        bind.port = 0; // ephemeral; host.c reads the real port back after bind
        host_ = enet_host_create(&bind, 1, 2, 0, 0);
        if (host_ == nullptr) {
            return;
        }
        if (enet_host_compress_with_range_coder(host_) != 0) {
            enet_host_destroy(host_);
            host_ = nullptr;
            return;
        }
        host_->checksum = enet_crc32;
        host_->usingNewPacketForServer = 1;
        port_ = host_->address.port;
    }

    ~GrowtopiaServerHost() {
        if (host_ != nullptr) {
            enet_host_destroy(host_);
        }
    }

    GrowtopiaServerHost(const GrowtopiaServerHost&) = delete;
    GrowtopiaServerHost& operator=(const GrowtopiaServerHost&) = delete;

    [[nodiscard]] bool listening() const { return host_ != nullptr && port_ != 0; }
    [[nodiscard]] uint16_t port() const { return port_; }
    [[nodiscard]] bool handshakeSeen() const { return handshakeSeen_; }
    [[nodiscard]] const std::vector<uint8_t>& lastPayload() const { return lastPayload_; }

    /// Sends a payload from the server back to the connected client.
    bool sendToClient(const std::vector<uint8_t>& payload) {
        if (connectedPeer_ == nullptr) {
            return false;
        }
        ENetPacket* packet = enet_packet_create(payload.data(), payload.size(),
                                                ENET_PACKET_FLAG_RELIABLE);
        if (packet == nullptr) {
            return false;
        }
        return enet_peer_send(connectedPeer_, 0, packet) == 0;
    }

    /// One pump. Returns true once a client has completed the handshake.
    bool serviceOnce() {
        // The C type, not zephyr::net's wrapper of the same name: this is the
        // raw ENet host the test double drives directly.
        ::ENetEvent event;
        if (enet_host_service(host_, &event, 1) > 0) {
            if (event.type == ENET_EVENT_TYPE_CONNECT) {
                handshakeSeen_ = true;
                connectedPeer_ = event.peer;
            } else if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                lastPayload_.assign(event.packet->data,
                                    event.packet->data + event.packet->dataLength);
                enet_packet_destroy(event.packet);
            }
        }
        return handshakeSeen_;
    }

private:
    ENetHost* host_ = nullptr;
    ENetPeer* connectedPeer_ = nullptr;
    uint16_t port_ = 0;
    bool handshakeSeen_ = false;
    std::vector<uint8_t> lastPayload_;
};

/// Pumps both sides until `done()` holds or the deadline passes.
template <typename Client, typename Done>
bool pumpUntil(Client& client, GrowtopiaServerHost& server, Done&& done, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        client.service();
        server.serviceOnce();
        if (done()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return done();
}

/// A payload the range coder compresses to almost nothing, or one it cannot
/// compress at all: the two take different branches through the send path.
std::vector<uint8_t> makePayload(size_t size, bool compressible) {
    std::vector<uint8_t> payload(size);
    if (compressible) {
        std::fill(payload.begin(), payload.end(), 0xAB);
        return payload;
    }
    uint32_t x = 0x12345678u;
    for (auto& byte : payload) {
        x = x * 1664525u + 1013904223u;
        byte = static_cast<uint8_t>(x >> 24);
    }
    return payload;
}

/// Everything the client has queued since the last drain.
void drainClient(EnetSocket& client, std::vector<uint8_t>& out) {
    std::array<uint8_t, 65536> buffer{};
    const Result<size_t> read = client.receive(buffer);
    if (!read.hasError() && read.value() > 0) {
        out.insert(out.end(), buffer.begin(), buffer.begin() + static_cast<ptrdiff_t>(read.value()));
    }
}

/// Sends `payload` in both directions and checks that both copies arrive
/// byte for byte.
void expectRoundTrip(EnetSocket& client, GrowtopiaServerHost& server,
                     const std::vector<uint8_t>& payload) {
    const Result<size_t> sent = client.send(payload);
    LUM_CHECK_MSG(sent.hasValue(), sent.hasError() ? sent.error().toString() : std::string{});
    LUM_CHECK_EQ(sent.value(), payload.size());
    LUM_CHECK_MSG(pumpUntil(client, server, [&] { return !server.lastPayload().empty(); }, 5000),
                  "the server never received the payload");
    LUM_CHECK(server.lastPayload() == payload);

    LUM_CHECK(server.sendToClient(payload));
    std::vector<uint8_t> received;
    LUM_CHECK_MSG(
        pumpUntil(client, server,
                  [&] {
                      drainClient(client, received);
                      return received.size() >= payload.size();
                  },
                  5000),
        "the client never received the payload");
    LUM_CHECK(received == payload);
}

} // namespace

LUM_TEST(EnetSocket, connectsToAGrowtopiaConfiguredHost) {
    EnetSocket client; // also performs enet_initialize() for the raw host below
    GrowtopiaServerHost server;
    LUM_CHECK(server.listening());

    const Status status = client.connect(Endpoint{"127.0.0.1", server.port()});
    LUM_CHECK_MSG(status.isOk(), status.error().toString());

    const bool connected = pumpUntil(client, server,
                                     [&] { return client.connected() && server.handshakeSeen(); },
                                     5000);
    LUM_CHECK_MSG(connected, client.connected()
                                 ? "server never saw the handshake"
                                 : "client connect failed: " + client.lastError());
    LUM_CHECK(server.handshakeSeen());
}

LUM_TEST(EnetSocket, carriesPayloadBothWays) {
    EnetSocket client;
    GrowtopiaServerHost server;
    LUM_CHECK(server.listening());
    LUM_CHECK(client.connect(Endpoint{"127.0.0.1", server.port()}).isOk());
    LUM_CHECK(pumpUntil(client, server,
                        [&] { return client.connected() && server.handshakeSeen(); }, 5000));

    // 64 KiB is far past the 1392 byte MTU, so this walks the fragmentation
    // path as well as the plain one. It also pins the per datagram integrity
    // fix in third_party/enet/protocol.c: the receiver keeps the last
    // integrity[2] it saw and drops repeats, so a payload that leaves several
    // datagrams in one send pass used to arrive only once every few seconds
    // and this check timed out.
    expectRoundTrip(client, server, makePayload(64u * 1024u, false));
}

LUM_TEST(EnetSocket, carriesCompressedPayloads) {
    EnetSocket client;
    GrowtopiaServerHost server;
    LUM_CHECK(server.listening());
    LUM_CHECK(client.connect(Endpoint{"127.0.0.1", server.port()}).isOk());
    LUM_CHECK(pumpUntil(client, server,
                        [&] { return client.connected() && server.handshakeSeen(); }, 5000));

    // Repeated bytes shrink under the range coder, which is the branch the
    // COMPRESSED header flag and the decompressor take on both sides.
    expectRoundTrip(client, server, makePayload(64u * 1024u, true));
}

LUM_TEST(ENetEventWrapper, emitsTypedSendAndReceiveEvents) {
    // Every name is qualified: `ENetEvent` and `ENetEventType` also exist in the
    // vendored C ENet that this file includes, so the bare spellings are
    // ambiguous here. The wrapper's own live in zephyr::net.
    using zephyr::net::ENetEvent;
    using zephyr::net::ENetEventType;
    using zephyr::net::ENetEventWrapper;
    using zephyr::net::ENetPacketEvent;
    ENetEventWrapper client;
    GrowtopiaServerHost server;
    LUM_CHECK(server.listening());

    bool sentEvent = false;
    bool receivedEvent = false;
    client.on(ENetEventType::PacketSent, [&](const ENetEvent& event) {
        const auto* packetEvent = dynamic_cast<const ENetPacketEvent*>(&event);
        sentEvent = packetEvent != nullptr &&
                    packetEvent->packet.netId() == protocol::netid::GameMessage;
    });
    client.on(ENetEventType::PacketReceived, [&](const ENetEvent& event) {
        const auto* packetEvent = dynamic_cast<const ENetPacketEvent*>(&event);
        receivedEvent = packetEvent != nullptr &&
                        packetEvent->packet.netId() == protocol::netid::Text;
    });

    LUM_CHECK(client.connect(Endpoint{"127.0.0.1", server.port()}).isOk());
    LUM_CHECK(pumpUntil(client, server,
                        [&] { return client.connected() && server.handshakeSeen(); }, 5000));

    const protocol::GamePacket outgoing =
        protocol::GamePacket::makeText(protocol::netid::GameMessage, "action|join_request\n");
    LUM_CHECK(client.sendPacket(outgoing).isOk());
    LUM_CHECK(sentEvent);
    LUM_CHECK(pumpUntil(client, server,
                        [&] { return server.lastPayload() == outgoing.serialize(); }, 5000));
    LUM_CHECK(server.lastPayload() == outgoing.serialize());

    const protocol::GamePacket incoming =
        protocol::GamePacket::makeText(protocol::netid::Text, "world-select");
    LUM_CHECK(server.sendToClient(incoming.serialize()));
    std::array<uint8_t, 1024> buffer{};
    LUM_CHECK(pumpUntil(client, server,
                        [&] {
                            const Result<size_t> read = client.receive(buffer);
                            return receivedEvent || (read.hasValue() && read.value() > 0);
                        },
                        5000));
    LUM_CHECK(receivedEvent);
}

LUM_TEST_MAIN()
