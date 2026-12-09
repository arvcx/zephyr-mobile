#include "Bot/ProxyGeo.hpp"

#include <cctype>
#include <string>

#include "Network/HttpClient.hpp"
#include "Network/NetworkUtils.hpp"

namespace zephyr::bot {

namespace {

/// The lookup service. HTTPS and no key: `ipwho.is` and `ipapi.co` answer the
/// same question with more bytes, and a plain-HTTP endpoint would be readable
/// on the path. Verified live 2026-10-19: `{"ip":"8.8.8.8","country":"US"}`.
constexpr const char* kLookupUrl = "https://api.country.is/";

/// True when there is nothing to resolve: a dotted quad, or anything with a
/// colon in it (IPv6, which the service takes as-is).
bool isNumericAddress(const std::string& host) {
    if (host.find(':') != std::string::npos) {
        return true;
    }
    int dots = 0;
    for (const char c : host) {
        if (c == '.') {
            ++dots;
        } else if (c < '0' || c > '9') {
            return false;
        }
    }
    return dots == 3;
}

/// Reads the `country` field out of the JSON body. Hand written rather than
/// routed through the project's JSON reader because the reply is two fields and
/// a full parse would also have to survive an HTML error page. A `"country":null`
/// -- which is what a reserved or private address gets -- returns empty.
std::string parseCountry(const std::string& body) {
    const std::string key = "\"country\":";
    const size_t at = body.find(key);
    if (at == std::string::npos) {
        return {};
    }
    size_t i = at + key.size();
    while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) {
        ++i;
    }
    if (i >= body.size() || body[i] != '"') {
        return {};
    }
    const size_t start = ++i;
    while (i < body.size() && body[i] != '"') {
        ++i;
    }
    if (i >= body.size() || i == start) {
        return {};
    }
    std::string code = body.substr(start, i - start);
    if (code.size() != 2) {
        return {};
    }
    for (char& c : code) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return code;
}

} // namespace

core::Result<std::string> lookupCountry(const std::string& host) {
    if (host.empty()) {
        return core::Error(core::ErrorCode::INVALID_ARGUMENT,
                           "a country lookup needs a proxy host");
    }

    std::string address = host;
    if (!isNumericAddress(host)) {
        const core::Result<std::vector<net::ResolvedAddress>> resolved = net::resolve(host, 0);
        if (resolved.hasError()) {
            return resolved.error();
        }
        if (resolved.value().empty()) {
            return core::Error(core::ErrorCode::HTTP_PARSE_ERROR,
                               "resolving the proxy host returned no address");
        }
        address = resolved.value().front().address;
    }

    net::HttpClient client;
    net::HttpRequest request;
    request.method = net::HttpRequest::Method::Get;
    request.url = std::string(kLookupUrl) + address;
    request.timeoutMs = 8000;
    const core::Result<net::HttpResponse> response = client.perform(request);
    if (response.hasError()) {
        return response.error();
    }
    if (!response.value().ok()) {
        return core::Error(core::ErrorCode::HTTP_STATUS_ERROR,
                           "the country lookup answered " +
                               std::to_string(response.value().statusCode));
    }
    const std::string code = parseCountry(response.value().body);
    if (code.empty()) {
        return core::Error(core::ErrorCode::HTTP_PARSE_ERROR,
                           "the country lookup returned no country for " + address);
    }
    return code;
}

} // namespace zephyr::bot
