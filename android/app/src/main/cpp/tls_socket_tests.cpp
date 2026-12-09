#include "Network/TlsSocket.hpp"
#include "Network/HttpClient.hpp"
#include "Network/Socks5.hpp"
#include <memory>
#include <openssl/ssl.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <poll.h>
#include <signal.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace zephyr::net;
namespace {
struct TestServer {
    int listener = -1; uint16_t port = 0; SSL_CTX* context = nullptr; std::thread worker; std::atomic<bool> exchangeOk{false};
    TestServer(const char* cert, const char* key, bool exchange, bool http = false) {
        context = SSL_CTX_new(TLS_server_method());
        if (!context || SSL_CTX_use_certificate_chain_file(context, cert) != 1 ||
            SSL_CTX_use_PrivateKey_file(context, key, SSL_FILETYPE_PEM) != 1) return;
        listener = ::socket(AF_INET, SOCK_STREAM, 0); if (listener < 0) return;
        sockaddr_in bind{}; bind.sin_family = AF_INET; bind.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(listener, reinterpret_cast<sockaddr*>(&bind), sizeof(bind)) != 0 || ::listen(listener, 1) != 0) return;
        socklen_t length = sizeof(bind); if (::getsockname(listener, reinterpret_cast<sockaddr*>(&bind), &length) != 0) return;
        port = ntohs(bind.sin_port);
        worker = std::thread([this, exchange, http] {
            pollfd wait{listener, POLLIN, 0}; if (::poll(&wait, 1, 5000) <= 0) return;
            int fd = ::accept(listener, nullptr, nullptr); if (fd < 0) return;
            timeval timeout{5,0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
            SSL* ssl = SSL_new(context); if (!ssl) { ::close(fd); return; }
            SSL_set_fd(ssl, fd);
            const int accepted = SSL_accept(ssl);
            if (accepted == 1 && http) {
                std::string request; std::array<char, 1024> data{};
                while (request.find("\r\n\r\n") == std::string::npos && request.size() < 16384) {
                    const int n = SSL_read(ssl, data.data(), static_cast<int>(data.size()));
                    if (n <= 0) break;
                    request.append(data.data(), static_cast<size_t>(n));
                }
                const std::string response = "HTTP/1.1 200 OK\r\nContent-Length: 7\r\nConnection: close\r\n\r\nproxied";
                exchangeOk = request.find("GET /test HTTP/1.1") == 0 && SSL_write(ssl, response.data(), static_cast<int>(response.size())) == static_cast<int>(response.size());
            } else if (accepted == 1 && exchange) {
                std::vector<unsigned char> data(12000, 'A');
                bool good = SSL_write(ssl, data.data(), static_cast<int>(data.size())) == static_cast<int>(data.size());
                std::vector<unsigned char> received(65536); size_t total = 0;
                while (good && total < received.size()) {
                    int n = SSL_read(ssl, received.data() + total, static_cast<int>(received.size() - total));
                    if (n <= 0) { good = false; break; }
                    total += static_cast<size_t>(n);
                }
                exchangeOk = good && std::all_of(received.begin(), received.end(), [](unsigned char c) { return c == 'B'; });
            }
            SSL_shutdown(ssl); SSL_free(ssl); ::close(fd);
        });
    }
    ~TestServer() { if (worker.joinable()) worker.join(); if (listener >= 0) ::close(listener); if (context) SSL_CTX_free(context); }
};
bool readExact(int fd, void* data, size_t count) {
    auto* bytes = static_cast<unsigned char*>(data);
    while (count) { const auto got = ::recv(fd, bytes, count, 0); if (got <= 0) return false; bytes += got; count -= static_cast<size_t>(got); }
    return true;
}
bool writeExact(int fd, const void* data, size_t count) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    while (count) { const auto sent = ::send(fd, bytes, count, MSG_NOSIGNAL); if (sent <= 0) return false; bytes += sent; count -= static_cast<size_t>(sent); }
    return true;
}
struct RelayProxy {
    int listener = -1; uint16_t port = 0; std::thread worker; std::atomic<bool> remoteNameSeen{false};
    explicit RelayProxy(uint16_t targetPort) {
        listener = ::socket(AF_INET, SOCK_STREAM, 0); if (listener < 0) return;
        sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(listener, 1) != 0) return;
        socklen_t len = sizeof(addr); if (::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len) != 0) return;
        port = ntohs(addr.sin_port);
        worker = std::thread([this, targetPort] {
            pollfd ready{listener, POLLIN, 0}; if (::poll(&ready, 1, 5000) <= 0) return;
            int peer = ::accept(listener, nullptr, nullptr); if (peer < 0) return;
            timeval timeout{5, 0}; setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            std::array<unsigned char, 3> hello{}; const unsigned char method[]{5, 0};
            std::array<unsigned char, 5> header{}; std::array<unsigned char, 11> address{};
            bool ok = readExact(peer, hello.data(), hello.size()) && hello == std::array<unsigned char,3>{5,1,0} &&
                writeExact(peer, method, sizeof(method)) && readExact(peer, header.data(), header.size()) &&
                header == std::array<unsigned char,5>{5,1,0,3,9} && readExact(peer, address.data(), address.size()) &&
                std::memcmp(address.data(), "localhost", 9) == 0 && address[9] == (targetPort >> 8) && address[10] == (targetPort & 255);
            remoteNameSeen = ok;
            int upstream = ::socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in target{}; target.sin_family = AF_INET; target.sin_addr.s_addr = htonl(INADDR_LOOPBACK); target.sin_port = htons(targetPort);
            if (upstream < 0 || !ok || ::connect(upstream, reinterpret_cast<sockaddr*>(&target), sizeof(target)) != 0) {
                if (upstream >= 0) ::close(upstream); ::close(peer); return;
            }
            const unsigned char reply[]{5,0,0,1,127,0,0,1,0,1}; ok = writeExact(peer, reply, sizeof(reply));
            while (ok) {
                pollfd fds[]{{peer, POLLIN, 0}, {upstream, POLLIN, 0}};
                if (::poll(fds, 2, 5000) <= 0) break;
                for (int i = 0; i < 2 && ok; ++i) {
                    if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                    unsigned char buf[16384]; int source = i == 0 ? peer : upstream; int dest = i == 0 ? upstream : peer;
                    auto n = ::recv(source, buf, sizeof(buf), 0); if (n <= 0 || !writeExact(dest, buf, static_cast<size_t>(n))) ok = false;
                }
            }
            ::close(upstream); ::close(peer);
        });
    }
    ~RelayProxy() { if (worker.joinable()) worker.join(); if (listener >= 0) ::close(listener); }
};
bool connectTest(const char* cert, const char* key, const char* ca, const char* name, bool expected, bool exchange, bool pinMismatch = false, bool viaProxy = false) {
    TestServer server(cert, key, exchange); if (!server.port) return false;
    TlsOptions options; options.serverName = name; if (ca) options.caFile = ca;
    if (pinMismatch) options.pinnedSpki = {std::string(64, '0')};
    TlsSocket socket; socket.setOptions(options);
    SocketOptions timeout; timeout.connectTimeoutMs = 3000;
    std::unique_ptr<RelayProxy> proxy;
    zephyr::core::Status connected = zephyr::core::Error(zephyr::core::ErrorCode::SOCKET_CONNECT_FAILED, "not connected");
    if (viaProxy) {
        proxy = std::make_unique<RelayProxy>(server.port);
        auto tcp = std::make_unique<TcpSocket>();
        connected = tcp->connectBlocking({"127.0.0.1", proxy->port}, timeout);
        if (connected.isOk()) connected = socks5Handshake(*tcp, {"localhost", server.port}, Socks5Options{});
        if (connected.isOk()) connected = socket.adopt(std::move(tcp), options);
    } else connected = socket.connect({"127.0.0.1", server.port}, timeout);
    bool ok = connected.isOk() == expected;
    if (!connected.isOk() && expected) std::printf("TLS setup: %s\n", connected.error().toString().c_str());
    if (!connected.isOk() && !expected) {
        const auto message = connected.error().toString();
        ok = message.find("TLS_CERTIFICATE_ERROR") != std::string::npos;
    }
    if (!ok) std::printf("unexpected TLS result (%s): %s\n", name, connected.isOk() ? "connected" : connected.error().toString().c_str());
    if (ok && expected && exchange) {
        std::array<unsigned char,1> first{}; auto read = socket.receiveBlocking(first, 3000);
        ok = !read.hasError() && read.value() == 1 && first[0] == 'A';
        std::vector<unsigned char> rest(11999); size_t total = 0;
        const auto started = std::chrono::steady_clock::now();
        while (ok && total < rest.size()) {
            auto next = socket.receiveBlocking(std::span<unsigned char>(rest).subspan(total), 800);
            if (next.hasError() || next.value() == 0) { ok = false; break; }
            total += next.value();
        }
        ok = ok && std::chrono::steady_clock::now() - started < std::chrono::seconds(2) &&
             std::all_of(rest.begin(), rest.end(), [](unsigned char c) { return c == 'A'; });
        std::vector<unsigned char> outbound(65536, 'B');
        auto sent = socket.sendBlocking(outbound, 3000);
        ok = ok && sent.hasValue() && sent.value() == outbound.size();
    }
    socket.close();
    if (server.worker.joinable()) server.worker.join();
    if (!ok || (exchange && !server.exchangeOk) || (proxy && !proxy->remoteNameSeen))
        std::printf("TLS test detail: connected=%d ok=%d exchange=%d proxy=%d\n", connected.isOk(), ok, static_cast<int>(server.exchangeOk.load()), proxy ? static_cast<int>(proxy->remoteNameSeen.load()) : -1);
    return ok && (!exchange || server.exchangeOk) && (!proxy || proxy->remoteNameSeen);
}
bool testHttpTlsProxy(const char* cert, const char* key) {
    TestServer server(cert, key, false, true); if (!server.port) return false;
    RelayProxy proxy(server.port); if (!proxy.port) return false;
    HttpClient client; Socks5Options options; options.host = "127.0.0.1"; options.port = proxy.port;
    client.setProxy(options); client.setInsecure(true); // only this loopback fixture uses a self-signed test certificate
    auto response = client.get("https://localhost:" + std::to_string(server.port) + "/test", 3000);
    if (server.worker.joinable()) server.worker.join();
    return response.hasValue() && response.value().statusCode == 200 && response.value().body == "proxied" &&
           server.exchangeOk && proxy.remoteNameSeen;
}
bool testProxyFailClosed() {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0); if (fd < 0) return false;
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || ::listen(fd, 1)) { ::close(fd); return false; }
    socklen_t len = sizeof(address); ::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &len);
    HttpClient client; Socks5Options proxy; proxy.host = "127.0.0.1"; proxy.port = 1; client.setProxy(proxy);
    auto result = client.get("http://127.0.0.1:" + std::to_string(ntohs(address.sin_port)) + "/", 1000);
    pollfd check{fd, POLLIN, 0}; const bool noConnection = ::poll(&check, 1, 100) == 0;
    ::close(fd); return result.hasError() && noConnection;
}
bool testHttpsDowngrade(const char* cert, const char* key) {
    int plain = ::socket(AF_INET, SOCK_STREAM, 0), tls = ::socket(AF_INET, SOCK_STREAM, 0);
    if (plain < 0 || tls < 0) return false;
    sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(plain, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) || ::listen(plain, 1) ||
        ::bind(tls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) || ::listen(tls, 1)) return false;
    socklen_t len = sizeof(addr); ::getsockname(plain, reinterpret_cast<sockaddr*>(&addr), &len); const auto plainPort = ntohs(addr.sin_port);
    ::getsockname(tls, reinterpret_cast<sockaddr*>(&addr), &len); const auto tlsPort = ntohs(addr.sin_port);
    SSL_CTX* context = SSL_CTX_new(TLS_server_method());
    if (!context || SSL_CTX_use_certificate_chain_file(context, cert) != 1 || SSL_CTX_use_PrivateKey_file(context, key, SSL_FILETYPE_PEM) != 1) return false;
    std::thread server([&] {
        pollfd wait{tls, POLLIN, 0}; if (::poll(&wait, 1, 5000) <= 0) return;
        int fd = ::accept(tls, nullptr, nullptr); if (fd < 0) return;
        SSL* ssl = SSL_new(context); SSL_set_fd(ssl, fd);
        if (SSL_accept(ssl) == 1) {
            std::array<char,4096> request{}; SSL_read(ssl, request.data(), request.size());
            std::string response = "HTTP/1.1 307 Temporary Redirect\r\nLocation: http://127.0.0.1:" + std::to_string(plainPort) + "/collect\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            SSL_write(ssl, response.data(), static_cast<int>(response.size()));
        }
        SSL_shutdown(ssl); SSL_free(ssl); ::close(fd);
    });
    HttpClient client; client.setInsecure(true);
    auto response = client.postJson("https://127.0.0.1:" + std::to_string(tlsPort) + "/", "{\"secret\":\"test-only\"}", 3000);
    pollfd check{plain, POLLIN, 0}; bool noConnection = ::poll(&check, 1, 100) == 0;
    server.join(); SSL_CTX_free(context); ::close(plain); ::close(tls);
    return response.hasError() && noConnection;
}

}
int main(int argc, char** argv) {
    if (argc != 3) { std::puts("usage: tls_socket_tests cert.pem key.pem"); return 2; }
    ::signal(SIGPIPE, SIG_IGN);
    const char* cert=argv[1]; const char* key=argv[2];
    if (!connectTest(cert,key,cert,"localhost",true,true)) { std::puts("FAIL trusted TLS exchange and buffered reads"); return 1; }
    std::puts("PASS trusted TLS exchange and buffered reads");
    if (!connectTest(cert,key,cert,"localhost",true,true,false,true)) { std::puts("FAIL trusted TLS through SOCKS5"); return 1; }
    std::puts("PASS trusted TLS through SOCKS5 with proxy-side hostname");
    if (!connectTest(cert,key,cert,"127.0.0.1",true,false)) { std::puts("FAIL IP SAN verification"); return 1; }
    std::puts("PASS IP SAN verification");
    if (!connectTest(cert,key,cert,"wrong.example",false,false)) { std::puts("FAIL hostname mismatch"); return 1; }
    std::puts("PASS hostname mismatch rejected");
    if (!connectTest(cert,key,nullptr,"localhost",false,false)) { std::puts("FAIL system roots or untrusted certificate"); return 1; }
#if defined(__ANDROID__)
    std::puts("PASS missing Android platform verifier fails closed");
#else
    std::puts("PASS system roots load and unknown CA rejected");
#endif
    if (!connectTest(cert,key,cert,"localhost",false,false,true)) { std::puts("FAIL incorrect SPKI pin"); return 1; }
    std::puts("PASS incorrect SPKI pin rejected");
    if (!testHttpTlsProxy(cert,key)) { std::puts("FAIL HTTPS over SOCKS5"); return 1; }
    std::puts("PASS HTTPS over SOCKS5 with proxy-side hostname");
    if (!testHttpsDowngrade(cert,key)) { std::puts("FAIL HTTPS redirect downgrade"); return 1; }
    std::puts("PASS HTTPS redirect downgrade rejected");
    if (!testProxyFailClosed()) { std::puts("FAIL HTTP proxy fail-closed"); return 1; }
    std::puts("PASS HTTP proxy fail-closed");
}

