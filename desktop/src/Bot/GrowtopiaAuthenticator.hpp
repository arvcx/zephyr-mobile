#pragma once

// Performs the four web steps that turn a username and password into an ltoken.
//
// This is the network half of the login; the pure parts (the KLV, the response
// parsers) live in Game/Net/GrowtopiaLogin.hpp so they can be tested without a
// socket. Nothing here touches ImGui and nothing here blocks the frame loop:
// it is called from the bot's own thread during connect().
//
// Reference implementation: GrowNest, MIT licensed (Copyright (c) 2026
// GrowNest), src/net/{server_data,dashboard,login}.rs. The constants and the
// request shapes are transcribed from there; see AGENTS.md 5 for what has and
// has not been verified against a live capture.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "Core/Error.hpp"
#include "Bot/BotCredentials.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"
#include "Network/HttpClient.hpp"
#include "Network/Socks5.hpp"

namespace zephyr::bot {

/// Runs the handshake.
///
/// The steps are, in order:
///   1. POST server_data.php  -> server, port, login host, meta
///   2. POST the dashboard    -> the Growtopia entry URL
///   3. POST growid/validate  -> the ltoken
///   4. POST checktoken       -> a refreshed ltoken (optional; skipped when the
///                               token is already fresh, which is what the real
///                               client does on a first login)
///
/// The four steps share one HttpClient, so the session cookie the page fetch in
/// step 3 sets is carried into the form post of the same step. Without that the
/// server answers HTTP 419 and the login fails for a reason the response body
/// never mentions (F-02, PRD2 5.2).
///
/// `onStep` is called with a short progress line before each step, so a caller
/// can report where a slow login is rather than showing nothing for 20 seconds.
class GrowtopiaAuthenticator {
public:
    explicit GrowtopiaAuthenticator(game::GrowtopiaConstants constants = game::growtopiaConstants())
        : constants_(std::move(constants)) {}

    /// Country code sent in the login packets, e.g. "us".
    void setCountry(std::string country) { country_ = std::move(country); }
    [[nodiscard]] const std::string& country() const noexcept { return country_; }

    /// Routes every web request of this bot through a SOCKS5 proxy.
    ///
    /// This is the counterpart to the ENet proxy: a bot whose game traffic goes
    /// through a proxy but whose login traffic does not leaks the real IP to
    /// Ubisoft's web endpoints, which is the defect PRD2 5.3 records in
    /// GTBot-JS. A proxy that cannot be reached fails the login; it never falls
    /// back to a direct connection (F-24).
    void setProxy(net::Socks5Options options) { proxy_ = std::move(options); }
    void clearProxy() { proxy_.reset(); }
    void setIgnoreHostsFile(bool enabled) { ignoreHostsFile_ = enabled; }
    [[nodiscard]] bool hasProxy() const noexcept { return proxy_.has_value(); }

    // Only credential-free server discovery may use a different egress.
    using DiscoveryRoutes = std::vector<net::Socks5Options>;
    void setDiscoveryFallbacks(DiscoveryRoutes routes) {
        discoveryFallbacks_ = std::move(routes);
        discoveryFailover_ = true;
    }
    void setDiscoveryRouteSink(std::function<void(std::string)> sink) {
        discoveryRouteSink_ = std::move(sink);
    }
    [[nodiscard]] static bool discoveryTransportFailure(core::ErrorCode code) noexcept;

    using ProgressFn = std::function<void(const std::string&)>;
    void setProgress(ProgressFn fn) { progress_ = std::move(fn); }

    /// Runs steps 1 to 3 and returns the credentials for the ENet login.
    /// `error` distinguishes the two refusals that need different handling: a
    /// used-up account and a wrong password.
    core::Result<game::GameCredentials> authenticate(const std::string& username,
                                                     const std::string& password,
                                                     game::LoginFailure& error);

    /// Runs step 1 only. Useful on its own for "is the server up" checks and it
    /// is the one step that can be verified without credentials.
    core::Result<game::ServerData> fetchServerData(bool alternate = false);

    /// `fetchServerData` with the documented alternate host.
    ///
    /// The primary host answers an IP that has been bursting with 403 Access
    /// Denied from its CDN edge, and that is host-and-IP scoped: the alternate
    /// answers the same request from the same machine. Both callers that reach
    /// this from a session (the provider-token and ltoken paths) used to call the
    /// primary alone, so a browser bot failed where a password bot, which already
    /// had the fallback, would have logged in.
    core::Result<game::ServerData> fetchServerDataWithFallback();

    /// The sentence a two-host server_data failure produces: both host names,
    /// both reasons, and -- only when the handshake ran through a proxy and both
    /// hosts refused that exit -- the shadowban verdict. Pure (no sockets) so the
    /// message can be pinned by a test; `proxy` is "" for a direct session.
    [[nodiscard]] static std::string serverDataFailureReport(const std::string& primaryError,
                                                             const std::string& alternateError,
                                                             const std::string& proxy);

    /// The build the stores currently publish, read from the public listing.
    ///
    /// Only called after the game server demanded an update: a version probe is
    /// a request to someone else's server, and the login endpoints are the ones
    /// that rate limit. It goes through this bot's proxy like every other web
    /// step, so a client behind SOCKS5 does not leak its address to a CDN for a
    /// number.
    core::Result<std::string> fetchLatestGameVersion();

    /// Runs steps 1 and 2 and returns the three entry links the dashboard hides.
    /// Used by the Google sign-in, which needs the live Google URL rather than a
    /// hardcoded one: the server owns where browser sign-in begins, and a stale
    /// copy of it would navigate the user nowhere.
    core::Result<game::DashboardLinks> fetchDashboardLinks();

    /// Exchanges an existing ltoken for a fresh one (step 4). Returns the new
    /// token, or an error when the server will not renew it, in which case the
    /// caller has to fall back to a full re-login with the password.
    ///
    /// `refreshToken` builds the `clientData` from `rid_`, `mac_` and `wk_`. For
    /// the ltoken-only path those come from the token itself (`token|rid|mac|wk`)
    /// via `setIdentity`, because the server checks that the checktoken form
    /// carries the same identity the token was issued with. Without that, the
    /// form is built from freshly generated values and the refresh is refused.
    core::Result<std::string> refreshToken(const std::string& ltoken,
                                            const std::string& meta);

    /// Sets the session identity from an existing token before `refreshToken`,
    /// so the checktoken form echoes the values the token was issued with. A
    /// blank `wk` is filled with a random 32-hex value (the field is required but
    /// not, in practice, checked against the token).
    void setIdentity(std::string rid, std::string mac, std::string wk);

    /// Validates a *provider* token record through checktoken.
    ///
    /// A provider token is a refresh token, not a session token: sending it to
    /// ENet directly draws "Fail to login. Please try again in 30 seconds." It has
    /// to be exchanged through `/player/growid/checktoken` first. Two shapes
    /// exist (see 2026-11-05c in AGENTS.md): the seller/KaepStore flow claims the
    /// macOS client (platformID|2,1,1, MACOS64 UA, the md5-chain KLV over
    /// protocol 217) and answers a redirect whose JSON carries the 472-class
    /// game ltoken; the legacy shape posts the provider clientData and reads the
    /// JSON reply. On success the session ltoken is returned, the identity
    /// fields are set so the ENet redirect echoes them, and -- for the seller
    /// flow -- the record's `platform` is stamped `2,1,1` so the greeting and
    /// the door claim the client the token validated under.
    ///
    /// The `meta` must come from a live server_data fetch; a blank meta is
    /// refused by the endpoint (the seller flow fetches its own).
    core::Result<std::string> validateProviderToken(BotCredentials::ProviderToken& token,
                                                     const std::string& meta,
                                                     std::string& outAid);

    /// The per session identity these handshake steps generate. The `OnSendToServer`
    /// redirect has to echo the same `rid`, `mac`, `wk`, `hash` and `hash2` the
    /// dashboard and checktoken calls used, so they are exposed rather than kept
    /// private. The values are empty until `authenticate` or `refreshToken` has
    /// run at least once, which is why `hasIdentity()` exists.
    struct SessionIdentity {
        std::string rid;
        std::string mac;
        std::string wk;
        int32_t hash = 0;
        int32_t hash2 = 0;
        std::string country;
        /// server_data's meta, echoed in every login packet.
        std::string meta;
    };
    [[nodiscard]] bool hasIdentity() const noexcept { return !rid_.empty(); }
    [[nodiscard]] SessionIdentity identity() const {
        return SessionIdentity{rid_, mac_, wk_, hash_, hash2_, country_, meta_};
    }

private:
    /// One client for the whole handshake. It has to be one: the login page sets
    /// a session cookie in step 3 and the form post in the same step has to send
    /// it back, and a fresh client per request would drop it. The cookie jar
    /// therefore lives on the client, not on the authenticator.
    net::HttpClient makeClient() const;
    /// The `clientData` body the checktoken call expects. `hash` and `hash2`
    /// arrive as strings because that is how they are computed once and reused.
    std::string buildClientData(const std::string& rid, const std::string& hash,
                                const std::string& hash2) const;

    /// POSTs the KLV-signed dashboard and parses the entry links, retrying a soft
    /// limit the way the password login does. Shared by authenticate() and
    /// fetchDashboardLinks() so both send the identical request and answer a soft
    /// block the same way.
    core::Result<game::DashboardLinks> requestDashboard(const std::string& loginUrl,
                                                        const std::string& meta,
                                                        game::LoginFailure& failure);

    const game::GrowtopiaConstants constants_;
    std::string country_ = "us";
    ProgressFn progress_;
    std::optional<net::Socks5Options> proxy_;
    bool ignoreHostsFile_ = false;
    DiscoveryRoutes discoveryFallbacks_;
    std::function<void(std::string)> discoveryRouteSink_;
    bool discoveryFailover_ = false;
    /// server_data's meta, echoed in every login form.
    std::string meta_;
    /// Per session identity, generated once so the dashboard and the checktoken
    /// call agree with each other.
    std::string rid_;
    std::string mac_;
    std::string wk_;
    int32_t hash_ = 0;
    int32_t hash2_ = 0;
};

} // namespace zephyr::bot
