#include "Game/Net/GrowtopiaLogin.hpp"
#include "Game/Net/ClientIdentityProfile.hpp"
#include "Core/Update.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <string_view>

#include "Core/Json.hpp"
#include "Network/HttpClient.hpp"
#include "Protocol/Crypto.hpp"

namespace zephyr::game {

using core::Error;
using core::ErrorCode;

namespace {

/// The four salts the current client's 64-character SHA-256 KLV is built
/// around (protocol 227). Captured live on 2026-10-30 against the retail
/// client and cross-checked against luminous-license-server
/// `src/growtopia/klv.ts` and Growtopia-Multibot `Utils/Klv.hpp`. They are the
/// client's own constants, not Growtopia secrets.
constexpr const char* kKlvSalt1 = "e9fc40ec08f9ea6393f59c65e37f750aacddf68490c4f92d0d2523a5bc02ea63";
constexpr const char* kKlvSalt2 = "c85df9056ee603b849a93e1ebab5dd5f66e1fb8b2f4a8caef8d13b9f9e013fa4";
constexpr const char* kKlvSalt3 = "3ca373dffbf463bb337e0fd768a2f395b8e417475438916506c721551f32038d";
constexpr const char* kKlvSalt4 = "73eff5914c61a20a71ada81a6fc7780700fb1c0285659b4899bc172a24c14fc1";

/// Uppercase MD5, which the KLV chain uses for one fold. `crypto::md5Hex` is
/// lowercase, and MD5 is case sensitive as an input to the next round, so the
/// conversion is part of the algorithm rather than a formatting choice.
std::string md5Upper(std::string_view data) {
    std::string hex = crypto::md5Hex(data);
    std::transform(hex.begin(), hex.end(), hex.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return hex;
}

/// Lowercase SHA-256, which is the shape every fold of the KLV chain uses.
/// `crypto::sha256Hex` is uppercase, and the hex text of one round is the input
/// of the next, so feeding it uppercase digests diverges from the client at the
/// second fold (verified: the captured vector only reproduces when the folds are
/// lowercase).
std::string sha256Lower(std::string_view data) {
    std::string hex = crypto::sha256Hex(data);
    std::transform(hex.begin(), hex.end(), hex.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return hex;
}

std::string trim(std::string_view text) {
    const auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
    size_t begin = 0;
    while (begin < text.size() && isSpace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    size_t end = text.size();
    while (end > begin && isSpace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

std::string lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

/// A CSPRNG byte, for the rid and the mac.
uint8_t randomByte() { return crypto::randomBytes(1).at(0); }

/// Reads the value of one HTML attribute out of a tag.
///
/// Both quote styles are accepted because the real pages use both: the login
/// form carries `name='_token'` and the dashboard carries
/// `onclick="optionChose('Grow')"`. Matching only one style silently fails to
/// find the token and turns a layout difference into a login failure, so this
/// tries each. Deliberately tiny: the pages need a handful of attributes and
/// pulling in a HTML parser for that would be the larger risk.
std::string attributeValue(std::string_view tag, std::string_view name) {
    for (const char quote : {'"', '\''}) {
        std::string needle(name);
        needle.push_back('=');
        needle.push_back(quote);
        const size_t at = tag.find(needle);
        if (at == std::string_view::npos) {
            continue;
        }
        const size_t start = at + needle.size();
        const size_t end = tag.find(quote, start);
        if (end == std::string_view::npos) {
            continue;
        }
        return std::string(tag.substr(start, end - start));
    }
    return {};
}

} // namespace

namespace {
std::mutex identityMutex;
GrowtopiaConstants& identityStorage() {
    static GrowtopiaConstants constants;
    return constants;
}
} // namespace

GrowtopiaConstants growtopiaConstants() {
    const std::lock_guard lock(identityMutex);
    return identityStorage();
}

void setGrowtopiaConstants(GrowtopiaConstants constants) {
    const std::lock_guard lock(identityMutex);
    identityStorage() = std::move(constants);
}

core::Status adoptClientIdentityProfile(const ClientIdentityProfile& profile) {
    const std::lock_guard lock(identityMutex);
    return applyClientIdentityProfile(identityStorage(),profile);
}
bool adoptDiscoveredGameVersion(std::string_view version) {
    if(version.empty() || version.size()>32 || !std::ranges::all_of(version,[](unsigned char c){return (c>='0'&&c<='9')||c=='.';})) return false;
    const auto parsed=parseLatestGameVersion("{\"version\":\""+std::string(version)+"\"}");
    if(parsed.hasError()) return false;
    const std::lock_guard lock(identityMutex);
    auto& current=identityStorage();
    if(core::compareVersions(parsed.value(),current.gameVersion)<=0) return false;
    current.gameVersion=parsed.value();return true;
}

namespace {

/// Applies `key` when it is present, recording that it did.
void overrideInt(const JsonValue& value, std::string_view key, int32_t& target,
                 std::vector<std::string>& applied) {
    if (const JsonValue& found = value[key]; found.isNumber()) {
        target = static_cast<int32_t>(found.asInt(target));
        applied.emplace_back(key);
    }
}

void overrideString(const JsonValue& value, std::string_view key, std::string& target,
                    std::vector<std::string>& applied) {
    if (const JsonValue& found = value[key]; found.isString()) {
        target = found.asString(target);
        applied.emplace_back(key);
    }
}

} // namespace

Result<std::vector<std::string>> applyIdentityOverrides(GrowtopiaConstants& constants,
                                                        const JsonValue& value) {
    std::vector<std::string> applied;
    if (!value.isObject()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "identity overrides must be a JSON object");
    }

    overrideInt(value, "protocol", *reinterpret_cast<int32_t*>(&constants.protocol), applied);
    overrideInt(value, "fhash", constants.fhash, applied);
    overrideInt(value, "web_fz", constants.webFz, applied);
    overrideInt(value, "web_cbits", constants.webCbits, applied);
    overrideInt(value, "web_player_age", constants.webPlayerAge, applied);
    overrideInt(value, "web_gdpr", constants.webGdpr, applied);
    overrideInt(value, "web_zf", constants.webZf, applied);
    overrideInt(value, "redirect_protocol", *reinterpret_cast<int32_t*>(&constants.redirectProtocol),
                applied);
    overrideInt(value, "redirect_fz", constants.redirectFz, applied);
    overrideInt(value, "redirect_cbits", constants.redirectCbits, applied);
    overrideInt(value, "redirect_player_age", constants.redirectPlayerAge, applied);
    overrideInt(value, "redirect_gdpr", constants.redirectGdpr, applied);
    overrideInt(value, "redirect_zf", constants.redirectZf, applied);
    overrideString(value, "game_version", constants.gameVersion, applied);
    overrideString(value, "val_key", constants.valKey, applied);
    overrideString(value, "web_platform_ids", constants.webPlatformIds, applied);
    overrideString(value, "redirect_platform_ids", constants.redirectPlatformIds, applied);
    overrideString(value, "mobile_platform_ids", constants.mobilePlatformIds, applied);
    overrideString(value, "mobile_device_version", constants.mobileDeviceVersion, applied);
    overrideString(value, "browser_user_agent", constants.browserUserAgent, applied);
    overrideString(value, "services_user_agent", constants.servicesUserAgent, applied);

    return applied;
}

GrowtopiaConstants constantsFromJson(const JsonValue& value) {
    GrowtopiaConstants constants;
    static_cast<void>(applyIdentityOverrides(constants, value));
    return constants;
}

int32_t growtopiaHash(std::string_view text) {
    // rotate-left five, seeded with 0x55555555, over the bytes *plus* a NUL
    // terminator. The terminator is the detail that is easy to miss: hashing
    // without it yields a different value and the login is refused.
    uint32_t h = 0x55555555u;
    for (const char raw : text) {
        h = std::rotl(h, 5) + static_cast<uint8_t>(raw);
    }
    h = std::rotl(h, 5); // the NUL terminator
    return static_cast<int32_t>(h);
}

std::string computeKlv(const std::string& gameVersion, const std::string& protocol,
                       const std::string& rid) {
    // The scheme the retail client sends with protocol 227 (captured live
    // 2026-10-30): four salts and only protocol/version/rid as inputs. Note
    // the folds are not symmetric -- the protocol is sha256'd, md5Upper'd and
    // sha256'd again; the rid goes sha256 -> md5Upper -> sha256; the version is
    // sha256'd twice; the protocol's sha256 is reused inside the last piece.
    // Every SHA-256 here is lowercase hex; only the MD5 fold is uppercase.
    const std::string protoSha = sha256Lower(protocol);
    const std::string fixed0 = sha256Lower(md5Upper(protoSha));
    const std::string fixed1 = sha256Lower(sha256Lower(gameVersion));
    const std::string fixed2 = sha256Lower(protoSha + kKlvSalt4);

    std::string combined;
    combined.reserve(320);
    combined += fixed0;
    combined += kKlvSalt1;
    combined += fixed1;
    combined += kKlvSalt2;
    combined += sha256Lower(md5Upper(sha256Lower(rid)));
    combined += kKlvSalt3;
    combined += fixed2;
    return sha256Lower(combined);
}

std::string generateRid() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto nanos =
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
    // Zero padded to 32 hex digits, which is the width the server expects.
    char buffer[33];
    std::snprintf(buffer, sizeof(buffer), "%032llX", static_cast<unsigned long long>(nanos));
    return std::string(buffer);
}

std::string randomHex(size_t count) {
    static constexpr char kDigits[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        out.push_back(kDigits[randomByte() & 0x0F]);
    }
    return out;
}

std::string randomMac() {
    char buffer[32];
    // 02 marks a locally administered unicast address.
    std::snprintf(buffer, sizeof(buffer), "02:%02X:%02X:%02X:%02X:%02X", randomByte(), randomByte(),
                  randomByte(), randomByte(), randomByte());
    return std::string(buffer);
}

core::Result<ServerData> parseServerData(const std::string& body) {
    ServerData data;
    size_t cursor = 0;
    while (cursor < body.size()) {
        size_t end = body.find('\n', cursor);
        if (end == std::string::npos) {
            end = body.size();
        }
        const std::string line = body.substr(cursor, end - cursor);
        cursor = end + 1;

        // The end marker terminates the record list; everything after it is
        // padding the server appends for its own clients.
        if (line.rfind("RTENDMARKERBS1001", 0) == 0) {
            break;
        }
        if (line.empty()) {
            continue;
        }
        const size_t bar = line.find('|');
        if (bar == std::string::npos) {
            continue;
        }
        const std::string key = trim(line.substr(0, bar));
        const std::string value = trim(line.substr(bar + 1));

        if (key == "server") {
            data.server = value;
        } else if (key == "port") {
            // Parsed by hand: the body is attacker-adjacent input and stoul
            // throws on anything that is not a number -- including, on a
            // nineteen digit run of digits, std::out_of_range, which nothing
            // between here and the task-pool worker catches. A port is at most
            // five digits, so the length is the check that makes stoul safe.
            unsigned long parsed = 0;
            const bool digits = !value.empty() &&
                                std::ranges::all_of(value, [](unsigned char c) {
                                    return std::isdigit(c) != 0;
                                });
            if (digits && value.size() <= 5) {
                parsed = std::stoul(value);
            }
            data.port = parsed > 0xFFFF ? 0 : static_cast<uint16_t>(parsed);
        } else if (key == "loginurl") {
            data.loginUrl = value;
        } else if (key == "meta") {
            data.meta = value;
        } else if (key == "#maint") {
            data.maintenance = value;
        }
        // Every other key, including the beta servers, is deliberately ignored.
    }

    if (data.port == 0) {
        return core::Error(core::ErrorCode::BOT_LOGIN_FAILED,
                           "server_data did not report a usable port")
            .with("server", data.server);
    }
    if (data.server.empty()) {
        return core::Error(core::ErrorCode::BOT_LOGIN_FAILED,
                           "server_data did not report a server");
    }
    return data;
}

core::Result<std::string> parseLatestGameVersion(const std::string& body) {
    // A store listing is JSON, but only one key matters and a JSON parser here
    // would be a dependency bought for a substring. The quotes are part of the
    // needle so a key that merely *ends* in `version` cannot match.
    constexpr std::string_view kKey = "\"version\":\"";
    const size_t at = body.find(kKey);
    if (at == std::string::npos) {
        return core::Error(core::ErrorCode::INVALID_ARGUMENT,
                           "the store listing carries no version field");
    }
    const size_t begin = at + kKey.size();
    const size_t end = body.find('"', begin);
    if (end == std::string::npos || end == begin) {
        return core::Error(core::ErrorCode::INVALID_ARGUMENT,
                           "the store listing has an empty version field");
    }
    std::string version = body.substr(begin, end - begin);
    // A version travels inside a `key|value` login line, so a value that could
    // carry a newline or a bar would become a second field. It is a number with
    // dots; anything else is refused rather than escaped.
    const bool digitsAndDots = std::ranges::all_of(version, [](unsigned char c) {
        return std::isdigit(c) != 0 || c == '.';
    });
    if (!digitsAndDots) {
        return core::Error(core::ErrorCode::INVALID_ARGUMENT,
                           "the store listing has a version that is not a number");
    }
    return version;
}

core::Result<std::string> extractCsrfToken(const std::string& html) {
    // Look for the hidden input the login page carries. Scanning tags and
    // asking for the attribute is enough; no HTML parser needed.
    size_t cursor = 0;
    while (cursor < html.size()) {
        const size_t open = html.find('<', cursor);
        if (open == std::string::npos) {
            break;
        }
        const size_t close = html.find('>', open);
        if (close == std::string::npos) {
            break;
        }
        const std::string tag = html.substr(open, close - open + 1);
        if (attributeValue(tag, "name") == "_token") {
            const std::string value = attributeValue(tag, "value");
            if (!value.empty()) {
                return value;
            }
        }
        cursor = close + 1;
    }
    return core::Error(core::ErrorCode::BOT_LOGIN_FAILED,
                       "the login page carried no CSRF token; the page layout may have changed");
}

namespace {

/// Reads `name=value` out of a URL's query string, percent-decoded.
///
/// Written by hand rather than with a URL parser because there is none in the
/// project and a 30-line one for a single parameter is not worth a dependency.
std::string queryParameter(std::string_view url, std::string_view name) {
    const size_t start = url.find('?');
    if (start == std::string::npos) {
        return {};
    }
    std::string_view query = url.substr(start + 1);
    const size_t end = query.find_first_of("# \t\r\n");
    if (end != std::string::npos) {
        query = query.substr(0, end);
    }
    size_t cursor = 0;
    while (cursor < query.size()) {
        size_t next = query.find('&', cursor);
        if (next == std::string::npos) {
            next = query.size();
        }
        const std::string_view pair = query.substr(cursor, next - cursor);
        const size_t equals = pair.find('=');
        if (equals != std::string_view::npos && pair.substr(0, equals) == name) {
            return net::percentDecode(std::string(pair.substr(equals + 1)));
        }
        cursor = next + 1;
    }
    return {};
}

} // namespace

std::string tokenFromRedirectHeader(std::string_view location) {
    if (location.empty()) {
        return {};
    }
    return queryParameter(location, "token");
}

std::string tokenFromRedirect(std::string_view locationHeader, std::string_view body) {
    // The header first: it is the actual redirect and it is what a browser uses.
    const std::string fromHeader = tokenFromRedirectHeader(locationHeader);
    if (!fromHeader.empty()) {
        return fromHeader;
    }
    // A deployment that answers 200 with a meta-refresh instead of a 302 carries
    // the same URL in the page, so the token is still recoverable.
    const size_t refresh = body.find("http-equiv=\"refresh\"");
    if (refresh == std::string_view::npos) {
        return {};
    }
    const size_t url = body.find("url='", refresh);
    if (url == std::string_view::npos) {
        return {};
    }
    const size_t end = body.find('\'', url + 5);
    if (end == std::string_view::npos) {
        return {};
    }
    return queryParameter(body.substr(url + 5, end - url - 5), "token");
}

std::string extractLoginError(const std::string& html) {
    // The failure banner is the element with both text-danger classes. The text
    // between its angle brackets is the message the server wants shown.
    const size_t at = html.find("text-danger-wrapper");
    if (at == std::string::npos) {
        return {};
    }
    const size_t open = html.find('>', at);
    if (open == std::string::npos) {
        return {};
    }
    const size_t close = html.find('<', open);
    if (close == std::string::npos) {
        return {};
    }
    return trim(html.substr(open + 1, close - open - 1));
}

core::Result<DashboardLinks> parseDashboard(const std::string& html) {
    // A JSON body here means the dashboard refused the request, and its
    // message is the reason. Detecting it first avoids reporting a missing link
    // when the real problem is a rejected KLV.
    const size_t firstNonSpace = html.find_first_not_of(" \t\r\n");
    if (firstNonSpace != std::string::npos && html[firstNonSpace] == '{') {
        // A JSON body here is the dashboard's own refusal. Its message is the only
        // place the reason appears, so it is carried on the error for the caller
        // to classify: the same reply means "your KLV was wrong" on one account
        // and "slow down" on another, and reporting both as one generic failure
        // is how a login loop turns a soft block into a hard one.
        //
        // Parsed with the engine's JSON reader rather than by scanning for the
        // first pair of quotes: the object has several keys ("error",
        // "message", ...) and the first one is not the one wanted.
        std::string message;
        const core::Result<core::JsonValue> json = core::JsonValue::parse(html);
        if (!json.hasError()) {
            message = json.value().getString("message", "");
            if (message.empty()) {
                message = json.value().getString("error", "");
            }
        }
        return core::Error(core::ErrorCode::BOT_LOGIN_FAILED,
                           message.empty()
                               ? "the dashboard refused the request; the KLV or the meta did not agree"
                               : "the dashboard refused the request: " + message)
            .with("message", message);
    }

    DashboardLinks links;
    size_t cursor = 0;
    while (cursor < html.size()) {
        const size_t open = html.find('<', cursor);
        if (open == std::string::npos) {
            break;
        }
        const size_t close = html.find('>', open);
        if (close == std::string::npos) {
            break;
        }
        const std::string tag = html.substr(open, close - open + 1);
        const std::string onclick = attributeValue(tag, "onclick");
        if (!onclick.empty()) {
            const std::string href = attributeValue(tag, "href");
            if (onclick.find("optionChose('Apple')") != std::string::npos) {
                links.apple = href;
            } else if (onclick.find("optionChose('Google')") != std::string::npos) {
                links.google = href;
            } else if (onclick.find("optionChose('Grow')") != std::string::npos) {
                links.growtopia = href;
            }
        }
        cursor = close + 1;
    }

    if (!links.usable()) {
        return core::Error(core::ErrorCode::BOT_LOGIN_FAILED,
                           "the dashboard carried no Growtopia entry link");
    }
    return links;
}

std::string buildPipeBody(const std::vector<std::pair<std::string, std::string>>& fields) {
    std::string body;
    for (const auto& [key, value] : fields) {
        body += key;
        body.push_back('|');
        body += value;
        body.push_back('\n');
    }
    return body;
}

std::string buildDashboardBody(std::string_view rid, int32_t hash, std::string_view meta,
                               std::string_view country, std::string_view mac,
                               std::string_view wk, const GrowtopiaConstants& c) {
    const std::string klv =
        computeKlv(c.gameVersion, std::to_string(c.protocol), std::string(rid));

    return buildPipeBody({
        {"tankIDName", ""},
        {"tankIDPass", ""},
        {"requestedName", ""},
        {"f", "1"},
        {"protocol", std::to_string(c.protocol)},
        {"game_version", c.gameVersion},
        {"fz", std::to_string(c.webFz)},
        {"cbits", std::to_string(c.webCbits)},
        {"player_age", std::to_string(c.webPlayerAge)},
        {"GDPR", std::to_string(c.webGdpr)},
        {"FCMToken", ""},
        {"category", "_-5100"},
        {"totalPlaytime", "0"},
        {"klv", klv},
        {"meta", std::string(meta)},
        {"fhash", std::to_string(c.fhash)},
        {"rid", std::string(rid)},
        {"platformID", c.webPlatformIds},
        {"deviceVersion", "0"},
        {"country", std::string(country)},
        {"hash", std::to_string(hash)},
        {"mac", std::string(mac)},
        {"wk", std::string(wk)},
        {"zf", std::to_string(c.webZf)},
        {"lmode", "1"},
    });
}

LoginFailure classifyLoginError(const std::string& message) {
    const std::string text = lower(message);
    // Order matters only in that `exhausted` is the more specific of the two
    // account-state messages, but both are checked before the rate limit phrases
    // because "too many" can appear in a sentence about exhausted attempts.
    if (text.find("exhausted") != std::string::npos) {
        return LoginFailure::Exhausted;
    }
    if (text.find("mismatched") != std::string::npos) {
        return LoginFailure::WrongCredentials;
    }
    // The soft block has several wordings depending on which endpoint produced
    // it, and the dashboard uses yet another. All of them mean the same thing:
    // stop for now.
    static const char* kRateLimitPhrases[] = {"try again", "login again", "too many",
                                              "blocked",  "rate limit", "too often"};
    for (const char* phrase : kRateLimitPhrases) {
        if (text.find(phrase) != std::string::npos) {
            return LoginFailure::RateLimited;
        }
    }
    return LoginFailure::Other;
}

LoginCooldown classifyGameServerRefusal(const std::string& message) {
    const std::string text = lower(message);
    const auto has = [&text](const char* needle) {
        return text.find(needle) != std::string::npos;
    };

    // The server reports a refusal as two lines:
    //
    //   action|log
    //   msg|`4Sorry, this account is currently banned...
    //
    // The `msg|` line is the only place the real message lives -- the first line
    // is just the verb. Keep it (colour codes stripped) on every branch below so
    // the UI can show Growtopia's own words instead of a category label; the
    // ban duration in particular only exists in that text.
    std::string detail;
    {
        const size_t at = text.find("msg|");
        if (at != std::string::npos) {
            detail = message.substr(at + 4);
            // Trim the trailing newline(s) the pipe frame carries.
            while (!detail.empty() &&
                   (detail.back() == '\n' || detail.back() == '\r' || detail.back() == ' ')) {
                detail.pop_back();
            }
            // Strip Growtopia colour codes: a backtick or backslash followed by
            // one selector character. Requires a backtick/backslash to appear at
            // all, which a plain sentence does not.
            std::string clean;
            clean.reserve(detail.size());
            for (size_t i = 0; i < detail.size(); ++i) {
                if ((detail[i] == '`' || detail[i] == '\\') && i + 1 < detail.size()) {
                    ++i;
                    continue;
                }
                clean.push_back(detail[i]);
            }
            detail = std::move(clean);
        }
    }
    // Growtopia names the wait itself when it throttles: "Fail to login. Please
    // try again in 30 seconds." Answering that with a fixed 15 s put the next
    // Start inside the window, so it spent a real login on a refusal the server
    // had already announced -- which extends the block instead of ending it
    // (2026-10-25 live: 30 s demanded, 15 s used).
    const auto namedWait = [&text]() -> uint32_t {
        const size_t at = text.find(" in ");
        if (at == std::string::npos) {
            return 0;
        }
        size_t i = at + 4;
        uint32_t value = 0;
        size_t digits = 0;
        while (i < text.size() && digits < 4 && text[i] >= '0' && text[i] <= '9') {
            value = value * 10 + static_cast<uint32_t>(text[i] - '0');
            ++i;
            ++digits;
        }
        if (digits == 0) {
            return 0;
        }
        while (i < text.size() && text[i] == ' ') {
            ++i;
        }
        if (text.compare(i, 6, "second") == 0) {
            return value;
        }
        if (text.compare(i, 6, "minute") == 0) {
            return value * 60;
        }
        return 0;
    };
    const auto withDetail = [&detail, &namedWait](LoginCooldown cooldown) {
        // A wait the server spelled out wins over the per-category default. A
        // permanent refusal keeps `stop` and schedules no retry at all.
        if (!cooldown.stop && cooldown.seconds != 0) {
            const uint32_t named = namedWait();
            if (named != 0) {
                cooldown.seconds = named;
            }
        }
        cooldown.detail = detail;
        return cooldown;
    };

    // A required update cannot be retried: the client is too old. The game says
    // it either in words (`UPDATE REQUIRED! ... GrowtopiaInstaller.exe`) or as
    // `action|set_url` with the label below, which is the frame a bare
    // `action|logon_fail` precedes on the live server.
    if (has("update required") || has("update_required") || has("please update") ||
        has("download latest version")) {
        return withDetail({"update_required", 0, true, "client update required", {}});
    }
    // Banned / suspended: permanent, no retry at all.
    if (has("banned") || has("suspended") || has("account is disabled")) {
        return withDetail({"banned", 0, true, "the account is banned or suspended", {}});
    }
    // Wrong password / invalid credentials: retrying locks the account.
    if (has("invalid credentials") || has("mismatched") || has("wrong password") ||
        has("invalid password")) {
        return withDetail({"wrong_credentials", 0, true, "wrong credentials", {}});
    }
    // Advanced Account Protection: 2FA, the longest ordinary wait.
    if (has("advanced account protection") || has("2fa") || has("two-factor")) {
        return withDetail({"two_factor", 120, false, "account needs 2FA", {}});
    }
    // Server maintenance: wait ten minutes, matching Mori's 600 s.
    if (has("maintenance")) {
        return withDetail({"maintenance", 600, false, "server maintenance", {}});
    }
    // Overloaded server: short wait.
    if (has("overloaded") || has("server overloaded")) {
        return withDetail({"server_overload", 30, false, "server overloaded", {}});
    }
    // Too many logins in the window: the shortest wait, matching Mori's 5 s.
    if (has("too many people logging in") || has("too many logins") ||
        has("too many login")) {
        return withDetail({"too_many_logins", 5, false, "too many logins", {}});
    }
    // A generic logon_fail with no recognisable reason: back off a little rather
    // than hammering, which is the default that keeps a soft block from growing.
    if (has("logon_fail") || has("try again") || has("login again")) {
        return withDetail({"rate_limited", 15, false, "the server asked us to slow down", {}});
    }
    return withDetail(LoginCooldown{});
}

} // namespace zephyr::game
