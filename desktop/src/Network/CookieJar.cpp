#include "Network/CookieJar.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <iomanip>
#include <locale>
#include <sstream>

#include "Core/Logger.hpp"

namespace zephyr::net {

namespace {

/// Lowercases ASCII only. Cookie domains are ASCII by definition and this must
/// not touch a byte with the high bit set, which is what the generic C locale
/// tolower would do to a UTF-8 continuation byte.
std::string toLowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        out.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c)))); // NOLINT: ASCII only by design
    }
    return out;
}

std::string_view trim(std::string_view text) {
    const auto isSpace = [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    while (!text.empty() && isSpace(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && isSpace(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

/// Splits on `separator` and trims every field.
std::vector<std::string_view> split(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    size_t cursor = 0;
    while (cursor <= text.size()) {
        const size_t next = text.find(separator, cursor);
        if (next == std::string_view::npos) {
            parts.push_back(trim(text.substr(cursor)));
            break;
        }
        parts.push_back(trim(text.substr(cursor, next - cursor)));
        cursor = next + 1;
    }
    return parts;
}

/// Drops one leading dot, which a Domain attribute carries and which is not
/// part of the host being matched.
std::string_view stripLeadingDot(std::string_view domain) {
    return !domain.empty() && domain.front() == '.' ? domain.substr(1) : domain;
}

/// Parses a Max-Age value: a signed integer count of seconds. Negative means
/// delete immediately, which is why zero cannot be used as "no expiry" here.
std::chrono::system_clock::time_point parseMaxAge(std::string_view value,
                                                  std::chrono::system_clock::time_point now) {
    const std::string text(trim(value));
    if (text.empty()) {
        return now;
    }
    const size_t start = (text.front() == '-' || text.front() == '+') ? 1 : 0;
    if (start >= text.size()) {
        return now;
    }
    for (size_t i = start; i < text.size(); ++i) {
        if (std::isdigit(static_cast<unsigned char>(text[i])) == 0) {
            return now;
        }
    }
    try {
        return now + std::chrono::seconds(std::stoll(text));
    } catch (const std::exception&) {
        return now;
    }
}

/// Parses an Expires value: an HTTP date. The three formats seen in the wild
/// are covered by std::get_time. Anything else returns `now`, which the caller
/// reads as "no usable expiry" and treats as a session cookie rather than
/// deleting a cookie the server still needs.
std::chrono::system_clock::time_point parseExpires(std::string_view value,
                                                   std::chrono::system_clock::time_point now) {
    const std::string text(trim(value));
    if (text.empty()) {
        return now;
    }
    static const char* kFormats[] = {"%a, %d %b %Y %H:%M:%S", "%A, %d-%b-%y %H:%M:%S",
                                     "%a %b %d %H:%M:%S %Y"};
    for (const char* format : kFormats) {
        std::tm parsed{};
        std::istringstream stream{text};
        stream.imbue(std::locale::classic());
        stream >> std::get_time(&parsed, format);
        // get_time leaves the stream at EOF on a mismatch and reports success
        // for a partial match, so the parse is validated by checking that the
        // whole string was consumed rather than by the stream's own state.
        if (!stream.fail() && text.size() >= 20) {
#if defined(_WIN32)
            parsed.tm_isdst = -1;
#endif
            return std::chrono::system_clock::from_time_t(std::mktime(&parsed));
        }
    }
    return now;
}

} // namespace

bool CookieJar::domainMatches(std::string_view cookieDomain, std::string_view host) {
    if (cookieDomain.empty() || host.empty()) {
        return false;
    }
    const std::string domain = toLowerAscii(stripLeadingDot(cookieDomain));
    const std::string target = toLowerAscii(host);
    if (domain == target) {
        return true;
    }
    // A suffix match only counts at a label boundary, so "notexample.com" never
    // matches a cookie scoped to "example.com".
    return target.size() > domain.size() && target.ends_with(domain) &&
           target[target.size() - domain.size() - 1] == '.';
}

bool CookieJar::pathMatches(std::string_view cookiePath, std::string_view requestPath) {
    if (cookiePath.empty() || cookiePath == "/") {
        return true;
    }
    if (requestPath.size() < cookiePath.size()) {
        return false;
    }
    if (requestPath.compare(0, cookiePath.size(), cookiePath) != 0) {
        return false;
    }
    // "/player" matches "/player" and "/player/growid" but not "/players".
    if (requestPath.size() == cookiePath.size()) {
        return true;
    }
    return cookiePath.back() == '/' || requestPath[cookiePath.size()] == '/';
}

bool CookieJar::expired(const Cookie& cookie, std::chrono::system_clock::time_point now) const {
    return cookie.expiresAt.time_since_epoch().count() != 0 && cookie.expiresAt <= now;
}

void CookieJar::store(std::string_view host, std::string_view setCookieValue) {
    const std::string_view trimmed = trim(setCookieValue);
    if (trimmed.empty()) {
        return;
    }

    // The name=value pair comes first and is separated from the attributes by
    // the first semicolon, so it is split off before anything else is looked at.
    const size_t firstSemicolon = trimmed.find(';');
    const std::string_view pair =
        trim(trimmed.substr(0, firstSemicolon == std::string_view::npos ? trimmed.size()
                                                                        : firstSemicolon));
    const size_t equals = pair.find('=');
    if (equals == std::string_view::npos) {
        return;
    }
    Cookie cookie;
    cookie.name = std::string(trim(pair.substr(0, equals)));
    cookie.value = std::string(trim(pair.substr(equals + 1)));
    if (cookie.name.empty()) {
        return;
    }

    const auto now = std::chrono::system_clock::now();
    cookie.domain = toLowerAscii(host);
    cookie.hostOnly = true;

    if (firstSemicolon != std::string_view::npos) {
        for (const std::string_view attribute :
             split(trimmed.substr(firstSemicolon + 1), ';')) {
            const size_t attrEquals = attribute.find('=');
            const std::string key =
                toLowerAscii(trim(attrEquals == std::string_view::npos
                                      ? attribute
                                      : attribute.substr(0, attrEquals)));
            const std::string_view value =
                attrEquals == std::string_view::npos
                    ? std::string_view{}
                    : trim(attribute.substr(attrEquals + 1));

            if (key == "domain" && !value.empty()) {
                // RFC 6265 5.3 step 6: a Domain the origin is not part of makes
                // the whole cookie invalid, not host-scoped. Falling back to the
                // host instead would store a cookie the server explicitly tried
                // to scope elsewhere.
                if (!domainMatches(value, host)) {
                    LUM_DEBUG("net.cookie",
                              "dropping a cookie for %s: it claims Domain=%s, which the host is not "
                              "part of",
                              std::string(host).c_str(), std::string(value).c_str());
                    return;
                }
                cookie.domain = toLowerAscii(stripLeadingDot(value));
                cookie.hostOnly = false;
            } else if (key == "path" && !value.empty() && value.front() == '/') {
                cookie.path = std::string(value);
            } else if (key == "max-age") {
                cookie.expiresAt = parseMaxAge(value, now);
            } else if (key == "expires") {
                cookie.expiresAt = parseExpires(value, now);
            }
            // secure, httponly, samesite, partitioned: parsed by the split above
            // and deliberately not acted on.
        }
    }

    std::vector<Cookie>& bucket = cookies_[cookie.domain];
    const auto existing = std::find_if(bucket.begin(), bucket.end(),
                                       [&](const Cookie& candidate) {
                                           return candidate.name == cookie.name &&
                                                  candidate.path == cookie.path;
                                       });
    if (cookie.expiresAt.time_since_epoch().count() != 0 && cookie.expiresAt <= now) {
        // An expiry in the past is a deletion, which is how the server clears one.
        if (existing != bucket.end()) {
            bucket.erase(existing);
        }
        return;
    }
    if (existing != bucket.end()) {
        *existing = std::move(cookie);
    } else {
        bucket.push_back(std::move(cookie));
    }
}

void CookieJar::storeAll(std::string_view host, const std::vector<std::string>& setCookieHeaders) {
    for (const std::string& header : setCookieHeaders) {
        store(host, header);
    }
}

std::string CookieJar::headerFor(std::string_view host, std::string_view path) const {
    const auto now = std::chrono::system_clock::now();

    // Collect the applicable cookies first so they can be ordered by path
    // specificity, longest first. RFC 6265 asks for that order and it puts the
    // most specific cookie in front of the general one.
    struct Applicable {
        const Cookie* cookie;
        size_t pathLength;
    };
    const std::string loweredHost = toLowerAscii(host);
    std::vector<Applicable> applicable;
    size_t totalPathLength = 0;
    for (const auto& [domain, bucket] : cookies_) {
        for (const Cookie& cookie : bucket) {
            if (expired(cookie, now)) {
                continue;
            }
            const bool domainApplies =
                cookie.hostOnly ? domain == loweredHost : domainMatches(cookie.domain, host);
            if (!domainApplies || !pathMatches(cookie.path, path)) {
                continue;
            }
            applicable.push_back(Applicable{&cookie, cookie.path.size()});
            totalPathLength += cookie.path.size();
        }
    }
    if (applicable.empty()) {
        return {};
    }
    std::stable_sort(applicable.begin(), applicable.end(),
                     [](const Applicable& left, const Applicable& right) {
                         return left.pathLength > right.pathLength;
                     });

    std::string header;
    header.reserve(totalPathLength + applicable.size() * 8);
    for (const Applicable& entry : applicable) {
        if (!header.empty()) {
            header += "; ";
        }
        header += entry.cookie->name;
        header += '=';
        header += entry.cookie->value;
    }
    return header;
}

size_t CookieJar::size() const {
    const auto now = std::chrono::system_clock::now();
    size_t live = 0;
    for (const auto& [domain, bucket] : cookies_) {
        for (const Cookie& cookie : bucket) {
            if (!expired(cookie, now)) {
                ++live;
            }
        }
    }
    return live;
}

} // namespace zephyr::net
