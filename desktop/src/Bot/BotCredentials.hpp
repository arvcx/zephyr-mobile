#pragma once

// The credentials a bot is started with, and the session it ends up with.
//
// These live apart from any login implementation on purpose. The game does not
// accept credentials on the game socket: the web handshake in
// `Game/Net/GrowtopiaLogin.hpp` turns a username and password into an ltoken,
// and only the ltoken is ever put on the wire (AGENTS.md 5.9). Keeping the
// types here means the connection layer can be described without naming which
// handshake produced them.

#include <cstdint>
#include <string>
#include <string_view>

namespace zephyr::bot {

enum class ClientPlatform : uint8_t { Auto, Windows, Android, Ios, MacOs };

[[nodiscard]] inline std::string_view clientPlatformId(ClientPlatform platform) {
    switch (platform) {
    case ClientPlatform::Windows: return "0,1,1";
    case ClientPlatform::Android: return "3,1,1";
    case ClientPlatform::Ios: return "1";
    case ClientPlatform::MacOs: return "2,1,1";
    case ClientPlatform::Auto: return {};
    }
    return {};
}

struct BotCredentials {
    std::string username;
    std::string password;
    /// Optional "host:port" override for the game server, for the case where
    /// you know better than the server_data handshake. Empty means "ask the
    /// handshake", which is what almost every session should do.
    std::string serverOverride;
    /// A pre-obtained ltoken, when the account was signed in through a browser
    /// (the Google flow) instead of the username/password web handshake. When
    /// this is set the web handshake is skipped entirely and the token goes
    /// straight onto the wire; server_data is still fetched, because the ENet
    /// socket needs a host and port and only the server reports them.
    ///
    /// It is kept apart from `password` on purpose: a browser sign-in produces a
    /// token and never sees the account password, so a bot driven this way has
    /// no password to leak.
    ///
    /// A *provider* record (`token:...|rid:...|mac:...|wk:...`) is stored in the
    /// same field, whole. `providerToken()` reports whether it is one; a provider
    /// token is a refresh token that must be validated through checktoken with
    /// the provider clientData before ENet will accept it (see `kind`).
    std::string ltoken;

    /// The device identity this bot presents, from its own `BotConfig`. Empty
    /// when the bot predates the field; the authenticator then mints one, which
    /// is what every login used to do.
    std::string rid;
    std::string mac;
    std::string wk;
    uint32_t protocolOverride = 0;
    ClientPlatform platform = ClientPlatform::Auto;

    /// How this session authenticates.
    enum class Kind {
        Credentials,   ///< username + password web handshake
        Ltoken,        ///< a bare ltoken already usable on the wire (Google flow)
        ProviderToken, ///< a provider record; refresh via checktoken first
    };
    Kind kind = Kind::Credentials;

    /// Provider record fields, filled when `kind == ProviderToken`.
    struct ProviderToken {
        std::string token;
        std::string rid;
        std::string mac;
        std::string wk;       ///< may be the literal "NONE0"
        std::string vid;
        std::string name;
        std::string platform; ///< platformID; empty means "use the mobile default"
        std::string cbits;
        std::string playerAge;
    } provider;

    [[nodiscard]] bool valid() const {
        return kind == Kind::ProviderToken
                   ? !provider.token.empty() && !provider.rid.empty()
                   : (!ltoken.empty() || (!username.empty() && !password.empty()));
    }
    /// True when this session should go straight to ENet from a token, with no
    /// password handshake. A provider token still refreshes first, but it never
    /// falls back to a password login, so it counts as token-only here.
    [[nodiscard]] bool tokenOnly() const {
        return kind != Kind::Credentials && !ltoken.empty();
    }
    [[nodiscard]] bool isProvider() const { return kind == Kind::ProviderToken; }

    /// The `platformID` the login greeting carries.
    ///
    /// A *provider* record is a save.dat token lifted from a phone: that account
    /// is mobile, and the measured pair is `GrowtopiaConstants::mobilePlatformIds`
    /// (`3,1,1`); a record that names its own platform wins, which is how an
    /// exported token keeps the identity it was issued under.
    ///
    /// A browser-obtained ltoken (the Google flow) is the **desktop** client the
    /// sign-in ran in, not a phone: the live 5.61 capture of a fresh Google
    /// account (2026-10-30) sent `platformID|0,1,1` and `deviceVersion|0` in the
    /// greeting and at the door. The same shape presented as `3,1,1` by a bot
    /// was `AUTO-BANNED BY SYSTEM` one second after spawn (live log 2026-10-30
    /// 20:01:01, `SilentOtter38`), so the desktop value is the captured one and
    /// the mobile triple must not be claimed by a browser token.
    ///
    /// A password session keeps the historical `2` it has always logged on with.
    [[nodiscard]] std::string greetingPlatformId(std::string_view mobilePlatformIds,
                                                 std::string_view webPlatformIds) const {
        if (kind == Kind::ProviderToken) {
            return provider.platform.empty() ? std::string(mobilePlatformIds) : provider.platform;
        }
        if (const auto platformId = clientPlatformId(platform); !platformId.empty()) {
            return std::string(platformId);
        }
        return std::string(kind == Kind::Ltoken ? webPlatformIds : "2");
    }

    /// The identity the *door* server must be told, in the redirect packet.
    ///
    /// A redirect is the same account arriving at another host, and the door
    /// applies the same account-type check the first host did, so the door must
    /// hear exactly what the greeting said.
    ///
    /// A provider record is mobile and names the build (`3,1,1` / `29`): six
    /// provider logins that reached four door hosts with `OnOverrideGDPRFromServer`
    /// + `OnSetRoleSkinsAndTitles` and no logon-accepted were arriving as the
    /// desktop pair (2026-10-27b). Everything else is a desktop client and sends
    /// the captured pair `0,1,1` / `0` — that is also what the retail 5.61 client
    /// sent at the door for the fresh Google account (2026-10-30).
    struct DoorIdentity {
        std::string platformId;
        std::string deviceVersion;
    };

    [[nodiscard]] DoorIdentity doorIdentity(std::string_view mobilePlatformIds,
                                            std::string_view mobileDeviceVersion,
                                            std::string_view desktopPlatformIds) const {
        if (kind == Kind::ProviderToken || platform != ClientPlatform::Auto) {
            const std::string platformId = greetingPlatformId(mobilePlatformIds, desktopPlatformIds);
            // The pair must be a real client: only the mobile triple (3,*) takes
            // the mobile device version. The seller exchange can stamp a desktop
            // claim (0,1,1 / 2,1,1), and pairing that with "29" invents a
            // chimera the retail client never sends (the door-refusal pattern
            // of 2026-10-27b); its device version is the desktop "0".
            const std::string version =
                (!platformId.empty() && platformId.front() == '3') ? std::string(mobileDeviceVersion)
                                                                  : std::string("0");
            return DoorIdentity{platformId, version};
        }
        return DoorIdentity{std::string(desktopPlatformIds), std::string("0")};
    }
};

/// What the connection ended up with. `token` is the ltoken.
struct Session {
    std::string username;
    std::string token;
    int32_t userId = 0;
    std::string serverHost;
    uint16_t serverPort = 0;
    uint64_t createdAtMs = 0;

    [[nodiscard]] bool valid() const { return !token.empty() && !serverHost.empty(); }
    [[nodiscard]] std::string describe() const;
};

} // namespace zephyr::bot
