#pragma once

// Parses the token records a seller / provider hands out.
//
// Shapes accepted (ports of docs/login-scriptlua: mascononstore / pandastore /
// nothstore / kaepstore parsers):
//
//   1. The official export:   CODE|TOKEN|MAC|RID|PLATFORM[|VID]
//      (the platform digits the official client uses: 0/1 = desktop, 2 = macOS,
//      4 = Android, and desktop may carry a `0,1,1` telemetry triple)
//   2. Positional (legacy):   TOKEN|RID|MAC|WK
//   3. Keyed:                 TOKEN:...|RID:...|MAC:...|WK:...|VID:...|...
//      (also `refreshToken:` as the token key, `platformID:`/`platform:`,
//      `name:`/`username:`/`email:`, `cbits:`, `playerAge:`; segments may be
//      separated by ';' instead of '|')
//   4. Compact seller export: [CODE|]MAC:RID:WK:TOKEN (wk optional: refreshed_v3
//      has no wk slot and falls back to NONE0; no suffix -> detect_platform)
//   5. Panda Format1:         EMAIL|TOKEN|MAC|RID|WK[|PLATFORM]
//      Panda Format2:         EMAIL|MAC:RID:WK:TOKEN[|PLATFORM]
//      Panda Format3:         EMAIL|MAC|RID|TOKEN[|PLATFORM]
//      (suffix is |0/|1/|2/|4 or |windows|ios|macos|android, always LAST)
//   6. Masconon pipe_multi_column: pipe fields in ANY order (email by '@',
//      MAC by shape, RID first 32-hex, WK next 32-hex or NONE0, token the rest)
//   7. Masconon colon_full:   email:mac1:...:mac6:rid:wk:token and the no-wk
//      variant (wk falls back to the valKey). Token-only shapes (EMAIL:TOKEN,
//      raw token) are NOT provider records: no device identity, so they stay
//      on the ltoken path.
//
// Every token passes through cleanTokenValue (?token= extraction, %2B/%2F/%3D
// decode, space->+, base64 re-pad for long tokens).
//
// `WK` is absent from the official export, so it defaults to the literal
// `NONE0`, which the server keeps as-is. It may also be `NONE0` in a positional
// record.
//
// The parse is deliberately permissive about unknown keys and ordering, and
// strict about the fields that matter: a record missing the token, or with an
// RID that is not 32 characters, is not a token — returning an error keeps a
// mistyped paste from becoming a bot that silently never logs in.

#include <string>
#include <string_view>
#include <vector>

#include "Bot/BotCredentials.hpp"

namespace zephyr::bot {

/// True when `text` looks unambiguously like a provider record rather than a
/// bare ltoken: it carries keyed fields, an official export, or the compact
/// seller format. The 4-part TOKEN|RID|MAC|WK shape is intentionally ambiguous
/// with a regular bundled ltoken and defaults to the ltoken login path.
[[nodiscard]] bool looksLikeProviderToken(std::string_view text);

/// Parses a provider record into `out.provider` and sets the kind/token fields.
/// Returns false (leaving `out` unchanged) when the text is not a usable record.
[[nodiscard]] bool parseProviderToken(std::string_view text, BotCredentials& out);

/// Canonical keyed form: `token:<token>|rid:<rid>|mac:<mac>|wk:<wk>[|platform:<platform>][|vid:<vid>]`.
/// Token first, no extra keys, platform omitted when empty. ponytail: name/
/// cbits/playerAge are dropped here; add them back only if a caller proves the
/// seller flow needs them (validateProviderToken does not read them). vid is
/// kept: nothstore records lose it otherwise and the round trip is not
/// idempotent.
[[nodiscard]] std::string canonicalProviderRecord(const BotCredentials::ProviderToken& provider);

/// The identity of a stored credential: the account's own token, with a provider
/// record reduced to the token it carries. Two records for one account (a bare
/// ltoken and a full MAC:RID:WK record) share an identity even though their text
/// differs, which is what makes a duplicate detectable across import shapes.
/// A text that is not a provider record is its own identity.
[[nodiscard]] std::string tokenIdentity(std::string_view text);

/// Parses any accepted shape in `out.ltoken` (or an already-parsed provider
/// struct) and rewrites `out.ltoken` to canonical form; idempotent.
/// Platform is preserved as parsed: compact "4" stays "4", official empty stays
/// empty (mobile default applies). Does NOT stamp "2,1,1" here — the seller
/// flow stamps that only after a successful exchange (validateProviderToken).
/// Returns false when not a provider record. `note` (optional) gets a shape
/// label like "compact -> canonical" / "already canonical" — never token bytes.
bool normalizeProviderToken(BotCredentials& out, std::string* note = nullptr);

/// Builds the provider record a phone's `save.dat` implies.
///
/// The file carries a refresh token and the account's own device identity is not
/// in it, so the record gets a freshly minted `rid`/`mac` and the literal `NONE0`
/// for `wk` — the value the server keeps for an install that has none. The
/// platform is left empty so the caller's default (the mobile triple) applies;
/// hardcoding one here would make every imported account claim the same device.
///
/// Returns an empty string when `blob` holds no refresh token, which is the only
/// failure worth distinguishing: a missing field means "this is not a save.dat",
/// not "the token was refused".
[[nodiscard]] std::string providerRecordFromSaveDat(std::string_view blob);

/// Platform claims the seller exchange tries, in order, deduplicated.
/// Record platform first (when non-empty), then the known store claims.
/// Pure so validateProviderToken and tests share one order.
[[nodiscard]] std::vector<std::string> sellerPlatformAttempts(const std::string& recordPlatform);

} // namespace zephyr::bot
