#pragma once

// Per-host cookie storage for the HTTP client.
//
// Why this exists: the Growtopia login endpoint refuses a request that has no
// session cookie with HTTP 419, even when the CSRF token in the body is
// correct. The cookie is set on the page fetch in step 3 and has to come back on
// the form post in the same step. GTBot-JS carries a `CookieJar` for the same
// reason (src/net/login.js `class CookieJar`), and it is the difference between
// a login that works and one that does not.
//
// Scope: enough of RFC 6265 to be correct for a login handshake, not a general
// purpose jar. Domain suffix matching, path prefix matching, Max-Age/Expires
// expiry and deletion are honoured. Secure-only, HttpOnly, SameSite and
// Priority attributes are parsed and ignored: none of them change which cookies
// a non-browser client should send, and getting them wrong would silently drop
// a cookie the server needs.
//
// Lifetime is one HttpClient instance. That matches the login flow, where the
// cookie exists only for the length of one handshake. Nothing is written to
// disk: a session cookie is not worth persisting and a persistent one for a
// bot is a credential at rest.

#include <chrono>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace zephyr::net {

class CookieJar {
public:
    /// Records one `Set-Cookie` header value, as received from `host`.
    /// Malformed input is ignored rather than rejected: one bad cookie must not
    /// fail a login that the rest of the jar would have carried.
    void store(std::string_view host, std::string_view setCookieValue);

    /// Records every `Set-Cookie` header on a response. Empty names are skipped.
    void storeAll(std::string_view host, const std::vector<std::string>& setCookieHeaders);

    /// The `Cookie` header value to send to `host` for a request to `path`, or
    /// an empty string when the jar has nothing applicable. Expired entries are
    /// skipped here rather than in a sweep, so an idle jar cannot grow.
    [[nodiscard]] std::string headerFor(std::string_view host, std::string_view path) const;

    /// Number of live cookies. For tests and the settings UI.
    [[nodiscard]] size_t size() const;

    void clear() noexcept { cookies_.clear(); }

private:
    struct Cookie {
        std::string name;
        std::string value;
        std::string domain;
        std::string path = "/";
        /// Zero means a session cookie, which never expires on its own.
        std::chrono::system_clock::time_point expiresAt{};
        bool hostOnly = true;
    };

    /// Sorted so a longer, more specific domain is tried before a broader one.
    using DomainCookies = std::map<std::string, std::vector<Cookie>>;

    [[nodiscard]] static bool domainMatches(std::string_view cookieDomain, std::string_view host);
    [[nodiscard]] static bool pathMatches(std::string_view cookiePath, std::string_view requestPath);
    [[nodiscard]] bool expired(const Cookie& cookie, std::chrono::system_clock::time_point now) const;

    /// Keyed by the lowercased effective domain, so a lookup for a host is a
    /// suffix match over the keys rather than a scan of every cookie.
    DomainCookies cookies_;
};

} // namespace zephyr::net
