#include "Network/NetworkUtils.hpp"

#include <algorithm>
#include <chrono>
#include <atomic>
#include <cctype>
#include <cstring>
#include <mutex>
#include <memory>
#include <thread>

#include <windows.h>
#define LUM_GAI_STRERROR(status) ::gai_strerrorA(status)

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windns.h>
#pragma comment(lib, "dnsapi.lib")
using socklen_type = int;
#define LUM_CLOSE_SOCKET closesocket
#define LUM_SOCKET_ERROR SOCKET_ERROR

namespace zephyr::net {

namespace {

std::once_flag g_initFlag;
std::atomic<int> g_initResult{-1};

void ensureInitialized() {
    std::call_once(g_initFlag, [] {
        WSADATA data{};
        const int result = WSAStartup(MAKEWORD(2, 2), &data);
        g_initResult.store(result == 0 ? 0 : -1);
    });
}

std::string trim(std::string_view text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

std::vector<ResolvedAddress> queryDnsAddresses(const std::string& host, uint16_t port) {
    std::vector<ResolvedAddress> addresses;
    // A wire query also excludes cached answers loaded from the hosts file.
    constexpr DWORD options = DNS_QUERY_NO_HOSTS_FILE | DNS_QUERY_WIRE_ONLY |
                              DNS_QUERY_TREAT_AS_FQDN;
    for (const WORD type : {WORD{DNS_TYPE_A}, WORD{DNS_TYPE_AAAA}}) {
        PDNS_RECORD raw = nullptr;
        const DNS_STATUS status = DnsQuery_UTF8(host.c_str(), type, options, nullptr, &raw, nullptr);
        const auto release = [](PDNS_RECORD records) { DnsRecordListFree(records, DnsFreeRecordList); };
        const std::unique_ptr<DNS_RECORD, decltype(release)> records(raw, release);
        if (status != ERROR_SUCCESS) continue;
        for (auto entry = records.get(); entry != nullptr; entry = entry->pNext) {
            if (entry->wType != type) continue;
            char buffer[INET6_ADDRSTRLEN] = {};
            const bool ipv4 = type == DNS_TYPE_A;
            const void* address = ipv4 ? static_cast<const void*>(&entry->Data.A.IpAddress)
                                       : static_cast<const void*>(&entry->Data.AAAA.Ip6Address);
            if (::inet_ntop(ipv4 ? AF_INET : AF_INET6, address, buffer, sizeof(buffer))) {
                addresses.push_back({buffer, port, ipv4 ? "ipv4" : "ipv6"});
            }
        }
    }
    return addresses;
}

} // namespace

Status initializeNetworking() {
    ensureInitialized();
    if (g_initResult.load() != 0) {
        return Error(ErrorCode::SOCKET_CREATE_FAILED, "networking initialisation failed");
    }
    return Status::ok();
}

void shutdownNetworking() {
    // Winsock is released when the process exits; keeping it alive avoids races
    // with sockets that are still tearing down during static destruction.
}

Result<Endpoint> parseEndpoint(std::string_view text, uint16_t defaultPort) {
    const std::string trimmed = trim(text);
    if (trimmed.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "endpoint is empty");
    }

    if (trimmed.front() == '[') {
        const size_t close = trimmed.find(']');
        if (close == std::string::npos) {
            return Error(ErrorCode::INVALID_ARGUMENT, "malformed IPv6 endpoint: " + trimmed);
        }
        Endpoint endpoint;
        endpoint.host = trimmed.substr(1, close - 1);
        if (close + 1 < trimmed.size() && trimmed[close + 1] == ':') {
            const std::string portText = trimmed.substr(close + 2);
            endpoint.port = static_cast<uint16_t>(std::stoi(portText));
        } else {
            endpoint.port = defaultPort;
        }
        return endpoint;
    }

    const size_t colon = trimmed.rfind(':');
    if (colon == std::string::npos || trimmed.find(':') != colon) {
        // No colon at all, or several (bare IPv6): treat everything as host.
        Endpoint endpoint;
        endpoint.host = trimmed;
        endpoint.port = defaultPort;
        return endpoint;
    }

    Endpoint endpoint;
    endpoint.host = trimmed.substr(0, colon);
    const std::string portText = trimmed.substr(colon + 1);
    if (portText.empty()) {
        endpoint.port = defaultPort;
    } else {
        for (const char c : portText) {
            if (!std::isdigit(static_cast<unsigned char>(c))) {
                return Error(ErrorCode::INVALID_ARGUMENT, "port is not numeric in endpoint: " + trimmed);
            }
        }
        const long value = std::stol(portText);
        if (value < 0 || value > 65535) {
            return Error(ErrorCode::INVALID_ARGUMENT, "port out of range in endpoint: " + trimmed);
        }
        endpoint.port = static_cast<uint16_t>(value);
    }
    if (endpoint.host.empty()) {
        endpoint.host = "127.0.0.1";
    }
    return endpoint;
}

Result<std::vector<ResolvedAddress>> resolve(std::string_view host, uint16_t port,
                                            bool ignoreHostsFile) {
    Status init = initializeNetworking();
    if (!init.isOk()) {
        return init.error();
    }
    if (host.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "cannot resolve an empty host");
    }

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    const std::string hostText(host);
    if (ignoreHostsFile) {
        in_addr ipv4{};
        if (::inet_pton(AF_INET, hostText.c_str(), &ipv4) == 1) {
            return std::vector<ResolvedAddress>{{hostText, port, "ipv4"}};
        }
        in6_addr ipv6{};
        if (::inet_pton(AF_INET6, hostText.c_str(), &ipv6) == 1) {
            return std::vector<ResolvedAddress>{{hostText, port, "ipv6"}};
        }
    }
    addrinfo* results = nullptr;
    // getaddrinfo is a blocking libc call with no timeout of its own, and
    // neither SO_RCVTIMEO nor a socket timeout covers it. On a machine whose
    // resolver is unreachable it blocks for as long as the resolver's own retry
    // schedule says, which on a dead nameserver is over two minutes. A login
    // that hangs that long with no output is indistinguishable from a hang, so
    // the call is given a deadline and the result is waited for separately.
    //
    // The detached thread is deliberate: a std::future destructor blocks on a
    // not-yet-ready promise, which would reintroduce exactly the wait being
    // avoided. Leaking one resolver thread per timeout is the lesser cost, and
    // it exits on its own as soon as the resolver gives up.
    struct Resolution {
        addrinfo* results = nullptr;
        std::vector<ResolvedAddress> dnsAddresses;
        int status = 0;
        std::atomic<bool> done{false};
        ~Resolution() { if (results != nullptr) ::freeaddrinfo(results); }
    };
    auto resolution = std::make_shared<Resolution>();
    std::thread resolver([resolution, hostText, hints, port, ignoreHostsFile] {
        if (ignoreHostsFile) {
            resolution->dnsAddresses = queryDnsAddresses(hostText, port);
        } else {
            resolution->status = ::getaddrinfo(hostText.c_str(), nullptr, &hints, &resolution->results);
        }
        resolution->done.store(true, std::memory_order_release);
    });
    resolver.detach();

    constexpr auto kResolveBudget = std::chrono::seconds(5);
    const auto deadline = std::chrono::steady_clock::now() + kResolveBudget;
    while (!resolution->done.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return Error(ErrorCode::RESOLVE_FAILED,
                         "the host name did not resolve within " +
                             std::to_string(kResolveBudget.count()) + "s")
                .with("host", hostText)
                .with("hint", "check the network and the resolver");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (ignoreHostsFile) {
        if (resolution->dnsAddresses.empty()) {
            return Error(ErrorCode::RESOLVE_FAILED, "DNS returned no addresses without the hosts file")
                .with("host", hostText);
        }
        return std::move(resolution->dnsAddresses);
    }
    const int status = resolution->status;
    if (status != 0 || resolution->results == nullptr) {
        return Error(ErrorCode::RESOLVE_FAILED, std::string("cannot resolve host: ") + LUM_GAI_STRERROR(status))
            .with("host", hostText);
    }
    results = resolution->results;

    std::vector<ResolvedAddress> addresses;
    for (addrinfo* entry = results; entry != nullptr; entry = entry->ai_next) {
        char buffer[INET6_ADDRSTRLEN] = {};
        ResolvedAddress address;
        address.port = port;
        if (entry->ai_family == AF_INET) {
            const auto* v4 = reinterpret_cast<sockaddr_in*>(entry->ai_addr);
            ::inet_ntop(AF_INET, &v4->sin_addr, buffer, sizeof(buffer));
            address.family = "ipv4";
        } else if (entry->ai_family == AF_INET6) {
            const auto* v6 = reinterpret_cast<sockaddr_in6*>(entry->ai_addr);
            ::inet_ntop(AF_INET6, &v6->sin6_addr, buffer, sizeof(buffer));
            address.family = "ipv6";
        } else {
            continue;
        }
        address.address = buffer;
        addresses.push_back(address);
    }

    if (addresses.empty()) {
        return Error(ErrorCode::RESOLVE_FAILED, "host resolved without usable addresses")
            .with("host", hostText);
    }
    return addresses;
}

std::string localAddress() {
    ensureInitialized();
    char hostname[256] = {};
    if (::gethostname(hostname, sizeof(hostname) - 1) != 0) {
        return "127.0.0.1";
    }
    auto resolved = resolve(hostname, 0);
    if (resolved.hasError()) {
        return "127.0.0.1";
    }
    for (const auto& address : resolved.value()) {
        if (address.family == "ipv4") {
            return address.address;
        }
    }
    return resolved.value().front().address;
}

std::string hostName() {
    ensureInitialized();
    char hostname[256] = {};
    if (::gethostname(hostname, sizeof(hostname) - 1) != 0) {
        return "unknown";
    }
    return hostname;
}

Result<uint16_t> findFreePort(std::string_view bindAddress) {
    ensureInitialized();
    const NativeSocket handle = static_cast<NativeSocket>(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (handle == static_cast<NativeSocket>(INVALID_SOCKET)) {
        return Error(ErrorCode::SOCKET_CREATE_FAILED, "cannot create a probe socket");
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = 0;
    const std::string addressText = bindAddress.empty() ? "127.0.0.1" : std::string(bindAddress);
    if (::inet_pton(AF_INET, addressText.c_str(), &address.sin_addr) != 1) {
        LUM_CLOSE_SOCKET(handle);
        return Error(ErrorCode::INVALID_ARGUMENT, "cannot parse bind address: " + addressText);
    }
    if (::bind(static_cast<decltype(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP))>(handle),
               reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        const Error error = lastSocketError();
        LUM_CLOSE_SOCKET(handle);
        return error;
    }
    socklen_type length = sizeof(address);
    if (::getsockname(static_cast<decltype(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP))>(handle),
                      reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        const Error error = lastSocketError();
        LUM_CLOSE_SOCKET(handle);
        return error;
    }
    LUM_CLOSE_SOCKET(handle);
    return static_cast<uint16_t>(ntohs(address.sin_port));
}

std::string toString(NativeSocket socket) {
    return "socket:" + std::to_string(static_cast<unsigned long long>(socket));
}

Error lastSocketError() {
    std::string text;
    const int code = WSAGetLastError();
    char* buffer = nullptr;
    const DWORD length = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(code), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<char*>(&buffer), 0, nullptr);
    if (length > 0 && buffer != nullptr) {
        text.assign(buffer, length);
        LocalFree(buffer);
    }
    text += " (code " + std::to_string(code) + ')';
    return Error(ErrorCode::SOCKET_CREATE_FAILED, text);
}

std::vector<std::string> splitList(std::string_view text) {
    std::vector<std::string> out;
    std::string current;
    for (const char c : text) {
        if (c == ',' || c == ';' || c == '\n' || std::isspace(static_cast<unsigned char>(c))) {
            if (!current.empty()) {
                out.push_back(current);
                current.clear();
            }
            continue;
        }
        current.push_back(c);
    }
    if (!current.empty()) {
        out.push_back(current);
    }
    return out;
}

} // namespace zephyr::net


namespace zephyr::net {

struct ResolveOperation {
    std::vector<ResolvedAddress> addresses;
};

Result<ResolveOperation*> resolveAsync(std::string_view host, uint16_t port) {
    auto resolved = resolve(host, port);
    if (resolved.hasError()) {
        return resolved.error();
    }
    auto* operation = new ResolveOperation();
    operation->addresses = resolved.value();
    return operation;
}

void resolveCancel(ResolveOperation* operation) { delete operation; }

Result<std::vector<ResolvedAddress>> resolvePoll(ResolveOperation* operation) {
    if (operation == nullptr) {
        return Error(ErrorCode::INVALID_ARGUMENT, "resolve operation is null");
    }
    std::vector<ResolvedAddress> addresses = operation->addresses;
    delete operation;
    return addresses;
}

bool resolveFinished(const ResolveOperation*) { return true; }

} // namespace zephyr::net

