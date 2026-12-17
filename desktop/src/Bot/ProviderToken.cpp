#include "Bot/ProviderToken.hpp"

#include <algorithm>
#include <cctype>
#include <unordered_set>

#include "Bot/SaveDat.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"

namespace zephyr::bot {

namespace {

std::string trim(std::string_view value) {
    size_t begin = 0;
    size_t end = value.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(value[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) {
        --end;
    }
    return std::string(value.substr(begin, end - begin));
}

// Lower-cased, with '_' dropped, so `player_age` and `playerage` are one key.
std::string normalizeKey(std::string_view key) {
    std::string out;
    out.reserve(key.size());
    for (const char ch : key) {
        if (ch == '_') {
            continue;
        }
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

std::vector<std::string> splitPipe(std::string_view text) {
    std::vector<std::string> parts;
    std::string current;
    for (const char ch : text) {
        if (ch == '|') {
            parts.push_back(current);
            current.clear();
        } else if (ch != '\r' && ch != '\n') {
            current.push_back(ch);
        }
    }
    parts.push_back(current);
    return parts;
}

bool validWk(const std::string& wk) {
    std::string lower;
    lower.reserve(wk.size());
    for (const char ch : wk) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return wk.size() == 32 || lower == "none0" || wk.empty();
}

/// True for a 32-character hex string — what an RID or a WK is.
bool isHex32(std::string_view value) {
    if (value.size() != 32) {
        return false;
    }
    for (const char ch : value) {
        const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                         (ch >= 'A' && ch <= 'F');
        if (!hex) {
            return false;
        }
    }
    return true;
}

/// True for a `xx:xx:xx:xx:xx:xx` MAC. The official export always uses this
/// shape, which is what tells a 5-part record apart from a 4-part one.
bool looksLikeMac(std::string_view value) {
    int digits = 0;
    for (const char ch : value) {
        if (ch == ':') {
            continue;
        }
        const bool hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                         (ch >= 'A' && ch <= 'F');
        if (!hex) {
            return false;
        }
        ++digits;
    }
    return digits == 12;
}

/// True for a token: a long, non-hex-32 string. The official export puts the
/// code (an email or a short name) first and the token second, while the legacy
/// positional record puts the token first — this is the discriminator between
/// them.
bool looksLikeToken(std::string_view value) {
    return value.size() > 40 && !isHex32(value);
}

/// True for a platform id: digits and commas, e.g. "1" or "3,1,1". A seller's
/// export sometimes carries a signed number in that slot instead (an account
/// hash), and reading it as a platform put `platformID|-1961471292` on the
/// socket -- a login the server refuses with nothing pointing at the field.
bool looksLikePlatformId(std::string_view value) {
    if (value.empty() || value.size() > 11) {
        return false;
    }
    bool digit = false;
    for (const char ch : value) {
        if (ch >= '0' && ch <= '9') {
            digit = true;
            continue;
        }
        if (ch != ',') {
            return false;
        }
    }
    return digit;
}

std::string cleanTokenValue(std::string_view raw);
std::string detectPlatform(const std::string& mac, const std::string& wk);
std::string normalizePlatformName(std::string_view value);

std::string_view takeColonPlatform(std::string_view& token) {
    const size_t colon = token.rfind(':');
    if (colon == std::string_view::npos || colon <= 40) return {};

    const std::string_view encoded = token.substr(0, colon);
    const std::string_view suffix = token.substr(colon + 1);
    // Older saves padded the suffix along with the token.
    if (suffix.empty() || suffix.size() > 3 ||
        std::string_view("0124").find(suffix.front()) == std::string_view::npos ||
        suffix.substr(1).find_first_not_of('=') != std::string_view::npos) {
        return {};
    }
    const size_t padding = encoded.find('=');
    if (encoded.substr(0, padding).find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") != std::string_view::npos ||
        (padding != std::string_view::npos &&
         (encoded.size() - padding > 2 || encoded.substr(padding).find_first_not_of('=') != std::string_view::npos))) {
        return {};
    }
    token = encoded;
    return suffix.substr(0, 1);
}

void setCompactToken(std::string_view token, BotCredentials::ProviderToken& provider) {
    const auto separator = token.find(':');
    std::string platform;
    if (separator != std::string_view::npos && separator <= 11 &&
        looksLikeToken(token.substr(separator + 1))) {
        platform = normalizePlatformName(token.substr(0, separator));
        if (!platform.empty()) token.remove_prefix(separator + 1);
    }
    const auto suffix = takeColonPlatform(token);
    if (provider.platform.empty()) {
        if (platform.empty()) platform = suffix;
        provider.platform = platform.empty() ? detectPlatform(provider.mac, provider.wk)
                                             : std::move(platform);
    }
    provider.token = cleanTokenValue(token);
}

/// Seller export used by the token lists this project receives:
///
///   [CODE|]MAC:RID:[WK:][PLATFORM:]TOKEN[:PLATFORM]
///
/// The first five colons belong to the MAC. The next three separate the
/// identity fields. Read the remaining token and optional platform together.
bool parseCompactColonRecord(std::string_view text, BotCredentials::ProviderToken& provider) {
    std::string_view payload = text;
    const size_t bar = text.find('|');
    if (bar != std::string_view::npos) {
        // This compact format has at most two pipes: the optional account label
        // and a trailing platform (seller exports ship
        // `email|mac:rid:wk:token|0`). Anything else with more pipes belongs to
        // one of the established positional/keyed forms.
        provider.name = trim(text.substr(0, bar));
        payload = text.substr(bar + 1);
        const size_t secondBar = payload.find('|');
        if (secondBar != std::string_view::npos) {
            const std::string platform = trim(payload.substr(secondBar + 1));
            provider.platform = normalizePlatformName(platform);
            if (provider.platform.empty() && !looksLikePlatformId(platform)) {
                return false;
            }
            if (provider.platform.empty()) provider.platform = platform;
            payload = payload.substr(0, secondBar);
        }
    }

    size_t separators[8]{};
    size_t count = 0;
    for (size_t i = 0; i < payload.size() && count < 8; ++i) {
        if (payload[i] == ':') {
            separators[count++] = i;
        }
    }
    if (count < 7) return false;
    provider.mac = trim(payload.substr(0, separators[5]));
    provider.rid = trim(payload.substr(separators[5] + 1,
                                       separators[6] - separators[5] - 1));
    std::string_view token = payload.substr(separators[6] + 1);
    provider.wk = "NONE0";
    if (count == 8) {
        const auto field = trim(payload.substr(separators[6] + 1,
                                               separators[7] - separators[6] - 1));
        if (validWk(field)) {
            provider.wk = field;
            token = payload.substr(separators[7] + 1);
        } else if (normalizePlatformName(field).empty() && !looksLikeToken(field)) {
            return false;
        }
    }
    setCompactToken(token, provider);

    return looksLikeMac(provider.mac) && isHex32(provider.rid) && validWk(provider.wk) &&
           looksLikeToken(provider.token);
}

// Masconon clean_token_value: pull ?token= out of a URL-ish value, undo the
// percent-escapes a paste carries, turn spaces into '+', and re-pad base64 to
// a multiple of 4. Padding only applies to long tokens: a short synthetic
// value (every test fixture) is not base64 and padding it would corrupt it.
// ponytail: full percent-decoding is reduced to the three escapes the stores
// actually emit (%2B %2F %3D, plus %20); add a general decoder if a seller
// starts emitting others.
std::string cleanTokenValue(std::string_view raw) {
    std::string tk = trim(raw);
    if (tk.size() >= 2 && ((tk.front() == '"' && tk.back() == '"') ||
                            (tk.front() == '\'' && tk.back() == '\''))) {
        tk = tk.substr(1, tk.size() - 2);
    }
    const size_t q = tk.find("token=");
    if (q != std::string::npos && q > 0 && (tk[q - 1] == '?' || tk[q - 1] == '&')) {
        std::string rest = tk.substr(q + 6);
        const size_t end = rest.find_first_of("&#\r\n\t ");
        tk = rest.substr(0, end);
    }
    std::string out;
    out.reserve(tk.size());
    for (size_t i = 0; i < tk.size(); ++i) {
        if (tk[i] == '%' && i + 2 < tk.size()) {
            const std::string esc = tk.substr(i + 1, 2);
            std::string lower = esc;
            for (char& c : lower) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (lower == "2b") { out.push_back('+'); i += 2; continue; }
            if (lower == "2f") { out.push_back('/'); i += 2; continue; }
            if (lower == "3d") { out.push_back('='); i += 2; continue; }
            if (lower == "20") { out.push_back('+'); i += 2; continue; }
        }
        out.push_back(tk[i] == ' ' ? '+' : tk[i]);
    }
    if (out.size() >= 40) {
        if (out.size() % 4 == 2) out += "==";
        else if (out.size() % 4 == 3) out += "=";
    }
    return out;
}

// Panda normalize_platform: "windows"/"win" -> 0, "ios" -> 1, "macos"/"mac" ->
// 2, "android" -> 4, a bare 0/1/2/4 -> itself. Anything else (a real platform
// id triple, a vid, garbage) returns empty so the caller decides.
std::string normalizePlatformName(std::string_view value) {
    std::string text;
    text.reserve(value.size());
    for (const char ch : value) {
        if (ch == ' ' || ch == '\t') continue;
        text.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (text.empty()) return {};
    if (text == "0" || text == "1" || text == "2" || text == "4") return text;
    if (text == "windows" || text == "win") return "0";
    if (text == "ios") return "1";
    if (text == "macos" || text == "mac") return "2";
    if (text == "android") return "4";
    return {};
}

// Panda detect_platform (platform_by_domain is always empty here -- it was an
// optional per-script override, not a rule): a real wk is a Windows registry
// install; NONE0 with the mobile placeholder MAC is a phone (default 4);
// NONE0 with a real MAC is macOS.
std::string detectPlatform(const std::string& mac, const std::string& wk) {
    std::string wkUpper;
    wkUpper.reserve(wk.size());
    for (const char ch : wk) {
        wkUpper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
    }
    std::string macLower;
    macLower.reserve(mac.size());
    for (const char ch : mac) {
        macLower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    const bool mobileMac = macLower.empty() || macLower == "02:00:00:00:00:00";
    if (wkUpper.empty()) {
        return mobileMac ? "4" : "0";
    }
    if (wkUpper != "NONE0") {
        return "0";
    }
    return mobileMac ? "4" : "2";
}

std::vector<std::string> splitKeyed(std::string_view text) {
    // Keyed records separate on '|' or ';' (masconon key_value takes either).
    std::vector<std::string> parts;
    std::string current;
    for (const char ch : text) {
        if (ch == '|' || ch == ';') {
            parts.push_back(current);
            current.clear();
        } else if (ch != '\r' && ch != '\n') {
            current.push_back(ch);
        }
    }
    parts.push_back(current);
    return parts;
}

bool isKnownKey(std::string_view key) {
    const std::string k = normalizeKey(key);
    return k == "token" || k == "refreshtoken" || k == "rid" || k == "mac" ||
           k == "wk" || k == "vid" || k == "platform" || k == "platformid" ||
           k == "name" || k == "username" || k == "cbits" || k == "playerage" ||
           k == "email" || k == "display" || k == "secret" || k == "mail";
}

// Masconon 3A/3B: colon-only, email first, no pipe at all.
//   3A: email:mac1:...:mac6:rid:wk:token  (10+ subparts, wk slot is a real wk)
//   3B: email:mac1:...:mac6:rid:token     (9+ subparts, wk falls back to the
//       valKey masconon uses, 40db4045f2d8c572efe8c4a060605726)
// The token rejoins any trailing colons. EMAIL:TOKEN (3C) is token-only and
// cannot become a provider record (no device identity), so it is not handled
// here; the ltoken path owns it.
bool parseColonFullRecord(std::string_view text, BotCredentials::ProviderToken& provider) {
    if (text.find('|') != std::string_view::npos) {
        return false;
    }
    std::vector<std::string> sub;
    std::string cur;
    for (const char ch : text) {
        if (ch == ':') {
            sub.push_back(trim(cur));
            cur.clear();
        } else if (ch != '\r' && ch != '\n') {
            cur.push_back(ch);
        }
    }
    sub.push_back(trim(cur));
    if (sub.size() < 9 || sub[0].find('@') == std::string::npos) {
        return false;
    }
    std::string mac;
    for (size_t i = 1; i <= 6; ++i) {
        if (i > 1) mac += ":";
        mac += sub[i];
    }
    if (!looksLikeMac(mac) || !isHex32(sub[7])) {
        return false;
    }
    std::string token;
    size_t tokenAt = 0;
    if (sub.size() >= 10 && validWk(sub[8]) && sub[8] != "NONE0") {
        provider.wk = sub[8];
        tokenAt = 9;
    } else if (sub.size() >= 10 && sub[8] == "NONE0") {
        provider.wk = "NONE0";
        tokenAt = 9;
    } else {
        // 3B: no wk slot; masconon's fallback is the valKey, a hex32.
        provider.wk = "40db4045f2d8c572efe8c4a060605726";
        tokenAt = 8;
    }
    for (size_t i = tokenAt; i < sub.size(); ++i) {
        if (i > tokenAt) token += ":";
        token += sub[i];
    }
    provider.name = sub[0];
    provider.mac = mac;
    provider.rid = sub[7];
    setCompactToken(token, provider);
    return looksLikeToken(provider.token);
}

bool safeText(const std::string& value, size_t maxLen) {
    if (value.size() > maxLen) {
        return false;
    }
    for (const char ch : value) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7F) {
            return false;
        }
    }
    return true;
}

} // namespace

bool looksLikeProviderToken(std::string_view text) {
    BotCredentials::ProviderToken compact;
    if (parseCompactColonRecord(text, compact)) {
        return true;
    }
    BotCredentials::ProviderToken colonFull;
    if (parseColonFullRecord(text, colonFull)) {
        return true;
    }

    // A keyed record names its fields. The marker is a `key:` at the start of a
    // segment; a positional record never has one, even though its values (a mac,
    // a base64 token) may contain a colon. Segments split on '|' or ';'.
    for (const std::string& segment : splitKeyed(text)) {
        const size_t colon = segment.find(':');
        if (colon != std::string::npos && isKnownKey(std::string_view(segment).substr(0, colon))) {
            return true;
        }
    }

    // EMAIL|MAC|RID|TOKEN and shuffled pipe_multi_column carry an email and a
    // MAC among pipe fields; a plain ltoken bundle never has either.
    {
        const std::vector<std::string> parts = splitPipe(text);
        bool hasEmail = false;
        bool hasMac = false;
        for (const std::string& part : parts) {
            const std::string t = trim(part);
            if (t.find('@') != std::string::npos) hasEmail = true;
            if (looksLikeMac(t)) hasMac = true;
        }
        if (hasEmail && hasMac) {
            return true;
        }
    }
    // A positional record is the official export (CODE|TOKEN|MAC|RID|PLATFORM)
    // or an extended official export. The legacy four-part TOKEN|RID|MAC|WK is
    // ambiguous with a regular ltoken bundle, which has the exact same shape
    // and is accepted by the login path. Treat that shape as an ltoken by
    // default; otherwise a desktop ltoken is sent through the provider/mobile
    // checktoken path and can be refused at login. Callers that know they have a
    // provider record can still use parseProviderToken() explicitly.
    size_t pipes = 0;
    for (const char ch : text) {
        if (ch == '|') {
            ++pipes;
        }
    }
    return pipes == 4 || pipes == 5;
}

bool parseProviderToken(std::string_view text, BotCredentials& out) {
    BotCredentials::ProviderToken compact;
    if (parseCompactColonRecord(text, compact)) {
        out.provider = std::move(compact);
        out.ltoken = out.provider.token;
        out.kind = BotCredentials::Kind::ProviderToken;
        return true;
    }

    BotCredentials::ProviderToken colonFull;
    if (parseColonFullRecord(text, colonFull)) {
        out.provider = std::move(colonFull);
        out.ltoken = out.provider.token;
        out.kind = BotCredentials::Kind::ProviderToken;
        return true;
    }

    std::vector<std::string> parts = splitPipe(text);
    if (parts.empty()) {
        return false;
    }

    BotCredentials::ProviderToken provider;
    // No platform default on purpose. An empty field means "the caller's
    // default applies", and that default is now the mobile triple in
    // GrowtopiaConstants: a record with no platform is a token from a phone, and
    // pinning `1` here made every such record claim the desktop client. A
    // positional record still carries its own fifth field, which overwrites this.
    provider.platform = "";

    bool keyed = false;
    for (const std::string& segment : splitKeyed(text)) {
        const size_t colon = segment.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        if (isKnownKey(std::string_view(segment).substr(0, colon))) {
            keyed = true;
            break;
        }
    }

    if (!keyed) {
        // Panda platform suffix: the LAST pipe field, when the shape says it is
        // an extra field rather than the record's own platform/vid slot.
        std::string suffixPlatform;
        if (parts.size() >= 3) {
            const std::string lastPlat = normalizePlatformName(trim(parts.back()));
            bool extra = false;
            if (!lastPlat.empty()) {
                if (parts.size() == 3 && parts[1].find(':') != std::string::npos) {
                    extra = true;
                } else if (parts.size() == 6 && !looksLikePlatformId(trim(parts[4]))) {
                    extra = true;
                } else if (parts.size() == 5 && looksLikeMac(trim(parts[1])) &&
                           isHex32(trim(parts[2]))) {
                    extra = true;
                }
            }
            if (extra) {
                suffixPlatform = lastPlat;
                parts.pop_back();
            }
        }
        // Two positional shapes. The official export leads with a code (an email
        // or a short name) and puts the token second; the legacy record leads
        // with the token itself. A token is long and not 32-hex, so the second
        // part decides which shape this is.
        if (parts.size() == 2 && parts[1].find(':') != std::string::npos) {
            // Panda Format2 / masconon refreshed: EMAIL|MAC:RID:[WK:]TOKEN
            std::vector<std::string> sub;
            std::string cur;
            for (const char ch : parts[1]) {
                if (ch == ':') {
                    sub.push_back(trim(cur));
                    cur.clear();
                } else {
                    cur.push_back(ch);
                }
            }
            sub.push_back(trim(cur));
            if (sub.size() < 8) {
                return false;
            }
            std::string mac;
            for (size_t i = 0; i < 6; ++i) {
                if (i > 0) mac += ":";
                mac += sub[i];
            }
            provider.name = trim(parts[0]);
            provider.mac = mac;
            provider.rid = sub[6];
            size_t tokenAt = 0;
            if (sub.size() >= 9) {
                provider.wk = sub[7];
                tokenAt = 8;
            } else {
                provider.wk = "NONE0";
                tokenAt = 7;
            }
            std::string token;
            for (size_t i = tokenAt; i < sub.size(); ++i) {
                if (i > tokenAt) token += ":";
                token += sub[i];
            }
            provider.platform = suffixPlatform;
            setCompactToken(token, provider);
        } else if (parts.size() == 5 && !looksLikeToken(parts[0]) &&
                   looksLikeToken(parts[1]) &&
                   (trim(parts[4]) == "NONE0" || isHex32(trim(parts[4])))) {
            // Panda Format1: EMAIL|TOKEN|MAC|RID|WK[|PLATFORM]
            provider.name = trim(parts[0]);
            provider.token = cleanTokenValue(parts[1]);
            provider.mac = trim(parts[2]);
            provider.rid = trim(parts[3]);
            provider.wk = trim(parts[4]);
            provider.platform = suffixPlatform.empty()
                                    ? detectPlatform(provider.mac, provider.wk)
                                    : suffixPlatform;
        }

        const bool official = parts.size() >= 5 && !looksLikeToken(parts[0]) &&
                              looksLikeToken(parts[1]);
        if (!provider.token.empty()) {
            // Format2/Format1 above already filled the record.
        } else if (official) {
            // CODE|TOKEN|MAC|RID|PLATFORM[|VID]
            provider.token = cleanTokenValue(parts[1]);
            provider.mac = trim(parts[2]);
            provider.rid = trim(parts[3]);
            provider.platform = !suffixPlatform.empty()
                                    ? suffixPlatform
                                    : (looksLikePlatformId(trim(parts[4]))
                                           ? trim(parts[4])
                                           : normalizePlatformName(trim(parts[4])));
            if (parts.size() > 5) {
                provider.vid = trim(parts[5]);
            }
            // The export carries no `wk`; NONE0 is the literal the server holds
            // for an absent one.
            provider.wk = "NONE0";
            // The leading code names the account, which the UI shows and which
            // checktoken echoes back as `aid`.
            provider.name = trim(parts[0]);
        } else if (parts.size() == 4 && trim(parts[0]).find('@') != std::string::npos &&
                   looksLikeToken(trim(parts[1]))) {
            // Format 1 with the `wk` slot omitted: EMAIL|TOKEN|MAC|RID. A token
            // is long and never a MAC, so this cannot be Format3 below.
            // pandastore accepts the shape by locating the MAC itself; reading
            // it as Format3 put the MAC in `rid` and every such line failed its
            // 32-character RID check, so a seller export without `wk` imported
            // nothing.
            provider.name = trim(parts[0]);
            provider.token = cleanTokenValue(parts[1]);
            provider.mac = trim(parts[2]);
            provider.rid = trim(parts[3]);
            provider.wk = "NONE0";
            provider.platform = suffixPlatform.empty()
                                    ? detectPlatform(provider.mac, provider.wk)
                                    : suffixPlatform;
        } else if (parts.size() == 4 &&
                   (trim(parts[0]).find('@') != std::string::npos ||
                    looksLikeMac(trim(parts[1])))) {
            // Panda Format3: EMAIL|MAC|RID|TOKEN (token LAST, not first).
            provider.name = trim(parts[0]);
            provider.mac = trim(parts[1]);
            provider.rid = trim(parts[2]);
            provider.token = cleanTokenValue(parts[3]);
            provider.wk = "NONE0";
            provider.platform = suffixPlatform.empty()
                                    ? detectPlatform(provider.mac, provider.wk)
                                    : suffixPlatform;
        } else if (parts.size() == 4) {
            // TOKEN|RID|MAC|WK
            provider.token = cleanTokenValue(parts[0]);
            provider.rid = trim(parts[1]);
            provider.mac = trim(parts[2]);
            provider.wk = trim(parts[3]);
        } else if (parts.size() >= 3) {
            // Masconon pipe_multi_column: fields in ANY order. Email by '@',
            // MAC by shape, RID the first 32-hex, WK the next 32-hex or NONE0,
            // token anything left that is long.
            for (const std::string& part : parts) {
                const std::string t = trim(part);
                if (t.empty()) continue;
                if (t.find('@') != std::string::npos && provider.name.empty()) {
                    provider.name = t;
                } else if (looksLikeMac(t) && provider.mac.empty()) {
                    provider.mac = t;
                } else if (isHex32(t) && provider.rid.empty()) {
                    provider.rid = t;
                } else if ((isHex32(t) || t == "NONE0") && provider.wk.empty()) {
                    provider.wk = t;
                } else if (looksLikeToken(t) && provider.token.empty()) {
                    provider.token = cleanTokenValue(t);
                }
            }
            if (provider.token.empty()) {
                return false;
            }
            if (provider.wk.empty()) {
                provider.wk = "NONE0";
            }
            provider.platform = suffixPlatform.empty()
                                    ? detectPlatform(provider.mac, provider.wk)
                                    : suffixPlatform;
        } else {
            return false;
        }
    } else {
        std::unordered_set<std::string> seen;
        for (const std::string& part : splitKeyed(text)) {
            const size_t colon = part.find(':');
            if (colon == std::string::npos) {
                continue;
            }
            std::string key = normalizeKey(std::string_view(part).substr(0, colon));
            const std::string value = trim(std::string_view(part).substr(colon + 1));
            if (key == "refreshtoken") {
                key = "token";
            }
            if (key == "platformid") {
                key = "platform";
            }
            if (key == "username" || key == "email" || key == "display" ||
                key == "secret" || key == "mail") {
                key = "name";
            }
            if (key != "token" && key != "rid" && key != "mac" && key != "wk" && key != "vid" &&
                key != "platform" && key != "name" && key != "cbits" && key != "playerage") {
                continue; // tolerate provider extensions
            }
            if (!seen.insert(key).second) {
                return false; // duplicate key is a malformed record
            }
            if (key == "token") {
                provider.token = value;
            } else if (key == "rid") {
                provider.rid = value;
            } else if (key == "mac") {
                provider.mac = value;
            } else if (key == "wk") {
                provider.wk = value;
            } else if (key == "vid" && safeText(value, 128)) {
                provider.vid = value;
            } else if (key == "platform" && safeText(value, 32)) {
                // An explicit `platform:` wins; a name value maps to its id, and
                // an empty one stays empty so the mobile default applies.
                const std::string named = normalizePlatformName(value);
                provider.platform = looksLikePlatformId(value)
                                        ? value
                                        : (!named.empty() ? named : value);
            } else if (key == "name" && safeText(value, 128)) {
                provider.name = value;
            } else if (key == "cbits" && safeText(value, 10)) {
                provider.cbits = value;
            } else if (key == "playerage" && safeText(value, 3)) {
                provider.playerAge = value;
            }
        }
        std::string_view raw = provider.token;
        const auto platform = takeColonPlatform(raw);
        if (provider.platform.empty()) provider.platform = platform;
        provider.token = cleanTokenValue(raw);
    }

    if (provider.token.empty() || provider.rid.size() != 32 || provider.mac.empty() ||
        !validWk(provider.wk)) {
        return false;
    }

    out.provider = std::move(provider);
    out.ltoken = out.provider.token;
    out.kind = BotCredentials::Kind::ProviderToken;
    return true;
}

std::string canonicalProviderRecord(const BotCredentials::ProviderToken& provider) {
    std::string out = "token:" + provider.token;
    out += "|rid:" + provider.rid;
    out += "|mac:" + provider.mac;
    out += "|wk:" + provider.wk;
    if (!provider.platform.empty()) {
        out += "|platform:" + provider.platform;
    }
    // vid survives so nothstore records (vid only on platform 1/2) round-trip
    // idempotently; name/cbits/playerAge are still dropped (see header).
    if (!provider.vid.empty()) {
        out += "|vid:" + provider.vid;
    }
    return out;
}

std::string tokenIdentity(std::string_view text) {
    BotCredentials creds;
    if (looksLikeProviderToken(text) && parseProviderToken(text, creds)) {
        return creds.provider.token;
    }
    return std::string(text);
}

namespace {
std::string shapeLabel(std::string_view text) {
    BotCredentials::ProviderToken compact;
    if (parseCompactColonRecord(text, compact)) {
        return "compact";
    }
    if (text.find("token:") != std::string_view::npos ||
        text.find("refreshToken:") != std::string_view::npos ||
        text.find("|rid:") != std::string_view::npos) {
        return "keyed";
    }
    size_t pipes = 0;
    for (const char ch : text) {
        if (ch == '|') ++pipes;
    }
    if (pipes >= 4) return "official";
    if (pipes == 3) return "positional-4";
    return "unknown";
}
} // namespace

bool normalizeProviderToken(BotCredentials& out, std::string* note) {
    // Already-parsed provider: emit from the struct (ltoken there is the bare
    // token, not the raw record, so re-parsing ltoken would fail).
    if (out.isProvider() && !out.provider.token.empty()) {
        const std::string canonical = canonicalProviderRecord(out.provider);
        const bool changed = out.ltoken != canonical;
        out.ltoken = canonical;
        if (note) {
            *note = changed ? "provider -> canonical" : "already canonical";
        }
        return true;
    }
    if (out.ltoken.empty()) {
        return false;
    }
    BotCredentials parsed;
    if (!parseProviderToken(out.ltoken, parsed)) {
        return false;
    }
    const std::string raw = out.ltoken;
    const std::string canonical = canonicalProviderRecord(parsed.provider);
    const bool changed = canonical != raw;
    parsed.ltoken = canonical;
    out = std::move(parsed);
    if (note) {
        *note = changed ? (shapeLabel(raw) + " -> canonical") : "already canonical";
    }
    return true;
}

std::vector<std::string> sellerPlatformAttempts(const std::string& recordPlatform) {
    std::vector<std::string> out;
    auto add = [&out](const std::string& value) {
        if (value.empty()) return;
        if (std::find(out.begin(), out.end(), value) == out.end()) out.push_back(value);
    };
    add(recordPlatform);
    for (const char* candidate : {"2,1,1", "0,1,1", "0", "3,1,1", "4", "1", "2"}) {
        add(candidate);
    }
    return out;
}

std::string providerRecordFromSaveDat(std::string_view blob) {
    const std::string token = refreshTokenFromSaveDat(blob);
    if (token.empty()) {
        return {};
    }
    // Keyed form rather than positional: a positional record's fifth field is a
    // platform id, and writing one here would pin every imported phone to the
    // same client. Leaving it out lets the mobile default in GrowtopiaConstants
    // apply, which is the identity an Android install really is.
    std::string record = "token:" + token;
    record += "|rid:" + game::generateRid();
    record += "|mac:" + game::randomMac();
    record += "|wk:NONE0";
    return record;
}

} // namespace zephyr::bot
