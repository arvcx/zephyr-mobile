#include "Network/NetworkUtils.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <memory>
#include <thread>

namespace zephyr::net {
namespace {
struct Resolution {
    std::atomic<bool> done{false};
    int error = 0;
    std::vector<ResolvedAddress> addresses;
};
std::shared_ptr<Resolution> startResolve(std::string host, uint16_t port) {
    auto state = std::make_shared<Resolution>();
    std::thread([state, host = std::move(host), port] {
        addrinfo hints{}; hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
        addrinfo* result = nullptr;
        state->error = ::getaddrinfo(host.c_str(), nullptr, &hints, &result);
        for (auto* node = result; node != nullptr; node = node->ai_next) {
            char address[INET6_ADDRSTRLEN]{};
            const void* raw = nullptr;
            const char* family = nullptr;
            if (node->ai_family == AF_INET) {
                raw = &reinterpret_cast<sockaddr_in*>(node->ai_addr)->sin_addr; family = "ipv4";
            } else if (node->ai_family == AF_INET6) {
                raw = &reinterpret_cast<sockaddr_in6*>(node->ai_addr)->sin6_addr; family = "ipv6";
            }
            if (raw && ::inet_ntop(node->ai_family, raw, address, sizeof(address)))
                state->addresses.push_back({address, port, family});
        }
        if (result) ::freeaddrinfo(result);
        state->done.store(true, std::memory_order_release);
    }).detach();
    return state;
}
Result<std::vector<ResolvedAddress>> resultOf(const std::shared_ptr<Resolution>& state) {
    if (state->error != 0)
        return Error(ErrorCode::RESOLVE_FAILED, std::string("cannot resolve host: ") + ::gai_strerror(state->error));
    if (state->addresses.empty()) return Error(ErrorCode::RESOLVE_FAILED, "host resolved without usable addresses");
    return state->addresses;
}
}
Status initializeNetworking() { return Status::ok(); }
void shutdownNetworking() {}
Result<Endpoint> parseEndpoint(std::string_view text, uint16_t defaultPort) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    if (text.empty()) return Error(ErrorCode::INVALID_ARGUMENT, "empty endpoint");
    std::string_view host = text, portText;
    if (text.front() == '[') {
        const auto close = text.find(']');
        if (close == std::string_view::npos || (close + 1 < text.size() && text[close + 1] != ':'))
            return Error(ErrorCode::INVALID_ARGUMENT, "invalid IPv6 endpoint");
        host = text.substr(1, close - 1);
        if (close + 1 < text.size()) portText = text.substr(close + 2);
    } else {
        const auto colon = text.rfind(':');
        if (colon != std::string_view::npos && text.find(':') == colon) {
            host = text.substr(0, colon); portText = text.substr(colon + 1);
        }
    }
    unsigned port = defaultPort;
    if (!portText.empty()) {
        auto [end, err] = std::from_chars(portText.data(), portText.data() + portText.size(), port);
        if (err != std::errc{} || end != portText.data() + portText.size() || port > 65535)
            return Error(ErrorCode::INVALID_ARGUMENT, "invalid endpoint port");
    }
    return Endpoint{host.empty() ? "127.0.0.1" : std::string(host), static_cast<uint16_t>(port)};
}
Result<std::vector<ResolvedAddress>> resolve(std::string_view host, uint16_t port, bool ignoreHostsFile) {
    if (host.empty()) return Error(ErrorCode::INVALID_ARGUMENT, "cannot resolve an empty host");
    std::string name(host);
    in_addr v4{}; in6_addr v6{};
    if (::inet_pton(AF_INET, name.c_str(), &v4) == 1) return std::vector<ResolvedAddress>{{name, port, "ipv4"}};
    if (::inet_pton(AF_INET6, name.c_str(), &v6) == 1) return std::vector<ResolvedAddress>{{name, port, "ipv6"}};
    // Android has no hosts file for the resolver to consult, so the system
    // resolver (getaddrinfo through netd) is DNS-only by construction:
    // ignoreHostsFile needs no branch here. Failing closed instead (the old
    // behaviour) broke every direct login once the desktop made
    // ignore-hosts the default for non-proxy bots.
    (void)ignoreHostsFile;
    auto state = startResolve(name, port);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!state->done.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() >= deadline) return Error(ErrorCode::SOCKET_TIMEOUT, "DNS lookup timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return resultOf(state);
}
struct ResolveOperation { std::shared_ptr<Resolution> state; };
Result<ResolveOperation*> resolveAsync(std::string_view host, uint16_t port) {
    if (host.empty()) return Error(ErrorCode::INVALID_ARGUMENT, "cannot resolve an empty host");
    return new ResolveOperation{startResolve(std::string(host), port)};
}
void resolveCancel(ResolveOperation* operation) { delete operation; }
bool resolveFinished(const ResolveOperation* operation) { return operation && operation->state->done.load(std::memory_order_acquire); }
Result<std::vector<ResolvedAddress>> resolvePoll(ResolveOperation* operation) {
    if (!operation || !resolveFinished(operation)) return Error(ErrorCode::SOCKET_TIMEOUT, "DNS lookup is not complete");
    auto state = operation->state; delete operation; return resultOf(state);
}
std::string hostName() { char name[256]{}; return ::gethostname(name, sizeof(name) - 1) == 0 ? name : "unknown"; }
std::string localAddress() { auto addresses = resolve(hostName(), 0); return addresses.hasError() ? "127.0.0.1" : addresses.value().front().address; }
Result<uint16_t> findFreePort(std::string_view bindAddress) {
    int fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return lastSocketError();
    sockaddr_in address{}; address.sin_family = AF_INET;
    std::string host = bindAddress.empty() ? "127.0.0.1" : std::string(bindAddress);
    if (::inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1) { ::close(fd); return Error(ErrorCode::INVALID_ARGUMENT, "invalid bind address"); }
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) { auto e = lastSocketError(); ::close(fd); return e; }
    socklen_t length = sizeof(address);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) != 0) { auto e = lastSocketError(); ::close(fd); return e; }
    ::close(fd); return ntohs(address.sin_port);
}
std::string toString(NativeSocket socket) { return "socket:" + std::to_string(socket); }
Error lastSocketError() { return Error(ErrorCode::SOCKET_CREATE_FAILED, std::strerror(errno)); }
std::vector<std::string> splitList(std::string_view text) {
    std::vector<std::string> out; std::string current;
    for (char c : text) {
        if (c == ',' || c == ';' || std::isspace(static_cast<unsigned char>(c))) {
            if (!current.empty()) { out.push_back(std::move(current)); current.clear(); }
        } else current.push_back(c);
    }
    if (!current.empty()) out.push_back(std::move(current));
    return out;
}
} // namespace zephyr::net
