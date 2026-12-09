#pragma once

// Minimal HTTP/1.1 client for API calls (login, license activation, updates)
// and for the Lua `http` API.
//
// The client is intentionally synchronous with hard timeouts: it is only ever
// called from a network thread or the task pool, never from the UI thread.

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <string>
#include <vector>

#include "Core/Error.hpp"
#include "Network/CookieJar.hpp"
#include "Network/Socket.hpp"
#include "Network/Socks5.hpp"

namespace zephyr::net {

struct ParsedUrl;

struct HttpRequest {
    enum class Method : uint8_t { Get, Post, Put, Delete, Head };

    Method method = Method::Get;
    std::string url;
    std::map<std::string, std::string> headers;
    std::string body;
    std::string contentType = "application/x-www-form-urlencoded";
    uint32_t timeoutMs = 15000;
    bool followRedirects = true;
    uint32_t maxRedirects = 4;
    std::string userAgent = "Zephyr/0.1.0";
    std::vector<std::pair<std::string, std::string>> formFields;
};

struct HttpResponse {
    int statusCode = 0;
    std::string statusText;
    /// Last value wins for a repeated header name.
    std::map<std::string, std::string> headers;
    std::string body;
    std::string effectiveUrl;
    bool compressed = false;
    std::chrono::milliseconds elapsed{0};

    /// Every `Set-Cookie` in the order received. The map above cannot hold this:
    /// it keeps one value per name and a response routinely sets more than one
    /// cookie, so folding them together would silently drop whichever came
    /// second, which is how a login ends up with a CSRF cookie missing.
    std::vector<std::string> setCookies;

    [[nodiscard]] bool ok() const { return statusCode >= 200 && statusCode < 300; }
    [[nodiscard]] std::string header(std::string_view name) const;
};

class HttpClient {
public:
    /// Adds a bearer/API token to every request.
    void setDefaultHeader(std::string name, std::string value);
    /// Disables certificate verification (development only).
    void setInsecure(bool insecure) { insecure_ = insecure; }

    /// Routes every request through a SOCKS5 proxy.
    ///
    /// This exists because of a real leak, not a hypothetical one: GTBot-JS does
    /// its ENet traffic through SOCKS5 but leaves the four web login steps on the
    /// global `fetch`, so the account's real IP reaches Ubisoft's web servers
    /// while the game traffic appears to come from elsewhere (PRD2 5.3). Routing
    /// the HTTP side too is what makes "one bot, one proxy" true.
    ///
    /// There is deliberately no fallback to a direct connection when the proxy
    /// is unreachable. A silent fallback is an IP leak with a success message
    /// attached, so a failure is a failure (F-24, fail-closed).
    void setProxy(Socks5Options options) { proxy_ = std::move(options); }
    void clearProxy() { proxy_.reset(); }
    void setIgnoreHostsFile(bool enabled) { ignoreHostsFile_ = enabled; }
    [[nodiscard]] bool hasProxy() const noexcept { return proxy_.has_value(); }
    [[nodiscard]] const Socks5Options& proxy() const noexcept { return *proxy_; }

    Result<HttpResponse> perform(const HttpRequest& request);

    /// Convenience helpers.
    Result<HttpResponse> get(std::string url, uint32_t timeoutMs = 15000);
    Result<HttpResponse> postForm(std::string url, const std::vector<std::pair<std::string, std::string>>& fields,
                                  uint32_t timeoutMs = 15000);
    Result<HttpResponse> postJson(std::string url, std::string json, uint32_t timeoutMs = 15000);

private:
    /// Opens the transport for one request: direct TCP, TCP through SOCKS5, or
    /// TLS layered on either.
    Result<std::unique_ptr<Socket>> openTransport(const ParsedUrl& target,
                                                  const SocketOptions& options) const;

public:
    /// The jar used for this client's requests. Exposed so a caller that walks
    /// a flow across several clients can carry the session forward; see the
    /// login flow in Bot/GrowtopiaAuthenticator.
    [[nodiscard]] CookieJar& cookies() noexcept { return cookieJar_; }
    [[nodiscard]] const CookieJar& cookies() const noexcept { return cookieJar_; }

    /// Adopts an existing jar, e.g. to continue a session on a redirect hop.
    void adoptCookies(CookieJar jar) { cookieJar_ = std::move(jar); }

private:
    std::map<std::string, std::string> defaultHeaders_;
    bool insecure_ = false;
    bool ignoreHostsFile_ = false;
    std::optional<Socks5Options> proxy_;
    CookieJar cookieJar_;
};

/// Splits a URL into its parts. Kept public so the proxy can route absolute
/// form requests without duplicating parsing logic.
struct ParsedUrl {
    std::string scheme;
    std::string host;
    uint16_t port = 0;
    std::string path = "/";
    std::string query;
    bool secure = false;

    [[nodiscard]] std::string requestTarget() const {
        return query.empty() ? path : path + '?' + query;
    }
    [[nodiscard]] std::string hostHeader() const;
};

Result<ParsedUrl> parseUrl(std::string_view url, uint16_t defaultPort = 0);

/// Percent encode / decode helpers shared with the proxy.
std::string percentEncode(std::string_view text);
std::string percentDecode(std::string_view text);
std::string urlDecode(std::string_view text);

} // namespace zephyr::net
