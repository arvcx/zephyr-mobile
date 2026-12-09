#pragma once

// The Growtopia web login handshake, as the real client performs it.
//
// Growtopia does not accept a bot that simply POSTs credentials to a game
// server. The client authenticates through four web endpoints before it ever
// opens the ENet connection, and the game server only sees the ltoken those
// four steps produce:
//
//   1. server_data.php  -> which server, which port, the login host, and `meta`
//   2. login/dashboard  -> a KLV-signed form; the reply hides the Growtopia
//                          entry URL behind a link the bot has to look for
//   3. growid/login     -> a CSRF token out of the page, then credentials in,
//                          which yields the ltoken itself
//   4. (optional) checktoken -> refresh an ltoken that has expired
//
// Every field and constant here is transcribed from the GrowNest client, which
// is MIT licensed (Copyright (c) 2026 GrowNest), cross-checked against the
// protocol notes in AGENTS.md 5. What is transcribed and what is inferred is
// called out at each function; nothing is guessed silently.
//
// This lives in the game layer rather than the UI, and the parsers are pure
// functions over a string, so the whole thing is covered by the engine tests
// without touching the network.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

#include "Core/Error.hpp"
#include "Core/Json.hpp"

namespace zephyr::game {

using core::JsonValue;
using core::Result;

/// Constants the game client sends. They are not secret and they are not
/// Startup defaults; signed compatibility profiles may update supported fields.
struct GrowtopiaConstants {
    /// Owner's December 1 retail greeting reports protocol 228.
    uint32_t protocol = 228;
    uint64_t compatibilityRevision = 0; // Local profile metadata, never transmitted.
    std::vector<std::pair<std::string,std::string>> greetingFields{{"adc","1"}};
    /// The client version string sent in the web requests.
    /// Bumped 5.59 -> 5.61 on 2026-10-24: 5.59 drew `action|set_url`
    /// "Download Latest Version" + `action|logon_fail`, and the store listings
    /// published 5.61 on 2026-10-21. When this goes stale again the client
    /// learns the current build itself (`parseLatestGameVersion`) instead of
    /// waiting for a rebuild -- but the default here is what a fresh install
    /// sends, so it has to be current.
    std::string gameVersion = "5.62";
    /// The build hash the dashboard form has to agree with.
    int32_t fhash = -716928004;
    /// The valKey query argument the login endpoints expect.
    std::string valKey = "40db4045f2d8c572efe8c4a060605726";
    /// The browser-shaped User-Agent the login page is fetched with.
    std::string browserUserAgent =
        "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko)";
    /// The Ubi services agent the game endpoints are fetched with.
    std::string servicesUserAgent = "UbiServices_SDK_2022.Release.9_PC64_ansi_static";

    // -- the identity fields both login packets carry ------------------------
    //
    // These were inline literals in two different functions, which is how the
    // redirect ended up sending a protocol the dashboard form did not.
    //
    // Captured live from the retail 5.61 client on 2026-10-30 (protocol 227):
    // both packets agree on protocol, fz, cbits, player_age and zf; the one
    // field the client changes between hops is GDPR (1 on the first door login,
    // 3 on a redirect). fz and zf are per-session telemetry rather than device
    // facts -- the 2026-10-20 capture saw fz 22086136 / zf 1796136472 against
    // this one's 23883768 / 1575712169 -- so the server does not validate
    // them; what matters is that every packet in one session carries the same
    // pair, which is why they live in one struct.

    /// Dashboard / checktoken form (`buildClientData`) and the first door login.
    int32_t webFz = 23883768;
    int32_t webCbits = 1024;
    int32_t webPlayerAge = 25;
    int32_t webGdpr = 1;
    int32_t webZf = 1575712169;
    std::string webPlatformIds = "0,1,1";

    /// Door redirect packet (`buildRedirectPacket`).
    ///
    /// protocol is the same 227 the dashboard sends: the 211 the pre-227
    /// references used is gone from the current client, and the door only
    /// accepts the identity that authenticated.
    ///
    /// Two redirect kinds exist and one value differs between them: the login
    /// door carries `GDPR|1` (the web value) while the world-entry redirect of
    /// the same captured session carried `GDPR|3`. `lmode` tells them apart (1
    /// vs 3), so both values are named instead of one constant misfiring on the
    /// other packet. `cbits` is **0** on the captured door login -- 1024 is the
    /// checktoken body's value, not the redirect's, and the door login that kept
    /// sending 1024 drew eight seconds of silence from the door host (live log
    /// 2026-10-30 20:56, wanstonks).
    uint32_t redirectProtocol = 228;
    int32_t redirectFz = 23883768;
    int32_t redirectCbits = 0;
    int32_t redirectPlayerAge = 25;
    int32_t redirectGdpr = 1;
    /// The value the world-entry redirect carries (`lmode|3`); the login door
    /// sends `redirectGdpr` instead.
    int32_t redirectWorldEntryGdpr = 3;
    int32_t redirectZf = 1575712169;
    std::string redirectPlatformIds = "0,1,1";

    /// The identity a provider/Android token presents, which is a different
    /// client from the one the two packets above describe.
    ///
    /// An account created through Google or Apple is registered as a *mobile*
    /// account, and the game server tells the two clients apart by this field.
    /// Measured on this project's own reference (lucifer-linux
    /// `lucifer/account.py`, 2026-09-29): `platformID|0,1,1` draws
    /// `eventName|102_PLAYER.AUTHENTICATION` + `Authentication_error|28` +
    /// `msg|UPDATE REQUIRED! ... GrowtopiaInstaller.exe`, while `3,1,1` draws
    /// `OnSendToServer` — i.e. the login was accepted. `deviceVersion` is the
    /// Android API level that travels with it (29 = Android 10).
    ///
    /// It is a separate pair of fields rather than a change to the two above
    /// on purpose: a GrowID/password bot must keep presenting the PC client it
    /// has always presented, and only a token that came from a mobile sign-in
    /// may claim to be one.
    std::string mobilePlatformIds = "3,1,1";
    std::string mobileDeviceVersion = "29";
};

/// The process-wide identity. A non-const handle exists only so startup can
/// apply config overrides once; nothing else may write to it, because every
/// caller reads the same object and a change mid-session would make two packets
/// disagree.
[[nodiscard]] GrowtopiaConstants growtopiaConstants();
void setGrowtopiaConstants(GrowtopiaConstants constants);

/// Overrides the constants from a JSON object, so a protocol change is a config
/// edit and not a rebuild. Only the keys present are touched; everything else
/// keeps its verified default. Returns the list of keys that were applied, so a
/// caller can log what it changed and a typo'd key is visible rather than
/// silently ignored.
Result<std::vector<std::string>> applyIdentityOverrides(GrowtopiaConstants& constants,
                                                        const JsonValue& value);

/// The same overrides as a flat JSON object, for a config file and for a remote
/// /v1/config response.
GrowtopiaConstants constantsFromJson(const JsonValue& value);

/// Growtopia's own string hash: rotate-left five over the bytes with a NUL
/// terminator, seeded with 0x55555555. Returns the value as a signed int32,
/// which is how it goes on the wire.
[[nodiscard]] int32_t growtopiaHash(std::string_view text);

/// The `klv` field: the four-salt SHA-256 scheme the retail client sends with
/// protocol 227, captured live on 2026-10-30. Only protocol, game version and
/// rid are inputs; the session's `hash` is not part of it. Returns 64
/// lowercase hex characters. The 32-character five-key MD5 chain used by the
/// pre-227 clients is not what the current server sees.
[[nodiscard]] std::string computeKlv(const std::string& gameVersion, const std::string& protocol,
                                     const std::string& rid);

/// A 32 character uppercase hex request id, derived from the wall clock in
/// nanoseconds. GrowNest uses the same source (MIT).
[[nodiscard]] std::string generateRid();

/// `n` random uppercase hex characters, from the system CSPRNG.
[[nodiscard]] std::string randomHex(size_t count);

/// A locally administered unicast MAC. The leading 02 keeps it clear of any
/// real vendor's OUI, which is what the client does too.
[[nodiscard]] std::string randomMac();

/// What server_data.php reports. Only the fields the login needs are kept; the
/// beta servers and the maintenance notice are parsed and discarded rather than
/// half implemented.
struct ServerData {
    std::string server;
    uint16_t port = 0;
    /// Host that serves steps 2 and 3, without a scheme.
    std::string loginUrl;
    /// Opaque string echoed back in every login packet.
    std::string meta;
    /// Present in bodies the host serves during normal operation too, so it is
    /// recorded and never used to gate a login. The real signal is the door's
    /// `action|log` text, classified by classifyGameServerRefusal.
    std::string maintenance;

    [[nodiscard]] bool usable() const noexcept { return !server.empty() && port != 0; }
};

/// Parses the pipe-delimited server_data body. The format is `key|value` per
/// line until `RTENDMARKERBS1001`; unknown keys are ignored so a server that
/// adds one does not break the parse. GrowNest's `ServerData::parse_from_response`
/// is the reference (MIT).
[[nodiscard]] core::Result<ServerData> parseServerData(const std::string& body);

/// The current Growtopia build, read out of a public store listing.
///
/// The store lookup answers JSON, and the version is a plain `"version":"5.61"`
/// key in it. Empty when the body carries no such key, so a listing that changes
/// shape reports "unknown" rather than a made up number.
///
/// This is the only public source of the current build, and it is a fact about
/// the game rather than about a proxy: the caller decides where the request goes.
[[nodiscard]] core::Result<std::string> parseLatestGameVersion(const std::string& body);

/// Pulls the CSRF token out of the login page HTML. GrowNest uses a CSS
/// selector on `input[name='_token']`; this is the same thing without a HTML
/// parser dependency, and it fails rather than guessing when the input is
/// absent.
[[nodiscard]] core::Result<std::string> extractCsrfToken(const std::string& html);

/// Reads the error the login page shows when a credential is refused. GrowNest
/// maps the two known messages to distinct outcomes; this returns the raw text
/// and lets the caller classify it.
[[nodiscard]] std::string extractLoginError(const std::string& html);

/// The ltoken carried by a validate reply's redirect.
///
/// Growtopia's login/validate answers 302 to
/// `/player/growid/login?token=<percent-encoded>` on success and to an HTML error
/// page on refusal. Reading the token out of the `Location` header is therefore the
/// only way to tell the two apart: the success body is a meta-refresh page, so a
/// check on the body sees neither.
///
/// Returns empty when there is no token, which is what a refusal looks like.
std::string tokenFromRedirectHeader(std::string_view location);

/// As above, from a whole response: the `Location` header, or the URL inside the
/// meta-refresh `content` of a body that is only a redirect target.
std::string tokenFromRedirect(std::string_view locationHeader, std::string_view body);

/// The three links the dashboard hides behind its option buttons. Only the
/// Growtopia one matters to a bot, but the others are read so a missing one is
/// distinguishable from a parse failure.
struct DashboardLinks {
    std::string apple;
    std::string google;
    std::string growtopia;

    [[nodiscard]] bool usable() const noexcept { return !growtopia.empty(); }
};

/// Finds the three option links in the dashboard HTML. GrowNest keys off the
/// `onclick` attribute containing `optionChose('<name>')`; the same rule is
/// applied here without a HTML parser.
[[nodiscard]] core::Result<DashboardLinks> parseDashboard(const std::string& html);

/// Builds the pipe-encoded form body the dashboard expects (`key|value` per
/// line, each terminated with a newline). Exposed so the exact bytes can be
/// asserted in a test rather than inferred.
[[nodiscard]] std::string buildPipeBody(const std::vector<std::pair<std::string, std::string>>& fields);

/// Builds the dashboard payload with the same session identity used by the
/// later checktoken and ENet redirect steps. The dashboard rejects a request
/// when its rid/mac/wk/hash do not describe the same client session.
[[nodiscard]] std::string buildDashboardBody(std::string_view rid, int32_t hash,
                                             std::string_view meta,
                                             std::string_view country,
                                             std::string_view mac,
                                             std::string_view wk,
                                             const GrowtopiaConstants& constants = growtopiaConstants());

/// Why a login attempt failed, kept distinct because the caller's response
/// differs: an exhausted account must stop, a typo should be retried.
enum class LoginFailure : uint8_t {
    None = 0,
    /// The account's daily attempts are used up. Retrying will not help.
    Exhausted,
    /// The username or password is wrong.
    WrongCredentials,
    /// The server is asking us to slow down: a soft block. Not fatal, but it
    /// must be answered by waiting `kRateLimitBackoffSeconds`, and by giving up
    /// on the account entirely once several have accumulated.
    RateLimited,
    /// Anything else the server said, or something unparseable.
    Other,
};

[[nodiscard]] constexpr bool isFatalLoginFailure(LoginFailure failure) noexcept {
    return failure == LoginFailure::Exhausted || failure == LoginFailure::WrongCredentials;
}

/// Classifies the login page's error text, matched case-insensitively.
///
/// The three refusals need three different responses from the caller, which is
/// why this is an enum rather than a bool. `Exhausted` and `WrongCredentials`
/// are fatal for the session; `RateLimited` is not a failure at all but a demand
/// to stop logging in for a while, and treating it as a generic error is what
/// turns a soft block into the 24 hour hard lock the server applies to accounts
/// that keep trying (F-02b, PRD2 5.2).
[[nodiscard]] LoginFailure classifyLoginError(const std::string& message);

/// A refusal the game server sends as an `action|log` / `action|logon_fail`
/// text during the ENet login (after the web steps succeeded). Mori reads the
/// same strings and waits a fixed, per-category time before retrying; matching
/// them is what keeps a soft block from turning into a hard lock, because the
/// server counts retries and does not forget one that arrives too soon.
struct LoginCooldown {
    /// A short machine token for the kind of hold, for the UI to colour and
    /// label. One of: "", "rate_limited", "two_factor", "maintenance",
    /// "server_overload", "too_many_logins", "banned", "wrong_credentials",
    /// "update_required", "proxy", "network".
    std::string kind;
    /// Seconds to wait before the next attempt. 0 means no special cooldown.
    uint32_t seconds = 0;
    /// The account must not be retried at all (wrong password, update required).
    bool stop = false;
    /// Short human reason, for the log and the UI.
    std::string reason;
    /// The server's own words, colour codes stripped, exactly as Growtopia sent
    /// them (`action|log\nmsg|<text>`). This is what the user has to read: "this
    /// account is currently banned. You will have to wait 59 days..." is
    /// actionable where a category label is not, and Growtopia's wording is the
    /// only place the unban duration and the reason appear. Empty when the
    /// refusal carried no message.
    std::string detail;
};

/// Classifies a game-server message. The categories and their waits mirror Mori
/// (bot/core.rs::logon_fail): 2FA/Advanced Account Protection is 120 s, a server
/// overload 30 s, "too many people logging in" 5 s, maintenance 600 s, and a
/// required update stops the bot.
[[nodiscard]] LoginCooldown classifyGameServerRefusal(const std::string& message);

/// How long the caller must wait after a soft block before trying again, in
/// seconds. Zero for every other outcome.
///
/// 60 s is not conservative padding, it is the value GTBot-JS arrived at by
/// getting itself soft-blocked with a shorter one (src/lib/bot_auth.js
/// `RATE_LIMIT_BACKOFF`, and its AGENTS.md warns against lowering it). Lowering
/// this trades a slower recovery for a hard-locked account.
constexpr uint32_t kRateLimitBackoffSeconds = 60;

/// Everything the four web steps produce, ready for the ENet login packet.
struct GameCredentials {
    /// The ltoken, which is what goes on the wire.
    std::string ltoken;
    /// server_data's meta field.
    std::string meta;
    /// The resolved game server.
    std::string server;
    uint16_t port = 0;

    [[nodiscard]] bool valid() const noexcept { return !ltoken.empty() && !server.empty() && port != 0; }
};

} // namespace zephyr::game
