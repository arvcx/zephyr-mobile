# Automatic client compatibility profiles

Default identity is protocol **228**, redirect protocol **228**, game version
**5.62**. Protocol 228 comes from the owner's December 1 retail greeting;
the [Growtopia team's 5.62 release announcement](https://steamcommunity.com/app/866020/allnews/)
corroborates the game version. Historical 227/5.61 capture and KLV tests retain
their explicit old inputs.

## Runtime behavior

`client.auto_update` defaults to true. Application startup verifies the last
cached signed profile without networking, then schedules a fresh check on the
existing task pool. Before login, all bots use the same `ClientIdentityUpdater`.
A successful response is reused for 15 minutes; failures are cached for one
minute. An explicit game update-required response permits an immediate forced
profile refresh, shared across the fleet with a 30-second forced-check cap.
This does not increment guessed protocol numbers or try multiple protocols.

The public endpoint is the configured license server's `/v1/client-profile`.
No licence code, account token, game credentials or shared cookie jar is sent.
The response uses the existing release RSA-SHA256 envelope and compiled manifest
public key. Unsigned, tampered, oversized, unsupported and rollback profiles
are refused. Each game session keeps one immutable identity snapshot for web
authentication, KLV, greeting and redirects. An active session is not rewritten
when another bot refreshes the profile.

The verified envelope is saved as `client.profile_cache` in config.json and
reverified on restart. A network failure preserves the last known identity.
Old saved protocol/version overrides below this build's baseline are raised
to that baseline while automatic updates are enabled. Set `client.auto_update`
to false to use explicit manual settings instead. Per-account compatibility
overrides and the existing seller-specific authentication path remain explicit.

## What the profile supports

The signed payload is a release-shaped object with a `client_identity` member:

```json
{
  "version": "5.62",
  "client_identity": {
    "schema": 1,
    "revision": 2026120101,
    "protocol": 228,
    "redirect_protocol": 228,
    "game_version": "5.62",
    "greeting_fields": { "adc": "1" }
  }
}
```

Schema 1 supports protocol numbers, game version and bounded additional text
greeting fields. `adc` is a separate field, not part of platformID. Greeting
extras cannot override authentication/device identity, and reject separators,
control characters and excessive keys/values. Profiles cannot downgrade the
accepted revision, protocol, redirect protocol or version; changing a profile
requires a new revision. Updates are merged atomically so a store-version
fallback cannot overwrite a newer protocol profile. The existing official
store lookup remains a bounded version-only fallback after update-required.

## Publication and limits

The VPS signs an operator-verified baseline. Set `ZEPHYR_CLIENT_PROFILE_FILE`
in the service environment to publish a validated JSON file instead; its content
is checked on requests and signatures are cached until the content changes.
Publish newly verified protocol/field information once on the server, using
a higher revision. Connected Zephyr installations retrieve it automatically.
Protocol numbers are not inferred from App Store version numbers.

A new binary packet layout, cryptographic algorithm, or unsupported schema
still needs implementation and a new Zephyr build. Profiles supply data for
supported encoders; they do not generate new decoder code or install arbitrary
remote code. The separate existing release checker does not automatically
replace the running executable.

## Source changes

- `Game/Net/ClientIdentityProfile.{hpp,cpp}`: validation and atomic adoption.
- `Game/Net/GrowtopiaLogin.{hpp,cpp}`: baseline and shared identity storage.
- `Core/ClientIdentityUpdater.{hpp,cpp}`: signed fetch/cache/persistence.
- `Core/Update.{hpp,cpp}`: reuse signed release parsing for profile payloads.
- `Core/Config.cpp`, `AppContext.{hpp,cpp}`, `Application.cpp`: defaults and startup.
- `Bot/BotManager.{hpp,cpp}`, `BotConnection.{hpp,cpp}`: login refresh and greeting fields.
- `tests/GameTests.cpp`, `ClientIdentityUpdaterTests.inc`: regression coverage.
- Backend: `internal/httpapi/client_profile.go` and tests, routing in `server.go`,
  generic payload signing in `internal/signing/signer.go` and tests.

No game account was logged in for qualification. Signed profile delivery and
the existing protocol serializers are verified separately from live gameplay.

## Verification — December 2, 2026 (UTC+8)

Debug x64 application builds. Six rebuilt suites passed: GameTests **455/0**,
UITests **74/0**, SmokeTests **69/0**, ProtocolTests **39/0**, CoreTests **50/0**,
LicenseTests **26/0** — **713 passed, 0 failed**. Ten new profile-parser tests
and seven updater tests cover field boundaries, signatures, tampering, rollback,
unknown schemas, offline restore, shared/forced checks, exceptions and reentry.
The final callback runs outside the version-probe mutex.

Backend `go test ./...`, `go vet ./...` and Linux amd64 cross-build succeeded.
The binary-only VPS deployment preserved the existing configuration and all
38 licence identities. Backup:
`/opt/zephyr-license/backups/20261201T163946-client-profile` (UTC filename).
Installed binary SHA256:
`b555645c0b86a3a1f851c03f7e32387f3b73b0a1f3d3ff2920e6f3dbe65e3e56`.
Public health and profile endpoints returned HTTP 200; the production envelope
was independently verified against Zephyr's compiled production public key.
It reports revision **2026120101**, protocol **228**, version **5.62**.
No customer activation or game login was used for these checks.
