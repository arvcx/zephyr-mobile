#include "Network/HttpClient.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <thread>

#include <zlib.h>

#include "Network/TlsSocket.hpp"
#include "Network/TcpSocket.hpp"
#include "Protocol/Crypto.hpp"

namespace zephyr::net {

namespace {

constexpr size_t kReadChunk = 16384;

const char* methodName(HttpRequest::Method method) {
    switch (method) {
    case HttpRequest::Method::Get: return "GET";
    case HttpRequest::Method::Post: return "POST";
    case HttpRequest::Method::Put: return "PUT";
    case HttpRequest::Method::Delete: return "DELETE";
    case HttpRequest::Method::Head: return "HEAD";
    }
    return "GET";
}

std::string lower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

// Finds a header in the raw header block (everything before the blank line) and
// returns its value. Names go through `lower`, the same helper the response
// parser uses, so the two cannot disagree about what `content-length` means.
bool findHeader(std::string_view headerText, std::string_view name, std::string& out) {
    const std::string wanted = lower(name);
    size_t cursor = 0;
    while (cursor <= headerText.size()) {
        const size_t lineEnd = headerText.find("\r\n", cursor);
        const std::string_view line = headerText.substr(
            cursor, lineEnd == std::string_view::npos ? std::string_view::npos : lineEnd - cursor);
        const size_t colon = line.find(':');
        if (colon != std::string_view::npos && lower(line.substr(0, colon)) == wanted) {
            std::string_view value = line.substr(colon + 1);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())) != 0) {
                value.remove_prefix(1);
            }
            out.assign(value);
            return true;
        }
        if (lineEnd == std::string_view::npos) {
            return false;
        }
        cursor = lineEnd + 2;
    }
    return false;
}

// Walks the chunk-size lines of a chunked body and reports whether the
// terminating zero-length chunk has arrived. The size line is parsed exactly the
// way the decoder further down parses it (strtoul base 16), so a `;ext` suffix
// stops the number in the same place in both.
bool chunkedBodyComplete(std::string_view body) {
    size_t cursor = 0;
    while (true) {
        const size_t lineEnd = body.find("\r\n", cursor);
        if (lineEnd == std::string_view::npos) {
            return false;
        }
        const std::string sizeText(body.substr(cursor, lineEnd - cursor));
        const size_t chunkSize = static_cast<size_t>(std::strtoul(sizeText.c_str(), nullptr, 16));
        cursor = lineEnd + 2;
        if (chunkSize == 0) {
            return true;
        }
        if (cursor + chunkSize + 2 > body.size()) {
            return false;
        }
        cursor += chunkSize + 2;
    }
}

// Whether the bytes after the header separator already form a complete body.
// `perform` holds the method, so HEAD is decided from it rather than guessed; a
// HEAD response carries no body and waiting for one spends the whole deadline.
bool bodyComplete(std::string_view raw, size_t headerEnd, HttpRequest::Method method) {
    const std::string_view headerText = raw.substr(0, headerEnd);
    const std::string_view body = raw.substr(headerEnd + 4);

    // 1xx, 204 and 304 are defined to carry no body, so the headers are the
    // whole response.
    int status = 0;
    {
        const size_t lineEnd = headerText.find("\r\n");
        const std::string_view statusLine =
            lineEnd == std::string_view::npos ? headerText : headerText.substr(0, lineEnd);
        const size_t firstSpace = statusLine.find(' ');
        if (firstSpace != std::string_view::npos && firstSpace + 4 <= statusLine.size()) {
            const std::string_view digits = statusLine.substr(firstSpace + 1, 3);
            bool numeric = true;
            for (const char c : digits) {
                numeric = numeric && std::isdigit(static_cast<unsigned char>(c)) != 0;
            }
            if (numeric) {
                status = (digits[0] - '0') * 100 + (digits[1] - '0') * 10 + (digits[2] - '0');
            }
        }
    }
    if (method == HttpRequest::Method::Head || (status >= 100 && status < 200) || status == 204 ||
        status == 304) {
        return true;
    }

    std::string value;
    // Chunked is checked first because a response with both headers is chunked by
    // definition (RFC 7230 §3.3.3), which is also the order the decoder below
    // uses; asking them in opposite orders would frame one thing and decode
    // another.
    if (findHeader(headerText, "Transfer-Encoding", value) &&
        lower(value).find("chunked") != std::string::npos) {
        return chunkedBodyComplete(body);
    }
    if (findHeader(headerText, "Content-Length", value)) {
        return body.size() >= static_cast<size_t>(std::strtoull(value.c_str(), nullptr, 10));
    }
    // Neither length nor chunking, i.e. HTTP/1.0 read-until-close. There is no
    // announced end, so only the socket going away ends it. The caller checks
    // `connected()` for that; a zero read is not a close.
    return false;
}

Result<std::vector<uint8_t>> gunzip(std::span<const uint8_t> data, size_t limit) {
    std::vector<uint8_t> output(std::min<size_t>(limit, 1u << 20));
    z_stream stream{};
    if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
        return Error(ErrorCode::HTTP_PARSE_ERROR, "cannot initialise gzip decoder");
    }
    stream.next_in = const_cast<Bytef*>(data.data());
    stream.avail_in = static_cast<uInt>(data.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<uInt>(output.size());

    int status = Z_OK;
    while (status != Z_STREAM_END) {
        status = inflate(&stream, Z_NO_FLUSH);
        if (status == Z_BUF_ERROR || status == Z_OK) {
            if (stream.avail_in == 0 || stream.avail_out == 0) {
                if (output.size() >= limit) {
                    break;
                }
                const size_t produced = output.size() - stream.avail_out;
                const size_t grown = std::min<size_t>(limit, output.size() * 2);
                output.resize(grown);
                // Offsets taken from `produced`, captured before the resize. The
                // old arithmetic used the post-resize size, so on a full buffer
                // (`avail_out == 0`) it aimed next_out one past the end and left
                // avail_out unchanged: zlib wrote nothing, the loop doubled to the
                // limit and a >1 MB body came back as a full-length buffer of
                // zeros reported as success. With input exhausted it handed back a
                // body with a hole in the middle and the tail written at the end.
                stream.next_out = output.data() + produced;
                stream.avail_out = static_cast<uInt>(grown - produced);
                continue;
            }
            if (stream.avail_in == 0) {
                break;
            }
            continue;
        }
        if (status != Z_STREAM_END) {
            inflateEnd(&stream);
            return Error(ErrorCode::HTTP_PARSE_ERROR, "gzip body is corrupt");
        }
    }
    const size_t produced = output.size() - stream.avail_out;
    inflateEnd(&stream);
    output.resize(produced);
    return output;
}

} // namespace

std::string HttpResponse::header(std::string_view name) const {
    const std::string wanted = lower(name);
    for (const auto& [key, value] : headers) {
        if (lower(key) == wanted) {
            return value;
        }
    }
    return {};
}

std::string ParsedUrl::hostHeader() const {
    const bool defaultPort = (secure && port == 443) || (!secure && port == 80);
    if (defaultPort) {
        return host;
    }
    return host + ':' + std::to_string(port);
}

Result<ParsedUrl> parseUrl(std::string_view url, uint16_t defaultPort) {
    ParsedUrl parsed;
    std::string_view rest = url;
    if (rest.rfind("https://", 0) == 0) {
        parsed.scheme = "https";
        parsed.secure = true;
        parsed.port = 443;
        rest.remove_prefix(8);
    } else if (rest.rfind("http://", 0) == 0) {
        parsed.scheme = "http";
        parsed.secure = false;
        parsed.port = 80;
        rest.remove_prefix(7);
    } else if (rest.rfind("wss://", 0) == 0) {
        parsed.scheme = "wss";
        parsed.secure = true;
        parsed.port = 443;
        rest.remove_prefix(6);
    } else if (rest.rfind("ws://", 0) == 0) {
        parsed.scheme = "ws";
        parsed.secure = false;
        parsed.port = 80;
        rest.remove_prefix(5);
    } else {
        return Error(ErrorCode::INVALID_ARGUMENT, "unsupported URL scheme: " + std::string(url));
    }
    if (defaultPort != 0) {
        parsed.port = defaultPort;
    }

    const size_t slash = rest.find('/');
    std::string_view authority = slash == std::string_view::npos ? rest : rest.substr(0, slash);
    if (slash != std::string_view::npos) {
        rest.remove_prefix(slash);
    } else {
        rest = "/";
    }

    const size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos && authority.find(']') == std::string_view::npos) {
        parsed.host = std::string(authority.substr(0, colon));
        parsed.port = static_cast<uint16_t>(std::stoi(std::string(authority.substr(colon + 1))));
    } else {
        parsed.host = std::string(authority);
    }
    if (parsed.host.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "URL has no host: " + std::string(url));
    }

    const size_t question = rest.find('?');
    if (question == std::string_view::npos) {
        parsed.path = std::string(rest);
    } else {
        parsed.path = std::string(rest.substr(0, question));
        parsed.query = std::string(rest.substr(question + 1));
    }
    if (parsed.path.empty()) {
        parsed.path = "/";
    }
    return parsed;
}

std::string percentEncode(std::string_view text) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (std::isalnum(byte) != 0 || byte == '-' || byte == '_' || byte == '.' || byte == '~') {
            out.push_back(c);
        } else {
            out.push_back('%');
            out.push_back(kHex[byte >> 4]);
            out.push_back(kHex[byte & 0x0F]);
        }
    }
    return out;
}

std::string percentDecode(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() &&
            std::isxdigit(static_cast<unsigned char>(text[i + 1])) != 0 &&
            std::isxdigit(static_cast<unsigned char>(text[i + 2])) != 0) {
            const std::string hex(text.substr(i + 1, 2));
            out.push_back(static_cast<char>(std::stoi(hex, nullptr, 16)));
            i += 2;
        } else if (text[i] == '+') {
            out.push_back(' ');
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

std::string urlDecode(std::string_view text) { return percentDecode(text); }

void HttpClient::setDefaultHeader(std::string name, std::string value) {
    defaultHeaders_[name] = std::move(value);
}

Result<std::unique_ptr<Socket>> HttpClient::openTransport(const ParsedUrl& target,
                                                          const SocketOptions& options) const {
    TlsOptions tlsOptions;
    tlsOptions.verifyPeer = !insecure_;
    tlsOptions.verifyHost = !insecure_;
    tlsOptions.serverName = target.host;

    if (!proxy_.has_value()) {
        if (target.secure) {
            auto tls = std::make_unique<TlsSocket>();
            tls->setOptions(tlsOptions);
            Status status = tls->connect(Endpoint{target.host, target.port}, options);
            if (!status.isOk()) {
                return status.error();
            }
            return std::unique_ptr<Socket>(std::move(tls));
        }
        auto tcp = std::make_unique<TcpSocket>();
        Status status = tcp->connectBlocking(Endpoint{target.host, target.port}, options);
        if (!status.isOk()) {
            return status.error();
        }
        return std::unique_ptr<Socket>(std::move(tcp));
    }

    // Through the proxy: the SOCKS5 CONNECT already carries the destination, so
    // the tunnel is a plain TCP stream and TLS is layered on top of it. A
    // failure here is returned rather than retried directly, because falling
    // back would put the request on the real IP while reporting success.
    //
    // The tunnel is built on TcpSocket rather than through connectViaSocks5
    // because the HTTPS case has to hand the socket to TlsSocket::adopt, which
    // takes the concrete type.
    Socks5Options handshake = *proxy_;
    handshake.timeoutMs = options.connectTimeoutMs;
    auto tcp = std::make_unique<TcpSocket>();
    Status connected = tcp->connectBlocking(Endpoint{proxy_->host, proxy_->port}, options);
    if (!connected.isOk()) {
        return connected.error();
    }
    Status tunneled = socks5Handshake(*tcp, Endpoint{target.host, target.port}, handshake);
    if (!tunneled.isOk()) {
        return tunneled.error();
    }
    if (!target.secure) {
        return std::unique_ptr<Socket>(std::move(tcp));
    }
    auto tls = std::make_unique<TlsSocket>();
    Status adopted = tls->adopt(std::move(tcp), tlsOptions);
    if (!adopted.isOk()) {
        return adopted.error();
    }
    return std::unique_ptr<Socket>(std::move(tls));
}

Result<HttpResponse> HttpClient::perform(const HttpRequest& request) {
    const auto started = std::chrono::steady_clock::now();
    // A local copy, because following a 301/302 rewrites the method and drops the
    // body. A const reference cannot be edited and the alternative, mutating the
    // caller's request, would leave their object changed by a call they made once.
    HttpRequest attempt = request;
    std::string url = attempt.url;
    uint32_t redirects = 0;

    while (true) {
        Result<ParsedUrl> parsedUrl = parseUrl(url);
        if (parsedUrl.hasError()) {
            return parsedUrl.error();
        }
        const ParsedUrl& target = parsedUrl.value();

        SocketOptions socketOptions;
        socketOptions.connectTimeoutMs = attempt.timeoutMs;
        socketOptions.readTimeoutMs = attempt.timeoutMs;
        socketOptions.ignoreHostsFile = ignoreHostsFile_ && !proxy_.has_value();
        Result<std::unique_ptr<Socket>> opened = openTransport(target, socketOptions);
        if (opened.hasError()) {
            return opened.error();
        }
        std::unique_ptr<Socket> socket = std::move(opened.value());

        std::string payload = attempt.body;
        if (attempt.method == HttpRequest::Method::Post && payload.empty() &&
            !attempt.formFields.empty()) {
            for (const auto& [key, value] : attempt.formFields) {
                if (!payload.empty()) {
                    payload += '&';
                }
                payload += percentEncode(key);
                payload += '=';
                payload += percentEncode(value);
            }
        }

        std::ostringstream header;
        header << methodName(attempt.method) << ' ' << target.requestTarget() << " HTTP/1.1\r\n";
        header << "Host: " << target.hostHeader() << "\r\n";
        header << "User-Agent: " << attempt.userAgent << "\r\n";
        header << "Accept: */*\r\n";
        header << "Accept-Encoding: gzip\r\n";
        header << "Connection: close\r\n";
        // Cookies are sent before the request's own headers so an explicit
        // `Cookie` in the request still wins.
        if (!attempt.headers.contains("Cookie")) {
            const std::string cookies = cookieJar_.headerFor(target.host, target.path);
            if (!cookies.empty()) {
                header << "Cookie: " << cookies << "\r\n";
            }
        }
        for (const auto& [name, value] : defaultHeaders_) {
            header << name << ": " << value << "\r\n";
        }
        for (const auto& [name, value] : attempt.headers) {
            header << name << ": " << value << "\r\n";
        }
        if (!payload.empty()) {
            header << "Content-Type: " << attempt.contentType << "\r\n";
            header << "Content-Length: " << payload.size() << "\r\n";
        }
        header << "\r\n";

        std::string wire = header.str() + payload;
        const auto* bytes = reinterpret_cast<const uint8_t*>(wire.data());
        size_t written = 0;
        const auto writeDeadline = std::chrono::steady_clock::now() +
                                   std::chrono::milliseconds(attempt.timeoutMs);
        while (written < wire.size()) {
            if (std::chrono::steady_clock::now() >= writeDeadline) {
                return Error(ErrorCode::SOCKET_TIMEOUT, "HTTP request write timed out");
            }
            Result<size_t> sent = socket->send(std::span<const uint8_t>(bytes + written,
                                                                      wire.size() - written));
            if (sent.hasError()) {
                return sent.error();
            }
            if (sent.value() == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            written += sent.value();
        }

        std::string raw;
        std::array<uint8_t, kReadChunk> chunk{};
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(attempt.timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            Result<size_t> read = socket->receive(chunk);
            if (read.hasError()) {
                return read.error();
            }
            if (read.value() > 0) {
                raw.append(reinterpret_cast<const char*>(chunk.data()), read.value());
            }
            // `receive` is non-blocking, so 0 means "nothing on this pass", not
            // "the body is over". The previous loop broke on the first zero read
            // after the headers, which made any gap between TLS records look like
            // the end of the body: the atlas download stopped after 15,892 of
            // 277,123 bytes and reported success, because the gap after the
            // header record read as a clean close.
            //
            // So the end of the body is taken from what the headers announce and
            // nothing else. Before the terminator arrives there is nothing to
            // compare against, which is why a zero read keeps looping rather than
            // breaking; the deadline stays the overall bound for a stalled server.
            const size_t headerEnd = raw.find("\r\n\r\n");
            if (headerEnd != std::string::npos && bodyComplete(raw, headerEnd, attempt.method)) {
                break;
            }
            // A socket that has gone away ends a read-until-close response, and is
            // also how a truncated peer is noticed.
            if (!socket->connected()) {
                break;
            }
            // Open, with no new bytes: not an error, just not yet.
            if (read.value() == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }

        HttpResponse response;
        response.effectiveUrl = url;
        const size_t headerEnd = raw.find("\r\n\r\n");
        if (headerEnd == std::string::npos) {
            if (raw.empty()) {
                return Error(socket->connected() ? ErrorCode::SOCKET_TIMEOUT : ErrorCode::SOCKET_CLOSED,
                             socket->connected() ? "the server sent no HTTP response before the timeout"
                                                 : "the server closed before sending HTTP headers")
                    .with("url", url);
            }
            return Error(ErrorCode::HTTP_PARSE_ERROR, "response has no header terminator")
                .with("url", url);
        }

        const std::string headerText = raw.substr(0, headerEnd);
        std::string bodyText = raw.substr(headerEnd + 4);

        std::istringstream headerStream(headerText);
        std::string statusLine;
        std::getline(headerStream, statusLine);
        {
            std::istringstream statusStream(statusLine);
            std::string version;
            statusStream >> version >> response.statusCode;
            std::getline(statusStream, response.statusText);
            while (!response.statusText.empty() && std::isspace(static_cast<unsigned char>(response.statusText[0]))) {
                response.statusText.erase(response.statusText.begin());
            }
        }
        std::string line;
        while (std::getline(headerStream, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            const size_t colon = line.find(':');
            if (colon == std::string::npos) {
                continue;
            }
            const std::string name = line.substr(0, colon);
            std::string value = line.substr(colon + 1);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value[0]))) {
                value.erase(value.begin());
            }
            response.headers[name] = value;
            if (lower(name) == "set-cookie") {
                response.setCookies.push_back(value);
            }
        }
        // Stored before any redirect is followed, so the next hop in the same
        // `perform` call carries what this one set. The Growtopia login refuses
        // a request without the session cookie, which is exactly this case.
        if (!response.setCookies.empty()) {
            cookieJar_.storeAll(target.host, response.setCookies);
        }

        const std::string encoding = lower(response.header("Transfer-Encoding"));
        if (encoding.find("chunked") != std::string::npos) {
            std::string decoded;
            size_t cursor = 0;
            while (cursor < bodyText.size()) {
                const size_t lineEnd = bodyText.find("\r\n", cursor);
                if (lineEnd == std::string::npos) {
                    break;
                }
                const std::string sizeText = bodyText.substr(cursor, lineEnd - cursor);
                const size_t chunkSize = static_cast<size_t>(std::strtoul(sizeText.c_str(), nullptr, 16));
                cursor = lineEnd + 2;
                if (chunkSize == 0) {
                    break;
                }
                if (cursor + chunkSize > bodyText.size()) {
                    decoded.append(bodyText, cursor, bodyText.size() - cursor);
                    break;
                }
                decoded.append(bodyText, cursor, chunkSize);
                cursor += chunkSize + 2;
            }
            bodyText = decoded;
        }

        if (lower(response.header("Content-Encoding")).find("gzip") != std::string::npos) {
            const auto compressed = std::span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(bodyText.data()), bodyText.size());
            Result<std::vector<uint8_t>> inflated = gunzip(compressed, 32u * 1024u * 1024u);
            if (!inflated.hasError()) {
                bodyText.assign(reinterpret_cast<const char*>(inflated.value().data()),
                                inflated.value().size());
                response.compressed = true;
            }
        }
        response.body = std::move(bodyText);
        response.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);

        if (attempt.followRedirects && redirects < attempt.maxRedirects &&
            (response.statusCode == 301 || response.statusCode == 302 || response.statusCode == 307 ||
             response.statusCode == 308)) {
            const std::string location = response.header("Location");
            if (!location.empty()) {
                ++redirects;
                url = location.rfind("http", 0) == 0 ? location
                                                     : target.scheme + "://" + target.hostHeader() +
                                                           location;
                // Never forward a secure request or its credentials to cleartext.
                if (target.secure) {
                    const auto redirected = parseUrl(url);
                    if (redirected.hasError() || !redirected.value().secure) {
                        return Error(ErrorCode::HTTP_STATUS_ERROR, "HTTPS redirect to an insecure URL refused");
                    }
                }
                // A 301 or 302 turns the request into a GET, body and all.
                //
                // This is what every browser and every HTTP client library does,
                // and it is not optional: RFC 9110 §15.4 permits 301/302 to
                // rewrite the method, and Growtopia relies on it. The dashboard
                // answers the POST with a 302 to a `/player/link/dashboard/
                // validate/...` URL, and that route only answers GET. Re-sending
                // the POST there produced "405 Method Not Allowed" for a request
                // that a browser completes happily — which is exactly the
                // symptom: a login that fails on a call that demonstrably works.
                //
                // 307 and 308 keep the method and the body, because those codes
                // exist precisely to say "the method is right, only the URL
                // moved". Re-POSTing those is correct and skipping it would be a
                // second bug.
                if (response.statusCode == 301 || response.statusCode == 302) {
                    attempt.method = HttpRequest::Method::Get;
                    attempt.body.clear();
                    attempt.formFields.clear();
                    attempt.headers.erase("Content-Type");
                    attempt.headers.erase("Origin");
                    // Origin belongs to the request that was made, and a browser
                    // drops it when the redirect crosses to a GET. Sending the
                    // old one invites the server to treat the hop as a forged
                    // cross-origin form post.
                    attempt.headers.erase("Referer");
                }
                continue;
            }
        }
        return response;
    }
}

Result<HttpResponse> HttpClient::get(std::string url, uint32_t timeoutMs) {
    HttpRequest request;
    request.url = std::move(url);
    request.timeoutMs = timeoutMs;
    return perform(request);
}

Result<HttpResponse> HttpClient::postForm(
    std::string url, const std::vector<std::pair<std::string, std::string>>& fields, uint32_t timeoutMs) {
    HttpRequest request;
    request.method = HttpRequest::Method::Post;
    request.url = std::move(url);
    request.formFields = fields;
    request.timeoutMs = timeoutMs;
    return perform(request);
}

Result<HttpResponse> HttpClient::postJson(std::string url, std::string json, uint32_t timeoutMs) {
    HttpRequest request;
    request.method = HttpRequest::Method::Post;
    request.url = std::move(url);
    request.body = std::move(json);
    request.contentType = "application/json";
    request.timeoutMs = timeoutMs;
    return perform(request);
}

} // namespace zephyr::net
