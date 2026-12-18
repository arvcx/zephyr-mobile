# AGENTS.md

## 2026-12-18 (b) (mobile): iOS app rewritten in SwiftUI with real features; CI builds only the unsigned IPA

The owner installed the previous iOS shell and called it ugly with no features.
The UIKit shell (6 controllers) is replaced with a SwiftUI app of five tabs:

- **Bots** — vault CRUD (add/edit/delete, GrowID/ltoken, proxy route,
  Auto Collect + range 1–25, ignore gems/essences). Credentials stay in the
  encrypted `VaultStore` (same file format as Android; the `serverUrl`
  validation now accepts `http://` too, matching Android and the default
  `http://13.55.183.221` server).
- **Proxy** — SOCKS5 CRUD + a TCP reachability probe via `Network`
  (`ProxyTester`, 5 s timeout). Deleting a proxy clears bots that referenced it
  (otherwise the vault's own validation fails the next save).
- **Database** — bundled retail `items.dat` (v26, 16 304 records, 5.67 MB,
  copied from `android/app/src/main/assets/items.dat` into
  `ios/Resources/items.dat`) parsed on-device by `ItemCatalog` (same record
  layout as desktop `ItemDatabase.cpp`, cursor verified with a Python mirror);
  search by name substring or ID/prefix, capped at 200 rows.
- **Console** — in-memory app event log (`AppModel.appendLog`, 500 cap).
- **Settings** — live six themes (`AppModel.themeName` drives the palette and
  `.preferredColorScheme`; persisted in UserDefaults under `zephyr.ios.theme`),
  license activation via `URLSession` `POST {server}/v1/activate?discord_approval=request`
  with `{code, machine_id, client}` (`LicenseService`; machine id =
  SHA-256("ios.vendor_id=<keychain uuid>;|sylphie.machineid.v1") prefix 32 hex),
  payload details decoded from the stored envelope, sign out, about.
- `AppModel` is the single source of truth; every mutation persists through
  `VaultStore.shared` immediately.
- **App icon**: `ios/Resources/Assets.xcassets/AppIcon.appiconset/AppIcon-1024.png`
  (from `desktop/assets/Organic White Z Logo on Charcoal Circle.png`), Info.plist
  gets `CFBundleIconName`, `CFBundleDisplayName`, version 1.1.0 (2), and
  `NSAppTransportSecurity.NSAllowsArbitraryLoads` (the license server is plain
  HTTP).
- **xcodegen gotcha**: a top-level `resources:` list on the target is ignored;
  resources must be `sources:` entries with `buildPhase: resources`
  (`Resources/items.dat`, `Resources/Assets.xcassets`). The first CI build after
  the rewrite succeeded but shipped no `items.dat`/`Assets.car` until this was
  fixed — always inspect the IPA, not just the job colour.
- **CI is iOS-only now** (owner's request: no APK artifact from GitHub). The
  workflow is `Build iOS IPA` with one `ios` job on `macos-latest`, unsigned
  archive -> `Payload` zip -> artifact `zephyr-ios-unsigned`.
- Verified: run `50240680793` green; downloaded IPA contains
  `Payload/Zephyr.app/{Zephyr, items.dat, Assets.car, AppIcon*.png, Info.plist}`
  with the expected plist values. A fake-code POST to the live license server
  returned the expected `{"ok":false,"reason":"unknown","message":"..."}` shape.
  No device install this session (owner signs and installs).

## 2026-12-18 (mobile): iOS Swift build fixed, unsigned IPA artifact confirmed, compact Android/iOS shell

- **iOS CI was red for six runs**: `FleetViewController.swift` (3 classes) and
  `SettingsViewController.swift` declared `init(palette:)` without `override`
  (the superclass `PageViewController` has the designated `init(palette:)`),
  and `VaultStore.swift` called `AES.GCM.SealedBox(nonce:ciphertext:tag:)`
  without `try` (it throws). Fixed; `placeholder(page:palette:)` is a new
  initializer so it takes no `override`.
- **Unsigned IPA on GitHub**: `.github/workflows/build-mobile.yml` already
  builds the unsigned archive on `macos-latest` with `CODE_SIGNING_ALLOWED=NO`,
  zips `Payload/` and uploads the `zephyr-ios-unsigned` artifact on every push
  to `main` and on `workflow_dispatch`. It needs no repository secrets; sign
  it yourself (Sideloadly/Feather/AltStore/ESign/Xcode). README + ios/README
  now describe this path first.
- **Compact shell**: Android `MainActivity.kt` header/content padding and
  title size trimmed (content top 26→16, title 30→28), cards unified on the
  16dp radius (they were 18 in places) and tighter vertical padding; iOS shell
  gets the same 16pt radius / 16pt insets / 10pt stack spacing and 26pt title.
- Verified locally: `ANDROID_HOME=C:\android`, `JAVA_HOME` = JDK 17 from
  `C:\android\jdks\jdk-17.0.21.1+2` (JDK 25 on PATH fails Gradle's Kotlin
  22-vs-17 JVM-target check), `gradlew.bat --no-daemon :app:assembleDebug`
  BUILD SUCCESSFUL. Swift is verified by the CI macOS job only (no local Xcode).

## 2026-12-13 (mobile): background hardening, floating popup panel, GTPS server override on Android

Owner's requests: the app must keep running in the background, be popup-able
over Growtopia so the fleet can be monitored/controlled from the phone while
playing, and support GTPS (private server) login on Android and PC.

- **Background** (`BotForegroundService`): the FGS already existed. Hardened
  with a rolling partial WakeLock held only while a session is live (Doze
  throttles the tick thread even for FGS processes; the 2 s monitor re-acquires
  30 s slices), `START_STICKY`, and a live session count in the ongoing
  notification via the new `BotSessions.liveCount()`.
- **Popup** (new `OverlayService`): `TYPE_APPLICATION_OVERLAY` +
  `FLAG_NOT_FOCUSABLE` panel, draggable by its title, collapse/close in the
  header, bot rows with live status (mirrors `MainActivity.botStatusText`'s
  short form), tap a row for Connect/Stop (same worker + service-gate path as
  the activity) or Open app. Polls the vault on `LicenseRuntime.executor`
  every 2 s and rebuilds rows only when the signature changes. Toggled from
  the Bots screen card; missing permission routes to
  `ACTION_MANAGE_OVERLAY_PERMISSION`. Started from the foreground activity
  only — it does not relaunch itself after process death (v1 limit).
- **GTPS** (Android = PC behaviour): per-bot `serverOverride` now flows
  vault → bot form → JNI `nativeStart` → `BotConfig.serverOverride` →
  `BotConnection`'s existing endpoint override (retail handshake, then ENet
  to the override host:port; port 0 keeps the handshake's). The mobile
  `desktop/` snapshot already had all of the engine side. Not covered, same
  as Mori 2.1.0: per-bot protocol/game-version/fhash (Mori made those globally
  configurable via its `.cache/config.json` in `setup.rs`) and GTPS servers
  running their own dashboard/`server_data`. Those are the next pass.
- Verified by building both shapes on 2026-12-13: default
  `:app:assembleDebug` and `-PzephyrLoginProbe=true -PzephyrFullBotProbe=true`
  (the bridge relinked; `libzephyr_login_bridge.so` inside the APK), then
  runtime-checked on the x86_64 API 28 emulator over ADB: launch, overlay
  panel over the launcher (expand/collapse, bot rows), and — with the new
  `-PzephyrAbi=x86_64` probe build against vcpkg `x64-android` deps — the
  full bot engine path live (Connect reaches the license gate; the default
  build's "bot engine unavailable" is just the probe flags being off). No
  real account login was attempted.
- **License parity (2026-12-13)**: `restore()` now mirrors desktop — a
  locally verified envelope authorizes immediately, unreachable server =
  offline grace with a 7-day monotonic cutoff (lock without erasing),
  refusal = forget. The native heartbeat no longer deactivates on
  unreachable (coordinator owns the grace clock via an injected clock), and
  the server's refusal message flows native → `Failed.detail` → Settings UI
  (captured before `forget()`, which clears it). Coordinator self-test
  updated and passing; on the emulator the stored envelope restores into
  "Active; offline grace" and a fake code shows the server's own
  "that license code was not found (unknown)".
- **Google exchange, Console/Settings polish, Discord RPC (2026-12-13)**:
  `nativeExchangeGoogleRedirect` rewritten on the desktop-measured shapes —
  seller/macOS checktoken first, legacy shape second, then token candidates
  extracted from the login-choice HTML reply (the endpoint now answers HTML,
  not JSON, for the legacy claim), then the redirect token itself (engine
  refreshes it at login). Verified on the emulator: dashboard fetch opens
  the real Google account chooser; a simulated grow:// redirect exercises
  the fallback and the engine's HTML-reply refusal is legible in Console.
  Console rows collapse padded space runs and tint by severity; Jump is a
  floating pill. Settings gained a Discord Rich Presence card (bot-token
  gateway; token only in the encrypted vault) with live-count activity from
  the foreground service. Automation: Auto Buy Pack and Place & Break
  (grid picker + delay sliders) wired vault → JNI → live config/preset.
  Still blocked on an engine sync pass: Auto Wear and the PnB punch/place
  split (mobile `desktop/` snapshot predates both), plus the remaining
  automation cards (Dirt Farm, Factory, Geiger, Cook, Fish, Malady, Clear
  World, Spam, Ghost, Surgery) whose tasks already link but have no forms.

## 2026-11-28: Global Banwave Monitor (client side)

One telemetry collector per *process*, not per bot, plus a conservative
disconnect policy. Both are function-local-static singletons
(`TelemetryCollector::instance()`, `BanwaveConnectionManager::instance()`);
each carries a `ponytail:` note saying to move the instance into `AppContext`
if a second consumer ever needs it.

What the client sends, and what it deliberately never sends:

- `GET/POST` go to the **license server**, not a new service. Telemetry is
  `POST /v1/telemetry` authenticated by the licence `code` + `machine_id`
  (`Store.AuthorizeTelemetry` checks active/unexpired/`AllowsMachine` and
  writes **no** licence row). The status the UI reads is `GET /v1/monitor/status`
  (public, 20/min, no auth).
- `src/Bot/TelemetryCollector.{hpp,cpp}`: async worker on the task pool, bounded
  `kMaxQueuedEvents` queue, local suspension-text dedupe, batched flush every
  10 s, status poll every 15 s, 8 s timeout. It owns its own `net::HttpClient`
  so it never touches the shared cookie jar. A failed flush re-marks its samples
  and events dirty and retries. Producers (`noteOnlineCount`, `noteSuspension`,
  `noteBotState`) only enqueue POD under one mutex.
- The wire body is `{code, machine_id, client_id, sent_at, samples[], events[],
  bots[]}`. `client_id` is 32 hex chars from `std::random_device`, generated on
  first enable and persisted. It is **not** derived from any device signal —
  a stable-across-reinstall id is the fingerprint the PRD forbids. No password,
  no ltoken, no proxy credential, no raw packet ever enters the body.

`parseGlobalOnlineCount` reads the count off the two verified server lines and
is pinned by `Monitor.parsesTheGlobalOnlineCountFromTheVerifiedServerLines`:

```
World NAME entered.  There are 0 other people here, 80,337 online.
Where would you like to go? (80,603 online)
```

The count is the run of digits and commas immediately before the **last**
`" online"`, so the first form's `"0 other people here"` is never picked, and
commas are stripped rather than read as digits.

Thresholds are stored as plain **fractions in 0.00–0.60** (`monitor.*_threshold`),
never percentages: 0.60 is a 0.60 % player drop and never 60 %. The Settings
slider is bounded to that range with a 0.01 snap on edit and a `%.2f%%` display,
and a round trip through `config.json` is pinned by
`Monitor.thresholdsAreFractionsAndSurviveARestart`. Settings live in a *section
of the existing Settings page* (`UIManager::drawSettings`), not a new page.

`src/Bot/BanwaveConnectionManager.{hpp,cpp}` is the protective policy, and every
guarantee is asymmetric on purpose:

- It only ever touches bots **it** stopped (`stoppedByMonitor_`).
- A trip needs `status.ok && dropAvailable && drop >= max && isTripState(state)`;
  `isTripState` is `SUSPECTED_BANWAVE`/`ELEVATED_ACTIVITY` only. An unavailable
  endpoint (`SERVER_UNAVAILABLE`, `MONITORING_UNAVAILABLE`, `MAINTENANCE`,
  `INSUFFICIENT_DATA`) **never** trips and **never** counts as a recovery —
  that pair is `isRecoverySignal`, pinned by
  `Monitor.anUnavailableBackendNeverTripsNorCountsAsARecovery`.
- A suspended account (`BotState::Banned` or `loginHoldKind == "banned"`) is
  never stopped-and-held twice over and never started, even by the manual
  Resume (`resumeAll` skips suspended ids).
- A bot that comes back **online while a trip is in force** can only be one the
  user restarted by hand, so it is remembered in `optedOut_` and left alone
  until the trip clears. Without this the trip loop re-stopped a bot the user
  had just started on the very next tick — a second, less predictable autostart.
- `RECOVERING` or a fresh valid drop `<= min` after the cooldown releases the
  fleet. Turning the monitor off clears the arm set; it is not a resume.

Driver: `Application::updateBanwaveMonitor()` runs each frame after the licence
heartbeat. It parses the `monitor.*` keys into `MonitorConfig`, refreshes the
licence code / machine id / server URL on a 30 s cadence (so a redeem or a
server override is picked up without per-frame secrets I/O), feeds per-bot state
from `BotManager::snapshots()`, then ticks the collector and the manager.

The Settings section also shows **Online Clients** (distinct fresh client
instances across every version, so one instance with a hundred bots counts once)
and **Last Ban Rate** (`last_ban_rate`/`last_ban_at`, kept across outages and
restarts). Thresholds slide 0.00–100.00 with 0.01 snaps; a value is a percentage,
so 100 is a full drop, not 1.0. The backend exposes the same two numbers at
`GET /v1/monitor/status` and the Discord bot renders them with `/monitor`
(snapshot) and `/monitorpanel` (live, 10 s refresh, resumed after a restart).

**Official-site cross-check** (asked for as "if no client is on, compare with
real Growtopia's website online count and whether the server is up or in
maintenance, scrape https://growtopiagame.com/"). The backend scrapes the public
page `https://growtopiagame.com/detail` every 60 s (`monitor.official_url`,
`official_interval_seconds`, `official_fallback_url`; see
`luminous-license-server/go-server/internal/monitor/official.go`). The site
renders "Server is down for maintenance!" when `online_user <= 0`, so **0 is
the maintenance signal**. Status adds `official_status` (`up` | `maintenance` |
`unknown`), `official_players`, `official_fresh`, `official_source`,
`official_checked_at`. **Reference only: it never feeds `player_drop_percent`,
which stays a median of fresh client telemetry; `MONITORING_UNAVAILABLE`
(no sensor) is kept distinct from `SERVER_UNAVAILABLE` (the game is down).**
With no sensors at all, a fresh `maintenance` reading is evidence of an outage;
a fresh `up` reading keeps the no-telemetry state (`MONITORING_UNAVAILABLE` on a
cold start, `INSUFFICIENT_DATA` once any telemetry has been seen) but adds the
real number.
A failed/stale reading keeps the last known value and is marked not fresh, never
read as maintenance. The production VPS receives **403 from
growtopiagame.com for every user agent**, so when the direct scrape fails the
backend falls back to the already-integrated **NorthGems**
`https://northgems.net/api/online` (UA `Zephyr-License-Bot/1.0`, Cloudflare),
which reports `detail.src = "growtopia-official"`, rejects its own `stale`
readings and any non-official source; `official_source` says which answered.
Client `TelemetryCollector::parseMonitorStatus` parses the fields; Settings
adds **Players Online (Zephyr)** and **Official Site (growtopiagame.com)**
rows; Discord `monitorEmbed` adds **Official Site**; webhook
`[Server] Unavailable` / `[Monitor] Insufficient telemetry` append
`(official site: maintenance)` / `(official site: N online)` when fresh.
Pinned by `monitor.official_test.go`, `TestOfficial*`, `TestClientWithoutSamples*`
and `Monitor.parsesTheOfficialSiteReferenceFromTheStatusReply`. A client that
reports connection state but no player sample is `INSUFFICIENT_DATA`, not an
outage; only a fresh sample of zero is `SERVER_UNAVAILABLE`.

Debug x64, 2026-11-28 final: the Release solution builds
(`build-vs\x64\Release\Zephyr.exe`, ~16.06 MB; the post-build signing step warns
`ARVC_PFX_PASSWORD not set`, which is not a build break), and the six suites are
**583 passed, 0 failed** - UITests 66/0, GameTests 336/0, ProtocolTests 39/0,
SmokeTests 66/0, CoreTests 50/0, LicenseTests 26/0. The three earlier
collect-range failures are gone: `kMaxCollectRangeTiles` is back to the
committed 25 and `BotAPI.cpp` formats its `1..N` refusal from that constant
instead of a hardcoded `1..5`. Backend (Go) on the same day: `gofmt` clean,
`go vet ./...` clean, `go test ./...` all ok, `go build` EXIT 0. The backend is
deployed on the existing VPS (`zephyr-license.service`, binary sha256
`7af17d58...b8242c`, webhook URL only in `/etc/sylphie-license.env` 0600); health,
monitor status, a refused telemetry POST, a 204 webhook POST and the intact
31-license `licenses.json` were verified after restart, and the official-site
cross-check (`official_*`, `official_source=northgems.net`) was verified live.
Rollback copies are in `/opt/zephyr-license/backups/20261128-050743` and
`/opt/zephyr-license/backups/zephyr-license.20261128-061528`. No live game
session was run; see `BW-MONITOR-REPORT.md` section 4.

## 2026-11-15: the AutoCollect switch is a standing order

The switch only saved `auto_farm.autoCollect`; nothing acted on it, so
collection ran inside the AutoFarm composite or when the user pressed
Collect. `Bot::tick` now keeps a standalone "auto-collect" task alive exactly
while the switch is on: on + in world + no farm task running ("auto-farm" /
"farm rotation" bring their own collector) => enqueue; off => cancel the task
the hook started. `Bot::autoCollectArmed_` marks hook-started tasks so the
Collect button's manual one-shot is not cancelled when the switch is off. No
UI change: the switch already saved config, and the hook covers toggle-while-
offline, restart, and Lua / bots.json writers of the same key. Pinned by
`AutoCollect.theSwitchStartsAndStopsTheCollectorWithoutTheButton`; the
`CollectingBot` fixture gained a `startPaused` ctor arg because a paused bot's
tick returns before the automation block.

Debug x64, 2026-11-15: GameTests 278, UITests 46, SmokeTests 60, CoreTests 48,
ProtocolTests 33, LicenseTests 25 -- 0 failed in each. The solution builds.
No live game session was run.

## 2026-11-15: world load replaces the population; player feet are the anchor

Two renderer/entry fixes from the owner's live report:

- `Bot::loadWorldData` now clears `players_` after a successful parse. A warp
  replaced the tiles but kept the old world's players, so whoever stood in the
  previous world kept being drawn ("player rusteu masih ada di world"). The
  local player comes back with its own OnSpawn, which arrives after the map
  data. The DirtFarm survey test set its local player before the second
  `loadWorldData` and therefore relied on the stale entry; it now re-registers
  the local player the way a real session does. Pinned by
  `Bot.enteringANewWorldDropsTheOldOnePlayers`.
- `WorldCanvas::drawCharacter` anchored the sprite one tile too low
  (`worldY/32 + 1`). `moveTo` sends `tile*32 + 2` for y (capture 2026-10-18),
  so `worldY` is the feet pixel; the anchor is now the feet pixel itself. The
  legs were drawn inside the block below.

Debug x64, 2026-11-15: GameTests 279, UITests 46, SmokeTests 60, CoreTests 48,
ProtocolTests 33, LicenseTests 25 -- 0 failed in each. No live game session
was run.

## 2026-11-15: collection walks beyond its pickup reach

AutoCollect now walks to eligible drops beyond `CollectProfile::range`, then
collects after arrival; `range` is pickup reach, not a selection boundary. A
paced walk retains `AutoCollectTask::walkingUid_`, so another drop cannot take
over between steps. The live item blacklist is persisted as
`auto_farm.collect_blacklist` in `bots.json` and rebuilt into the active
profile by `collectProfileFrom`. Performance mode's CPU colours sample decoded
RTTEX pixels (alpha-weighted RGB, alpha >= 128), not flat item ids; layered
avatar clothing keeps its verified rectangles, while slot-7 hair composition
and the complete layer order remain unverified.

Debug x64, 2026-11-15: GameTests 277 passed, UITests 46 passed, 0 failed in
both; the solution builds. No live game session was run.

## 2026-11-15: Google sign-in falls back to a spawned Chromium when WebView2 is absent

WebView2 is optional on Windows Server VPSen, so the Google pane dead-ended
there. Added a Chromium/CDP fallback that mirrors the WebView2 pane:

- New `SignInBackend` interface; `GoogleSignIn` (WebView2 pane) and
  `BrowserSignIn` (spawned Chromium + CDP) both implement it.
- `ensureSignIn()` picks WebView2 when the Runtime is present, the Chromium
  fallback otherwise; `ZEPHYR_CHROMIUM_PATH` overrides the search exclusively.
- Shared scripts/helpers in `SignInScripts.hpp` so both transports can't drift.
- Minimal RFC 6455 WebSocket client (`CdpWebSocket`) for CDP over loopback:
  masked client frames, ping→pong, continuation assembly.
- ltoken lifted via `Network.getCookies` on CDP — same token as the CookieManager
  path.
- Wired into `BotsPanel` via `ensureSignIn()` / `signInBackend_` /
  `signInStatus_`; old `googleSignIn_`/`googleStatus_` renamed.

Pinned by `CdpWebSocket.*` and `BrowserSignIn.unknownBrowserFailsFast` in
`tests/UITests.cpp`.

Debug x64, 2026-11-15: GameTests 279, UITests 50, SmokeTests 60, CoreTests 48,
ProtocolTests 33, LicenseTests 25 -- 0 failed in each. The solution builds.
No live game session was run.

## 2026-11-14: six theme presets, and the file that had to be rewritten

The REWORKUI.md theme system landed. Six presets (Dark, Light, Blue, Red,
Purple, Green), a theme selector in Settings, runtime switching and
persistence. What is worth knowing before touching any of it is that
**`src/UI/UITheme.cpp` was replaced rather than extended**, and the
replacement took the token functions and the palette API with it:

- `UITheme.hpp` had `TextStyleScope`, `space()`, `textSize()`,
  `rowHeightToken()`, `toolbarRowHeight()`, `headerHeight()`,
  `statusBarHeight()`, `baseFontSize()`, `colorFromHex()` and the `Palette`
  struct with `palette()` -- **38 call sites across the UI used them**. The
  new file declared `ThemePalette` (an `ImVec4` struct) and a `ThemePreset`
  enum and nothing else, so the whole UI layer failed to compile. The file
  now has both: the six presets *and* the tokens.
- `ImVec4` in this vendored ImGui has **no `operator[]`**. `p.error[0]` is
  not a compile error in some compilers and is one in MSVC; the member form
  is `p.error.x`. Every `rgba()`/`mix()`/`toU32()` helper took a
  `const float*` and now takes an `ImVec4`. A weather tint is an sRGB triple
  and is not a theme colour, so it has its own `rgbToU32()`.
- **`appearance.accent` is gone from the schema.** REWORKUI.md 4 forbids
  user-editable theme colours, and the key's own default (`#D4D4DA`) would
  have overridden the accent of all six presets -- the themes would have
  differed only in their background. The preset is the only source of the
  colours now; `applyTheme()` resolves the palette from the preset rather
  than trusting a copy held elsewhere.
- The label on a primary (accent-filled) button is a token, `accentInk`,
  because the Light theme's background is near-white: white-on-blue is
  3.7:1 and the near-black the other themes use is 5.1:1 on the same blue.
  The button used to take its ink from `p.background`, which is the wrong
  colour on the Light theme.
- `validateContrast()` checks the real pairs: primary and secondary text on
  the background, muted text at 3:1, `accentInk` on the accent, the accent on
  the background, and the three status hues on the surface. It does **not**
  check the border: a 1px divider at 3:1 against the background is the WCAG
  rule for a *control*, and the shipped graphite theme's border is 1.38:1.
  A palette edit that drops a theme below the minimum fails the test suite
  rather than shipping.
- `themePresetSelector()` is a component of its own
  (`src/UI/Components/ThemeSelector.{hpp,cpp}`), not a block inside the
  Settings page: the same grid has to look and behave identically wherever it
  is drawn, and a widget that only exists inside one page cannot be tested on
  its own. Its cell rectangles come back to the caller, because a test that
  recomputes the layout is a second copy of it, and a second copy drifts.
- **A zero-height `InvisibleButton` is not clickable.** The selector's swatch
  is drawn 22px tall by the draw list while the button was 0px tall, so the
  thing the user could see was not the thing the user could click. The test
  that drives the widget caught it; the button is now the cell's height.
- `applyTheme()` caches ImGui's base style **per context**
  (`g_baseContext`): the test suite creates and destroys a context per case,
  and a base style captured from a destroyed context is a copy of freed
  memory.

Measured on this machine, 2026-11-14: Debug and Release both build, and the
six suites are **458 passed, 0 failed** (UITests 34, GameTests 258,
ProtocolTests 33, SmokeTests 60, CoreTests 48, LicenseTests 25). The app
runs 162 frames and shuts down with exit code 0 and no `imgui-error`, and the
theme survives a restart: `appearance.theme_preset` in the settings file
beside the executable is the whole persistence mechanism, and the startup log
names the theme it opened in.

## 2026-11-14: a malady preset could run in the wrong world

`MaladyTask::start()` compared the world's name with the configured one with
`std::equal(world.begin(), world.end(), settings_.world.begin(), cmp)` --
which compares only as many characters as the **world** name has. A preset
configured for `STARTX` therefore matched a bot standing in `START`, and the
cure routine ran in the wrong world. The names are now compared at equal
length, case-insensitively, the way `update()` already did it. Pinned by
`MaladyTask.refusesToRunInAWorldItWasNotConfiguredFor`.

Auto Malady and Auto Place & Break are otherwise as they were: **5 of the 11
maladies are implemented** (the other six are refused by `start()` with
"this malady has no verified activity yet", and the card's Start button is
disabled for them), and PnB's budget is spent by the hits that landed rather
than by the punches that were sent.

## 2026-11-11: release-only protection pipeline

The owner asked for the release to be protected the way a competitor's binary
is (packed, strings unreadable). What the tree already does is worth knowing
first: `Directory.Build.props` hardens **Release** with /GL + /LTCG,
/OPT:REF + /OPT:ICF, /Brepro, no PDB, CFG, ASLR + high-entropy VA and
/GS + /sdl, and it deliberately **refuses a packer** (a packed image unpacks
itself in memory for anyone who asks, and it breaks Authenticode).

- `tools/leak-report.js` counts what a binary gives away: the strings that
  name a feature, a Lua API, a protocol literal, the proxy or the licence
  system, plus the build tree path in the PE debug record. Measured on the
  Debug exe: **118** feature strings of 58 289. That count is the number that
  matters — packing the code hides nothing while the product's shape is
  written in plain text inside the image.
- `tools/protect-release.ps1` is the release-only pipeline: the report, then
  an optional external protector (`ZEPHYR_PROTECTOR` = the path to
  VMProtect_Con.exe or similar), then **re-signing the protected output**
  (the protector rewrites the image, so the signature has to go on the
  protected file or the shipped binary is unsigned), then the report again.
  Both stages are opt-in and neither touches the engine code.

The part that actually removes the feature map is now done, and it is a
source-level change as this file said it would be:

- `tools/encrypt-literals.js` rewrites the string literals of a **copy** of
  `src/` into encrypted blobs, and `src/Core/EncryptedString.hpp` decodes them
  at runtime into a per-literal **static** string. The git tree keeps the
  plain literals, so the sources stay readable; `Debug` and `Release` never
  see the copy; the protected build compiles it through the new
  `ZephyrSourceRoot` property. The whole program is compiled from the copy,
  which is what makes a literal that lives in a header encrypted in every
  translation unit that uses it.
- The decoder decodes into a static string and not into a stack buffer on
  purpose: the obfuscator's own string pass decrypts into a **per-call stack
  buffer**, so a `const char*` that outlives the call dangles (measured: a
  literal returned across a translation-unit boundary comes back as
  `literal-0d<3 garbage bytes>`), and a literal read during static
  initialisation is never decoded at all. Its default cipher does not decode
  on the prebuilt Windows toolchain either (`cipher=aes` does). Reported
  upstream: und3ath/xollvm#39.
- What is left of the obfuscator is the **control-flow** protection of six
  sensitive functions (licence, integrity, protocol, presets, place-and-break,
  farming), compiled by clang-cl + xollvm and substituted into the library.
- `tools/leak-report.js` reads the RSDS record of the PE debug directory
  instead of grepping for a `.pdb` path: the old check matched the vendored
  OpenSSL's compiler command line, which is not a path to this project's build
  tree.

Measured on this machine: the MSVC `Release` build gives away **111** feature
strings, the protected build **13**, and the build tree path is in neither.

## 2026-11-10 (d): the place-and-break grid is 5x5

The owner's request: the tile picker on the Farm tab was 3x3, and the bot
should be able to farm two tiles away in any direction, so the grid is now
**5x5** with the bot in the middle.

- The mask is 25 bits, `row * 5 + col`, so `BotConfig::placeBreakMask` is a
  `uint32_t` now (`kPlaceBreakMaskBits` = 0x1FFFFFF). The bot's own tile is bit
  12 and is **never** a cell: nothing can be built there, so the task skips it
  and the picker refuses it.
- **The bit numbers moved, so the old masks had to move with them.** The old
  bit 0 was the tile directly above the bot; on the 5x5 grid that tile is bit
  6. A `bots.json` written before this carries no version, and the loader
  moves its mask over bit by bit (`migratePlaceBreakMask3x3`) and writes
  `place_break_mask_version: 1`. Without that the bot would quietly farm a
  different row than the one its owner picked.
- The three tiles directly above the bot are bits 6, 7 and 8 (row 1), and that
  is the default when nothing is picked.
- The card reads as one block now: "Tiles", the centred grid, the count under
  it, then the block picker. The count used to sit at the far right of a wide
  card, which read as a caption for the card rather than for the grid.

Pinned by `PlaceBreak.anOldThreeByThreeMaskMovesOntoTheFiveByFiveGrid` and
`PlaceBreak.theTopRowIsTheThreeTilesDirectlyAboveTheBot`.

## 2026-11-10 (c): the Lua API answered properties with functions

The owner's scripts kept dying with `attempt to perform arithmetic on a
function value (field 'x')` and `attempt to compare function with number`.
The cause is in the object model: **a bot object answers both methods and
properties, and the methods table was consulted first** — so `bot.x`, `bot.y`,
`bot.name` and `bot.ping` handed the script the *function* instead of the
value. The same defect was on the world object (`world.name`, `world.width`,
`world.height`, `world.version`).

**A property wins over a method of the same name.** The reference clients push
these as plain fields (`SylphieJS/engine/lua/LuaAPI.js` sets `x`, `y`,
`netid`, `name` as values), and the method spellings (`bot:getX()`,
`bot:getY()`, `bot:getPing()`) still answer. The bot object's index is
`botIndex`, the world's is `worldIndex`, and each answers its properties first
and its methods second.

The global **`bot`** is new: the same object `getBot()` hands out, for the
scripts that use it directly. It is a proxy table, not a copy, because the bot
a script is bound to can change while the script runs; a script with no bot
bound reads `nil` from it instead of dying on the proxy.

Pinned by `BotApi.botPropertiesAreValuesAndTheGlobalBotIsTheBoundOne`.

## 2026-11-10 (b): two live bugs found and fixed

- **Place & Break never broke the block it placed.** The live log said
  `leaving tile 32,22 alone: its block would not break after the punch budget
  ran out (health 6)`: eighteen punches went out and only two landed. The
  cause is in `items.dat`: the word AGENTS.md §5.2 calls ambiguous
  (`dropChanceOrHitReset`, "drop chance" in GrowNest, "hit reset time" in
  GTPS) is a **hit reset in seconds**. The real file settles it — the values
  are 0, 1, 2, 3, 4, 5, 6, 8, 10, 15 and nothing above, which is not a
  percentage distribution. Dirt (item 2) is **8**, and 8 942 items share the
  value 2. A block the bot just placed is protected by the server for that
  long, and **a punch inside the window is dropped without a word** — no
  damage packet, no refusal, nothing to tell the client the punch was
  wasted. The task spent its budget on punches that never hit anything and
  gave up on a block that was never broken.
  The fix spends the budget on **hits that landed** (the only honest answer:
  the tile's health moves when the damage packet arrives) and waits between
  punches for the gap the server actually took between two hits, measured
  rather than guessed from the item file — the unit of that field has never
  been read off a capture, so the client learns it from the server's answers.
  A punch the server never answers is a **refusal**: the tile is left alone
  after a few of them, and a tile that is merely waiting is not "finished"
  (that was the second half of the failure: the loop reported itself done
  while the block was only inside its hit reset). Pinned by
  `PlaceBreak.aPunchTheServerDropsDoesNotSpendTheBudget`.
- **A "ghost block": the client drew no block where the world had one.** The
  renderer guarded its sprite branch on `rect.x != 0 || rect.y != 0`, and the
  atlas cell **(0,0) is a real cell**: Cave Dirt (3564), Coral (832) and
  Adventure Rope Piton (4700) all keep their art there, so those blocks were
  never drawn — the world knew about them and the screen showed nothing. The
  test is now the item, not the coordinates, and `SpriteRect` says so itself:
  **`size == 0` means "no sprite"**, because the coordinates cannot. Pinned
  by `SpriteAtlas.anItemWhoseArtIsInTheTopLeftCellStillHasASprite`.
  The same guard was in `tools/worldview`'s counter, and the tool itself did
  not compile any more (`WorldCanvasState::blocksOnly` was renamed to
  `flatBlocks`); both are fixed.

## 2026-11-10: Random Reconnect, Auto Malady, Factory, proxy failover, UI rework

Codex wrote these; the tree was uncommitted when this block was written. Read
this before touching any of it.

- **Random Reconnect** (`BotConfig::autoReconnect`,
  `autoReconnectDelaySeconds`, `auto_reconnect_random_delay`): a bot that lost
  its session reconnects on its own after a delay. The **first** refused login
  is never retried automatically — hammering a refused login is what gets an
  account locked (§5.11), so the retry loop only arms after a session was lost.
  `BotManager::tickReconnect` schedules the attempt and
  `finishAutoReconnect` reschedules it, but only while the bot is **still
  offline** afterwards. A refusal that leaves the bot in `Created` (which
  `Bot::reconnect()` sets before it calls `start()`) reads as a successful
  retry, so `Bot::start()` now sets `BotState::Error` when the server's login
  cooldown refuses the attempt. Pinned by
  `Bot.aReconnectRefusedByTheLoginCooldownLeavesTheBotOffline`.
- **Auto Malady** is **partial**: 5 of the 11 activities are implemented
  (Chicken Feet, Torn Punching Muscle, Gem Cuts, Grumbleteeth, Brainworms).
  The other six — Broken Heart, Ecto-Bones, Lupus, Fatty Liver, Chaos
  Infection, Moldy Guts — are disabled in `kAvailableMaladyTargets` because
  **no real capture of their console messages or their cure flow exists**.
  Do not guess their wording; a capture from the real client is the only thing
  that unlocks them.
- The malady detector is **name-based**: `Bot::updateMaladyFromConsole` reads a
  server line that starts with "you"/"you've" and names a `kMaladyTargets`
  entry. It does not require the word "malady", because the real wording is
  unverified. A cure only clears the active malady when the line names *that*
  malady.
- **Factory** (`Bot/Farming/FactoryPlan.hpp`, `FactoryTask`) plants and
  harvests on a plan. It is implemented but **not verified live**.
- **Proxy failover** is **HTTP-discovery only**. When `server_data.php` fails
  with a *transport* error, discovery retries through the other pool entries
  and then directly; a 429 or an HTTP refusal is the server's answer and is
  never retried that way. UDP and the game session always stay on the bot's own
  proxy — a bot whose proxy fails to connect still fails closed (§5.10, F-24).
  The routing modes (`none`/`single`/`per-bot`) are **gone**; `bots_per_proxy`
  (default 5) is the only knob.
- The proxy health check is **on demand** (the panel's Test / Test all
  buttons), never periodic: a scheduled GT check is a scheduled game session
  per proxy, which is the burst-login pattern the login gate exists to prevent.
  `ProxyPool::reserve` counts a *saved* `proxy_from_pool` pairing against the
  per-proxy limit, because the assignment table is empty after a restart and an
  unrecorded pairing is invisible to the capacity check.
- **The UI was reworked**: the left navigation rail and its footer are gone,
  replaced by a top navigation bar plus a **Settings page**. See §4.
- `BotConfig::kMaxCollectRangeTiles` is **10** (was 5). The old "5, not 12"
  rationale no longer holds; the UI drives it.

## 2026-11-09: world-entry disconnect and ping audit (ban cause unconfirmed)

The local log records an AUTO-BANNED BY SYSTEM message about 0.45 seconds
after world data arrived. This is timing evidence, not proof of which packet
caused it. Do not claim an anti-ban fix without live evidence.

- `BotConnection::pumpOnce` must not flag `SocketState::Connecting` as session
  loss: a subserver redirect creates an asynchronous ENet connection. A stale
  loss flag could otherwise be consumed after the new world is loaded.
- Ping replies previously used player net IDs and position, plus `kSync`.
  `GrowTrace/captures/trace-20261030-145534.log` lines 136-139 and 251-254
  instead show a decimal challenge hash in target_net_id, reach in pixels
  (64/64 in these captures), and flags zero. The hash rotates left by five
  from 0x55555555 and adds each decimal character, **without a NUL**. Do not
  reuse the login hash, which includes a NUL. These fields are corrected and
  pinned by `GameUpdate.pingReplyMatchesCapturedChallengeAndReach`.
- The later in-world reply carries jc=1 and echoes the server's
  SetCharacterState value and movement speed/gravity. Both 2026-10-18 and
  2026-10-30 captures show this second form; Zephyr now sends it only when
  the world is loaded. An early reply stays in the pre-world form.
- `GrowTrace/captures/trace-20261030-181823.log` records every outgoing
  non-extended GameUpdatePacket as 61 bytes: 4-byte outer message ID, 56-byte
  update header, then one zero byte despite extraDataSize=0. Zephyr sent 60.
  `GameUpdatePacket::toPacket()` now adds the observed trailing byte for an
  empty update. `serialize()` still represents the 56-byte header, and real
  extended payloads are not padded. The protocol test pins both lengths.
- No live login was spent during this audit. The server's ban decision and
  whether these corrections resolve it remain unverified.

Guidance for coding agents working in this repository. `README.md` covers
usage, `CONTRIBUTING.md` covers style and commit rules, `docs/` covers design.
This file only records what you cannot infer from those.

**If you are resuming the world renderer work, read `TODO.md` first.** It has

## Historical blocks (compressed)

Earlier Finished blocks (2026-10-14 ... 2026-11-06c) moved to git history. One-line index; details in their commits and in sections 0-8 below.

- 2026-11-06c Security v2.0: signed manifests, /sdl+/guard:cf, release gate.
- 2026-11-06b/06 Move by Chat, smooth walk, PnB pacing, store formats, per-IP login lanes.
- 2026-11-05d/c/b Seller-token login (macOS claim), 3-packet placement, join via GameMessage, PnB hardening.
- 2026-11-05 Zephyr rename, proxy per-credential health, .txt import.
- 2026-10-31n..s PRD UI passes: type scale, DataTable, Bots/Fleet, Console, Proxy modal, Switch columns.
- 2026-10-31i..m Bag states, PnB two-step card, GrowScan page, Lucifer API fixes (status/findPath/Webhook).
- 2026-10-30x Login identity (227/SHA256 KLV), browser=desktop, tutorial FTUE, redirect identity.
- 2026-10-27..22 Proxy GT both-hosts, door platformID, heartbeat fresh-instance, dialogs, A* pathfinder, ban/socket loss, Google pane frames.
- 2026-10-21 D3D11+WARP, CMake removed, MITM proxy deleted, card grid, WireLog.
- 2026-10-19..14 Shutdown ordering, whole-tree bug review, click-walk, chat spam, packet capture, per-bot proxy, zephyrlette layout, Google WebView2 + ltoken-only login.

If a change touches those files, read the corresponding block in git history (git log --oneline -- AGENTS.md) before editing.

====================================================================
0. CURRENT STATE — READ THIS BEFORE BUILDING
=====================================================================

**The tree compiles. Every suite passes on this machine, 2026-11-10: UITests 29,
GameTests 251, ProtocolTests 33, SmokeTests 58, CoreTests 45, LicenseTests 25 —
0 failed in each.** All six suites have a runner in `vs\` as of 2026-11-10
(`CoreTests` and `LicenseTests` used to need a throwaway project; `vs\CoreTests.vcxproj`
and `vs\LicenseTests.vcxproj` exist now).

**2026-11-10: `SmokeTests` was red before this pass, and none of it was
Codex's fault.** It had been failing since 2026-11-05: commit
`23a3a20` deleted `examples/lua/*.lua` and the three `Examples` cases still
asked for them. The examples are **restored** (and `all-api.lua` now says
`zephyrVersion()`, not the `sylphieVersion()` the rename removed). The fourth
failure was `BotApi.statusSpeaksTheDocumentedVocabularyAndReconnectIsReal`:
commit `69feba4` reworded `toString(BotState)` to Title Case ("Offline",
"In World") for the interface, and `bot:state()` handed that display text to
scripts. `toString` is display text and is free to be reworded, so the stable
token is a **separate** function now: `bot::stateName(BotState)` answers
"created", "in world", ... and `bot:state()` uses it. `bot.status` still
answers the six-word online/offline vocabulary. This is the same split
`disconnectReasonName()` makes — do not fold them back together.

**2026-10-27: LicenseTests is 25/25** (the new
`License.aHeartbeatWithoutARestoreStillAsksTheServer` pins the heartbeat that
now reads a stored code on a fresh instance; see the block at the top for the
defect it pins). The other five suites were not re-run.

```powershell
& "C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe" `
  'vs\GameTests.vcxproj' /p:Configuration=Debug /p:Platform=x64 /m:4
.\build-vs\x64\Debug\GameTests.exe <filter>
```

**The CMake tree is deleted (2026-10-21).** Zephyr is Windows-only and the
hand-written VS solution is the only build that produces a binary, so
`CMakeLists.txt`, `src\CMakeLists.txt` and `tests\CMakeLists.txt` are gone, as
are the `#if !defined(_WIN32)` branches throughout `src`. There is no `cmake/`
module directory and no sanitizer tree left to configure, so the ASan/UBSan runs
that once found the two defects in section 7 cannot be repeated here. Those
findings were real; keep the fixes they describe.

Intermittent defects hide in the first pass. Run a suite that looks
intermittently green at least four times before believing it.

What is finished: the real wire format, the world parser, the items.dat loader,
the RTTEX decoder, the sprite and connection rules, the GPU texture cache, the
sprite based world canvas, the asset root discovery, the top level World tab, the
real ping in the header, and the flipped-X fix. All of section 5 below is
verified against real game files. Read section 5 before touching any parser — it
is the expensive part and it must not be re-derived from memory.

Also finished as of 2026-10-09, and load-bearing now:

- **`third_party/enet` is the Growtopia fork of ENet, not upstream**, and one
  defect inside it was fixed here: the integrity words are now generated per
  datagram instead of once per send pass. Vanilla ENet cannot talk to the game
  server at all (it answers nothing, and the session ends as
  `BOT_DISCONNECTED: the game socket closed during login`); the once-per-pass
  shape left every datagram after the first in a pass to be dropped as a replay,
  which stalled fragmented transfers. See section 5.5c. Replacing this
  directory with upstream v1.3.18 breaks every login — the `EnetSocket` tests in
  `tests/NetworkTests.cpp` fail when either change is reverted, which was
  checked by reverting both.

- **The PRD's Lua event set** (`F-42`): every engine event is first-class and
  definable as a global function with the reference name (`onWorldJoin`,
  `onTileChange`, `onPlayerJoin/Leave`, `onChat`, `onPacket`, `onConnect`,
  `onDisconnect`, `onConsole`) with no `listen()` at all, or via
  `listen("chat")`. Payload fields follow GTBot-JS (`world.name`,
  `player.netId`, `onChat(player, message)`). See
  `TODO.md` §18 and `docs/scripting.md`. The one deliberate gap: `onLogin`
  would have nothing to fire from, so it is rejected loudly.
- **Every bot's web login goes through its own SOCKS5 proxy** (`F-21a`), and its
  ENet traffic goes through the same proxy's UDP association (`F-21`). Before
  this the web steps left the real IP exposed while only ENet was proxied. See
  section 5.10.
- **Fail-closed everywhere** (`F-24`): a configured proxy that cannot carry the
  game refuses the connect. There is no silent fallback to a direct connection
  anywhere in the client.
- **A login gate** (`F-02b`) serialises every web login in the process and paces
  them, because fifty bots starting at once is the traffic pattern that gets an
  account soft-blocked and then hard-locked for 24 hours. See section 5.11.
- **A cookie jar** (`F-02`): the login endpoint answers HTTP 419 without one.
- **Heartbeat** (`L-04`): the server re-checks entitlement, so a revoke takes
  effect while the app is running rather than when the envelope expires.
- **ASCII world render** (`F-06`): kept in `Game/Render/AsciiWorld`, but no longer
  reachable — `--world`/`--headless` were removed with the rest of the CLI. Do not
  mistake it for a live feature.
- **Action pacing** (`F-34`): a per-bot pacer gates every verb the server rate
  limits, with jitter so a fleet is not synchronised. See section 5.14.
- **Presets and auto-collection** (`F-33`): one new task picks up dropped items
  and a registry composes tasks into presets. See section 5.15.
- **A proxy pool** (`F-23`): import a list, assign per bot, passwords in
  SecureStorage and never in the file. See section 5.16.
- **Certificate pinning** (`L-05`): SPKI SHA-256, narrowable but never a
  replacement for chain verification. See section 5.17.
- **One `ClientIdentity`** (`F-14`): the two login packets' fields in one
  struct, overridable from config. See section 5.18.
- **The login card no longer eats a click on its own Login button.** The card's
  "click anywhere to focus the code field" handler called
  `SetKeyboardFocusHere`, whose deferred nav-move request clears a child's
  ActiveId; a default `ImGui::Button` fires on mouse release, so the release
  arrived with the button already deactivated and the click did nothing (Enter
  still worked). The handler is now guarded on `IsItemHovered()` of the code
  field, the button and the banner actions. Pinned by
  `LoginView.aClickOnTheLoginButtonStartsASignIn` in `tests/UITests.cpp`; see
  section 2 for the general ImGui trap.

Also finished as of 2026-10-12, all load-bearing for the world-entry work:

- **A per-bot log** (`Bot::log`, `logRecords()`, `clearLog()`): a bounded ring
  (2000 records) that also forwards to the shared logger — one message, two
  views, so the per-bot view and the console can never disagree.
  `BotConnection` routes its messages through a `LogSink` set by the owning
  `Bot` and falls back to `LUM_*` when there is no owner (a bare connection in
  a test). The log members are declared **before** `connection_` and `~Bot`
  clears the sink first, so connection teardown cannot append to an already
  destroyed ring. Shown in the new **Logs** tab of the bot detail panel
  (severity filter, search, clear, auto-scroll).
- **The bot detail tabs no longer scroll.** `ImGui::BeginTabBar` overflowed at
  six tabs and grew a scrolling tab strip; it is a row of equal-width toggle
  buttons now, switching on the stored `tab_` index.
- **`bots <action> <id>` no longer crashes on a non-numeric id.**
  `std::stoul("test")` threw an unhandled `std::invalid_argument` and the
  process died (0xC0000409). The id parses with `std::from_chars` and a bad
  one is a clean `INVALID_ARGUMENT`.
- **`EnteringWorld` times out.** `Bot::tick` disconnects with a logged reason
  after 30 s in that state (entry time tracked by `stateEnteredAtMs_`, set in
  `publishState`); the check runs even for a paused bot because it is a
  connection-health matter, not automation. Before this, a lost world join
  read as a connected bot doing nothing.
- **`start_paused` now actually prevents the auto-start.**
  `BotManager::startAll` used to start every saved bot on every process
  launch and only the tick honoured the flag, so each debug run burned a
  login — four in an hour soft-limited the test account. `startAll` skips
  `startPaused` bots; they start when the user or a command says so.

What is **not** finished:

1. **`tiles_page1.rttex` is not required, and the tiles are not flat blocks.**
   It was believed that a missing on-disk `tiles_page1.rttex` meant dirt, grass,
   stone and trees render as flat blocks. That is wrong: the eighteen
   `tiles_pageN.rttex` atlases are **embedded in the executable**
   (`vs\ZephyrAtlases.rc`, read by `EmbeddedAtlases.cpp`), and
   `AtlasTextures::decode` falls back to the embedded copy when
   `resolvePath` finds no file on disk. Measured 2026-10-22 through
   `tools\worldview` on the real catalogue: **45009/45009 tile layers decoded to
   real sprites, 0 flat blocks**, with the on-disk cache holding only flat
   `cache/*.rttex` copies that `resolvePath` does not even look at (it looks in
   `cache/game/`). The tree composite path is verified against the real
   catalogue. What is still unverified is a **live world blob from the server**
   — see item 5 and §5.5d. See `TODO.md` 4 and 8.
2. The avatar **layer order is unverified** and is documented as such rather
   than guessed at again. See section 5.7.
3. Door/lock open-closed state is not resolved for rendering. Deliberately
   skipped: the wire data was never verified against a capture.
4. The palette was **graphite, not the violet of PRD2 §6.2** (owner's request,
   2026-10-16): near-black surfaces, a grey ramp, a neutral `#D4D4DA` accent, so
   the only colour on screen is a status one. It all lives in
   `src/UI/UITheme.hpp`. **This paragraph is superseded by the 2026-11-14 block
   at the top of this file:** the theme is now one of six presets, and the
   `appearance.accent` override is gone. The metrics live in the same file.
   The remaining §6.3 motion — toast slide-in and
   the list expand/collapse — is not done.
5. **World entry is coded but not yet verified live end-to-end.** The chain
   `enter_game` → `join_request` → inventory → `OnRequestWorldSelectMenu` →
   `join_request` → `SendMapData` → `InWorld` is implemented and each piece is
   individually grounded in the references, but the one live run that would
   prove it whole was dashboard soft-limited — every debug launch had
   auto-started the bot and spent a login (fixed; see `startPaused` above).
   See section 5.5d before touching any of it.

Two traps specific to the current state:

- `AtlasTextures` must be emptied by `UIManager::shutdown` **before**
  `ImGui_ImplDX11_Shutdown`, because the cache owns the shader resource views
  and the device must still be alive to release them. That ordering already
  exists in `UIManager::shutdown`; do not move it.
- The World page follows `PanelContext::selectedBotId`. There is no longer a
  by-name bot selection anywhere; do not reintroduce one.


=====================================================================
1. BUILD AND VERIFY
=====================================================================

### Build (Windows / Visual Studio - the only build)

Open `Zephyr.sln`, or from a shell:

```powershell
& "C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe" `
  "Zephyr.sln" /p:Configuration=Release /p:Platform=x64 /m:4
```

Output is `build-vs\x64\Release\Zephyr.exe`. The `vs\*.vcxproj` are hand-written
and lean on the repo-root `Directory.Build.props` (toolset `v145`, `stdcpp20`,
`/MT`, vcpkg triplet `x64-windows-static`). **Close a running `Zephyr.exe`
before rebuilding** — the link fails on the locked exe.

Two things that surprise people in this tree:

- The test runners are `vs\GameTests.vcxproj`, `vs\ProtocolTests.vcxproj`,
  `vs\UITests.vcxproj`, `vs\SmokeTests.vcxproj`, `vs\CoreTests.vcxproj`,
  `vs\LicenseTests.vcxproj` and `vs\WorldViewTest.vcxproj`. There is no CMake
  tree and no `build/bin/*Tests.exe` any more. None of them is in
  `Zephyr.sln`, so build each one by path.
- `vs\ZephyrTests.vcxproj` is `ConfigurationType=Utility`: it lists the test
  sources but builds **no** test binary, so you cannot run `tests/*.cpp` from the
  solution as-is. `CoreTests` and `LicenseTests` used to need a throwaway
  `Application` vcxproj for that; `vs\CoreTests.vcxproj` and
  `vs\LicenseTests.vcxproj` exist now (2026-11-10) and are built the same way as
  the rest.
- **Every test project must carry a `ProjectReference` to
  `ZephyrEngine.vcxproj` (and to `ZephyrUI.vcxproj` for the UI suite).** They
  link `ZephyrEngine.lib` by path, so a project without the reference builds
  and links happily against a **stale** engine library and the suite then
  measures code that is not in the tree. `vs\SmokeTests.vcxproj` was missing the
  reference on 2026-11-10 and ran the pre-fix engine; that is how a fixed
  `bot:state()` still read "Offline". If a suite behaves as if your change had
  no effect, check the reference first, then the `.obj` timestamps.
- **`ZEPHYR_SOURCE_DIR` must not end in a backslash** in any of them. It is
  defined as `ZEPHYR_SOURCE_DIR="$(ZephyrRootNoSlash)"` with
  `<ZephyrRootNoSlash>$(ZephyrRoot.TrimEnd('\').Replace('\','/'))</ZephyrRootNoSlash>`,
  because `ZephyrRoot` ends with `\` and a backslash there escapes the closing
  quote of the C++ string literal. The symptom is a macro with a quote glued to
  its tail and a `std::filesystem` check failing on a directory that exists.
- **The incremental build can miss a header change, and a missed header change
  that adds a member is an access violation, not a compile error.** Seen
  2026-10-18: `BotDetailPanel.hpp` gained `logTab_`, the build recompiled
  `BotDetailPanel.cpp` but left `UIManager.obj` (the file holding
  `std::make_unique<BotDetailPanel>()`) eleven hours old, so the object was
  allocated `sizeof` minus four bytes. `drawOverview` then read `sayText_` four
  bytes past its true offset, `std::string::size()` came back as the low half of
  `_Myres` shifted into the high half, and `data()` came back null — `0xC0000005`
  inside `memcpy` at `UIWidgets.cpp:339`, in `seedBuffer`, on the *first* frame
  the Bot detail page drew. Nothing in the compiler output hints at it. **If a
  crash appears immediately after adding a member to a class, rebuild clean
  before reading any code.** To tell which units are stale, compare each
  `build-vs\obj\<project>\x64\<config>\*.obj` against the headers it includes.
  Attach `SetUnhandledExceptionFilter` + `StackWalk64` + `SymFromAddr` for the
  stack; symbolicate an address WER already reported with
  `llvm-symbolizer.exe --obj=Zephyr.exe <0x140000000 + fault-offset>` (the
  offline address is the module offset, the tool wants the VA).

- **Never use `-j` above 4.** Higher counts have crashed the compiler here.
- The CMake CI flags (`-DZEPHYR_WERROR=ON`, `-DZEPHYR_ENABLE_WARNINGS=ON`,
  which add `-Wconversion -Wsign-conversion`) went with the CMake tree. The VS
  projects still treat a new warning as a build break; do the same.

### Single test

Test binaries take a substring of `Suite.name` as `argv[1]`:

```powershell
.\build-vs\x64\Debug\GameTests.exe Bot.appliesInventoryUpdatePackets
```

Sockets and ports are shared, so every suite is `RUN_SERIAL TRUE` with a 180s
timeout. Tests must not reach the public internet.

### The protected release build

`tools\build-release-olllvm.bat` is the entry point, and the order inside it
is not a preference:

1. `tools\xollvm-protect.ps1` -- the string literals are encrypted, the tree
   is compiled from the rewritten copy, the sensitive translation units are
   compiled a second time with clang-cl + xollvm and put into the library,
   and the image is relinked.
2. The six suites, on the protected binaries. **A binary that has not passed
   them is not shipped.** The harness exits 1 whether it passes or fails, so
   the verdict is the "N passed, 0 failed" line, not the exit code.
3. `tools\make-release.ps1` -- the signature goes on the protected image (the
   protector rewrites it, so a signature from before the protection is
   worthless) and the manifest hashes the bytes that are actually shipped.
   `ARVC_PFX_PASSWORD` and `ARVC_RELEASE_KEY` come from the environment; the
   password is never stored in the repository. Without them the build stops
   after the tests and says the binary is not signed.

The xollvm toolchain lives in `C:\xollvm` by default (`XOLLVM_DIR` overrides
it). The obfuscated objects come from a *second* clang-cl compile of the same
rewritten source, so the encrypted literals are in those objects too.

### Verifying UI changes

There **is** a UI test suite now: `tests/UITests.cpp` (17 cases). It drives the
real widgets and `LoginView` through a headless ImGui context — build a frame,
focus the widget, type through `AddInputCharactersUTF8`, click through
`AddMousePosEvent` / `AddMouseButtonEvent`, then read the string or state back.
It links `Zephyr::UI`, not `Zephyr::Engine`, and lives in
`vs\UITests.vcxproj`. Two things to know before adding a case:

- ImGui needs a font and a built atlas or `NewFrame` asserts and dereferences a
  null builder. The fixture calls `AddFontDefault` and `GetTexDataAsRGBA32`
  itself; nothing is uploaded because nothing is drawn.
- **Queued characters land two frames after they are queued, not one.** Focusing
  a widget takes a frame to register as active, and only an active widget drains
  the character queue. `typeAndSettle` handles the sequencing; getting it off by
  one makes every case in the file fail at once.

The rest of the UI is still only smoke-checked: CI `.github/workflows/ci.yml`
boots the GUI and fails if the log matches `imgui-error`. `Core/UiSources` greps
`src/UI` for a `.data()` and `.capacity()` near an `InputText` — it catches the
`std::string` buffer bug (section 6), but it cannot prove a widget works, which
is what `UITests` is for. Reproduce the smoke check locally:

```powershell
# The CLI is gone; point a run at a copy with the environment variable.
$env:ZEPHYR_HOME="$env:TEMP\smoke-home"
$env:ZEPHYR_DEV_BYPASS_GATE="1"        # Debug builds only
.\build-vs\x64\Debug\Zephyr.exe
Select-String -Path "$env:ZEPHYR_HOME\logs\*.log" -Pattern 'imgui-error|\[WARN\]|\[ERROR\]'
```

Close the window properly (post `WM_CLOSE`); the logger buffers, so a process
killed with `Stop-Process` leaves an empty log. `tools\shutdown-repro.ps1` does
exactly this: it launches a Debug build against a throwaway `ZEPHYR_HOME`, waits,
posts `WM_CLOSE` and reports the exit code.

**Driving the real window from a script needs posted messages, not `SendKeys`.**
Typing and clicking through the foreground (`SendKeys`, `mouse_event`) silently
does nothing here because the app does not reliably hold OS focus, and the
keystrokes land in whatever window does. Post `WM_CHAR` per character,
`WM_KEYDOWN`/`WM_KEYUP` with `VK_RETURN` for Enter, and `WM_MOUSEMOVE` followed by
`WM_LBUTTONDOWN`/`WM_LBUTTONUP` with `MAKELPARAM(clientX, clientY)`; GLFW's window
proc feeds those into the same callbacks a real message would. The same scripts
must call `SetProcessDPIAware()` before `GetClientRect`/`PrintWindow`, or a 150%
display reports the gate as 460x360 and the capture is cropped. Both traps are
written up in the block at the top of this file.

On Windows use a Debug build for this: Release demands elevation (see the note at
the top of this file).

The GUI needs a Windows desktop session, and the renderer no longer needs a GPU.
`UIManager::createRenderer` asks for a hardware D3D11 device first and then
`D3D_DRIVER_TYPE_WARP`, so a VPS with no display adapter still draws through
Microsoft's software rasterizer (present on Windows 8 / Server 2012 and later).
Both paths are verified: `WorldViewTest` reports the real adapter on this machine
and `Microsoft Basic Render Driver` with `WORLDVIEW_FORCE_WARP=1`, drawing the
same 789/789 sprites either way. There is no headless mode — the GUI is the only
entry point.

=====================================================================
2. ImGui is 1.93.0 WIP — check the header, not your memory
=====================================================================

`third_party/imgui` tracks a development branch. Most ImGui snippets and docs
online are pre-1.92 and do not compile. Traps that have already bitten here:

| Old | Current |
| --- | --- |
| `ImGui::AddFontFromFileTTF(...)` | `ImGui::GetIO().Fonts->AddFontFromFileTTF(...)`; the `ImFontIO` type is gone |
| `ImFontConfig.FontData = nullptr` on a base font | `config.MergeMode = true` merges into the previously added font |
| `ImGui::PushFont(nullptr)` | the one-arg form survives only as a deprecated overload that keeps the current font; prefer `PushFont(font, size)` and pass a real `ImFont*` |
| `ImGuiInputTextFlags_CallbackRenderLine` | removed — per-line colouring needs a hand-drawn surface |
| `ImGuiStyleVar_CollapsingHeaderRounding`, `ImGuiButtonFlags_Disabled` | gone; use `BeginDisabled()`/`EndDisabled()` |
| `ImGuiTreeNodeFlags_Default` | `ImGuiTreeNodeFlags_None` |
| `glfwGetWindowContentScale(w, int*, int*)` | takes `float*` (GLFW 3.4) |
| `ImGui::Image(tex_id, ...)` takes `ImTextureID` | takes `ImTextureRef`; the implicit ctor from `ImTextureID` still works, so a raw `ID3D11ShaderResourceView*` is fine |
| `ImTextureID` is a scalar, so compare against `ImTextureID_Invalid` | `texture != nullptr` does not compile |
| `ImGui::ColorConvertRGBAToFloat4` | not a function in this tree |

**Textures:** this build uses the D3D11 backend, which only uploads through
`ImTextureData` if a caller registers a texture with it. The renderer does not
use that path: `UI/Render/AtlasTextures.cpp` creates the `ID3D11Texture2D` and
its shader resource view itself and hands the **SRV** to ImGui as the
`ImTextureID` (an `ImTextureRef` here, built implicitly from the pointer). That
keeps the cache in charge of its own lifetime and avoids `imgui_internal.h`.

Filtering is the part that needs care. The backend's default sampler is
**linear**, which blurs pixel art, so `WorldCanvas` installs a nearest-neighbour
sampler on its own draw commands through `DrawCallback_SetSamplerNearest`. The
sampler clamps instead of wrapping, which is also what lets a mirrored sprite
(section 5.8) sample backwards without bleeding in from the other edge of the
atlas.

**Push/pop trap:** capture the "am I changing the font?" boolean *before*
pushing. `PushFont(bold)` makes `GetFont() == bold`, so a
`bold != GetFont()` check evaluated afterwards is always false and the matching
pop is skipped. `UIChrome.cpp`'s `BoldScope` exists to make this safe; it is
file-local, so copy the pattern if you need it elsewhere.

**`EndTable()` is conditional. `EndChild()` is not.** This is the single
easiest thing to get backwards in this tree, and getting it wrong is an abort
that fires *intermittently*, so it survives a casual test run.

| pair | rule | why |
| --- | --- | --- |
| `BeginChild` / `EndChild` | **always** call `EndChild` | `BeginChildEx` calls `Begin()`, which pushes the window, whatever it returns |
| `BeginTable` / `EndTable` | call `EndTable` **only if `BeginTable` returned true** | `BeginTableEx` has two early-outs that return false *without* pushing a table |

Those two `BeginTableEx` early-outs are the whole story:

- `if (outer_window->SkipItems) return false;`
- the clipped case, `IsClippedEx(outer_rect)`, reachable **only when the table
  uses `ScrollX` or `ScrollY`**

So an unconditional `EndTable()` pops a table that was never pushed, and
`g.CurrentTable` is null:
`Assertion failed: (table != 0) && "EndTable() call should only be done while in
BeginTable() scope!"` In Release that is `abort()` (`0xC0000409`), not a
segfault, which is why it reads as a crash rather than a bug.

The intermittency is the clipped path: it depends on where the table lands in
the window, so it fires on some frames and some window sizes and not others. A
table **without** `ScrollY` cannot hit that path at all, which is why some
screens are stable and others are not. Do not "fix" this by making
`EndTable()` unconditional — that is the bug. Do not "fix" it by disabling the
assertion either.

Every list goes through `UI/Components/DataTable.{hpp,cpp}` now, which makes
the rule structural: `begin()` stores the result in `tableOpen_` and `end()`
only calls `EndTable()` when it is true. A panel using `DataTable` cannot get
this wrong. The raw `BeginTable` sites that remain are the split/layout tables
(no `ScrollY`), and each one has the guard with a comment pointing here.

**A card-wide "click anywhere to focus" handler can eat a child button's
click.** `ImGui::SetKeyboardFocusHere()` does not move focus immediately: it
queues a nav-move request carrying `ImGuiNavMoveFlags_Activate`, and when
`NavMoveRequestApplyResult` resolves it against a child it calls
`ClearActiveID()`. A default `ImGui::Button` fires on mouse *release*, so the
release arrives with the ActiveId already gone and the button never presses —
dead to the mouse while Enter still works. `LoginView`'s card refocus handler is
guarded on `IsItemHovered()` of the code field, the Login button and each banner
action for exactly this reason; do the same if you ever refocus on a card click.

=====================================================================
3. LAYERING
=====================================================================

```
UI/  >  Scripting/  >  Commands/  >  Bot/  >  Proxy/  >  Game/  >  Protocol/  >  Network/  >  Core/
```

Nothing below a layer may include a header from the layer above it; the engine
target must never see an `imgui.h`. The `zephyr_engine` static library is
built from `Core`, `Protocol`, `Network`, `Game`, `Bot`, `Proxy`, `Scripting`,
`Commands` — **no UI**. `zephyr_ui` is a separate target and is the only one
allowed to include ImGui.

Threading rule that is easy to violate: **nothing on a worker thread may touch
Lua or ImGui.** Workers publish an event; the UI reads a snapshot next frame.
Use `EventBus::publishDeferred` for anything that reaches UI or a script.

=====================================================================
4. LAYOUT
=====================================================================

- One executable, `src/main.cpp`. Everything is a static library under `src/`.
- `zephyr_engine` is a single monolithic target.
- The `vs\*.vcxproj` list their sources explicitly, so a new `.cpp` must be
  added to the project that owns it.
- Runtime state lives under `ZEPHYR_HOME` when it is set, defaulting to the
  platform user-data directory. There is no `--root` flag any more; the
  environment variable is the only override. The fonts and tile atlases are
  linked into the executable as resources (`vs\Zephyr.rc`,
  `vs\ZephyrAtlases.rc`), so nothing needs to be staged beside it.
- **The settings are `config.json` beside the executable, and that file is
  always there.** The app writes it on the first start (carrying an older
  profile's `config/zephyr.json` across when there is one) and saves every
  change back to it. It holds *every* setting with its current value, so it
  can be read and edited by hand -- and nothing that is not a setting: the app
  version, the presence identity, the protocol constants and the licence
  server stay compiled in or in `SecureStorage`. The licence server in
  particular is not a setting: a user who can edit that file could otherwise
  point the licence check at a server of their own. The runtime state (the
  bots, the proxy pool, the logs, the licence envelope) is elsewhere, under
  `ZEPHYR_HOME`.

### UI structure

There is **no dynamic tab registry**. `const PageDescriptor kPages[]` lives in
`UIChrome.cpp:23` and the enum in `UIChrome.hpp:21`; the two must stay index
aligned because `pageDescriptor()` and `pageFromIndex()` index the array by enum
value. Dispatch is a `switch` in `UIManager::drawPage`. Adding a page means
touching **four** places: the enum, `kPages`, the `drawPage` switch, and the
navigation list in `drawTopNavigation` (the page has to be reachable from the
top bar or the Tools popup). The startup log uses `pageCount()`, which is
derived from the enum, so a hard coded count cannot drift. A glyph needs a
constant in `UIIcons.hpp` **and** a codepoint run in `kRanges` in
`UIIcons.cpp`, or it renders as nothing — and the codepoint should be checked
against `assets/fonts/fa-solid-900.ttf` rather than trusted from memory. (`map`
is U+F279 and is present; the UTF-8 is `EF 89 B9`.)

Panels never call `ImGui::Begin`; they call `beginPanelPage()` once.

**The top navigation is a bar, not a rail (2026-11-10).** The old left rail and
its footer are gone. `drawTopNavigation` draws a single row of buttons above the
content region:

- six main pages as buttons: Bots, List, Executor, Proxy, Switch, Database;
- a **Tools** popup holding World, Console and GrowScan;
- a **Settings** button at the end.

`Page::Count` is the sentinel (value 10) and `pageCount()` returns it, so there
are **ten** pages. `kPages` holds all ten in enum order even though the bar
shows only six of them directly — the Tools popup carries three more and the
Settings button the tenth. The `PageDescriptor::shortcut` and `::subtitle`
fields are **unused** (the bar has no room for them); leave them at `""` rather
than inventing a use.

**The Settings page replaced the navigation rail's footer.** It holds what the
footer used to draw, plus the preferences that used to be scattered:

- Appearance: `appearance.compact_rows`, `appearance.animate`;
- Startup: `bots.auto_start`;
- License: the license line, **Manage license** (opens the same
  `LicenseDialog` popup the footer line used to open) and **Sign out**;
- Updates: version, update state and **Check for updates**;
- Links: Community and Hub.

`UIManager::drawSettings` is the only place these live now. `NavFooter`,
`NavResult`, `WorkspaceStatus` and `setWorkspaceStatus` were **deleted** — do
not reintroduce them. `UIManager::settingsStatus()` assembles the live state
the page draws, and `signedIn_` is still re-derived from
`AppContext::license.isActive()` every frame rather than read from the gate's
flag, because a redeem or a sign out from the popup never passes through
`LoginController`. `assets.game_asset_root` stays on the Database page.

**There are no Ctrl+digit page shortcuts.** `Ctrl+/` opens the command palette
and `Esc` closes it. The old `kShortcutPages` count is gone with the rail.

=====================================================================
5. WORLD RENDERER — REFERENCE FILES AND VERIFIED FORMATS
=====================================================================

Everything in this section was **verified against real captured game data**, not
inferred from documentation. Do not "fix" any of it without a capture to test
against.

### 5.1 Real game files on this machine

| What | Path |
| --- | --- |
| Growtopia install (Wine prefix) | `~/.wine-growtopia/drive_c/users/oka/AppData/Local/Growtopia/` |
| Growtopia install (native Windows) | `%LOCALAPPDATA%\Growtopia\` — holds `cache/items.dat` plus `cache/game/*.rttex` (`player_cosmetics4`, `player_feet16`, particles, backgrounds) |
| Real `items.dat` (v26, 16 386 items) | `<install>/cache/items.dat` |
| Real sprite atlases | `<install>/cache/game/*.rttex` |
| Embedded tile atlases (always present) | `vs\ZephyrAtlases.rc` — the eighteen `tiles_pageN.rttex`, read by `EmbeddedAtlases.cpp` |
| Reference implementations | `~/Desktop/GrowNest` (Rust, read only), `~/Desktop/GTPS` (Go, read only) |

The atlas cache only holds what the client has downloaded so far: mostly
`player_cosmetics4`, `player_feet16`, `player_pet`, `particles*` and
`tiles_page17`. **A missing on-disk `tiles_page1.rttex` does not cost anything** —
dirt, grass, stone and trees come from the **embedded** copy of that page
(`vs\ZephyrAtlases.rc`), which `AtlasTextures::decode` uses whenever
`resolvePath` finds no file. Measured 2026-10-22: a real world drew
45009/45009 tile layers as real sprites with 0 flat blocks and no `tiles_page1`
on disk. What a missing on-disk cosmetic page *does* cost is avatars: those
atlases are **not** embedded, so a worn item whose page is absent draws the
stable-colour marker (see the world-view block at the top).

Note where `resolvePath` looks: `<assetRoot>/cache/game/<file>`, **not**
`<assetRoot>/cache/<file>`. A profile whose atlases sit flat in
`%LOCALAPPDATA%\Zephyr\cache\` is therefore relying on the embedded fallback for
every tile page, which is fine, and gets no cosmetics at all. Point
`assets.game_asset_root` at a real install to get the cosmetic pages.

**The install is found automatically** by `src/Game/Render/AssetLocator.cpp`.
It probes, in order: the configured `assets.game_asset_root`; `%LOCALAPPDATA%\Growtopia`;
every `~/.wine*/drive_c/users/*/AppData/Local/Growtopia` (the prefix is
*discovered* by scanning `$HOME`, because whoever made it named it);
`$XDG_DATA_HOME/Growtopia` and `~/.local/share/Growtopia`; `~/Growtopia` and
`~/.growtopia`; `~/Library/Application Support/Growtopia`. A configured root
wins whenever it holds game data, so pinning a second install works. Resolution
happens in `AppContext::refreshGameAssets()`, which also loads `items.dat` from
the same place — the renderer and the item database can never disagree about
which install is in use, because they read the same `AppContext::assets` probe.

**To point the renderer at a different install:** set
`assets.game_asset_root` on the **Database** page (the *Game assets* section at
the top) and press *Apply*. The page sets `PanelContext::requestAssetReload`, and
UIManager re-probes and repoints the D3D11 texture cache — a panel cannot do that
itself, because the cache belongs to the UI manager and has to be emptied while
the device is still alive. Nothing is hard coded to the Wine path and nothing is
downloaded. There is no longer a `--set` to do this from a shell; the page is the
only way, because the command line was removed (see the top of this file).

### 5.2 `items.dat` — VERIFIED against the real v26 file

All 16 386 records parse and the cursor lands on the last byte exactly.

```
u16 version            (26)
u32 count              (16386)
per record:
  u32 id
  u16 flags
  u8  actionType
  u8  material
  u16 len + bytes      name, XOR obfuscated, key "PBG892FXX982ABC*", start at id % 16
  u16 len + bytes      texture file name
  u32 textureHash
  u8  visualEffect
  u32 cookingIngredient
  u8  textureX
  u8  textureY
  u8  renderType
  u8  isStripeyWallpaper
  u8  collisionType
  u8  blockHealth
  u32 dropChanceOrHitReset
  u8  clothingType
  u16 rarity
  u8  maxItem
  ... audio path (string), u32, u32
  ... pet name / prefix / suffix / ability (4 strings)
  u8  seedBaseSprite, seedOverlaySprite, treeBaseSprite, treeOverlaySprite
  u32 baseColor, overlayColor
  u32 ingredient
  u32 growTime
  skip 2
  u16 isRayman
  ... three more strings
  skip 80
  version gated tail: >=11 string, >=12 skip13, >=13 skip4, >=14 skip4,
    >=15 skip25+string, >=16 string, >=17 skip4, >=18 skip4, >=19 skip9,
    >=21 skip2, >=22 string(description), >=23 skip4, >=24 skip1,
    >=25 string+u32, >=26 skip1, >=27 string      (there is no >=20 gate)
```

**v27, verified 2026-10-18.** The retail client's `items.dat` is now version 27
(16 434 records, 5 748 732 bytes) and the only layout change is **one more length
prefixed string** at the end of each record; the v26 gate is unchanged and the
old file still parses identically. This was derived, not guessed: a mirror of the
layout in Python consumes the v26 file to the exact byte, and with that single
extra `readGameString` consumes all 16 434 v27 records to the exact byte (every
other candidate tail — a byte skip of 0..64, `string+u32`, `u32`, `u16+1` —
either overruns or comes up short). Without the gate the tail reads into the next
record, the stream desyncs and the last records overflow.

The failure was **invisible** for that whole time, which is the part worth
remembering: `ItemDatabase::loadFromFile` falls back to treating an unreadable
binary file as a text catalogue, and any two bytes can look like a length prefixed
string, so v27 parsed as 53 accidental "records". The app logged
`item database ready: 53 item(s) from text catalogue (v0)` at INFO with no warning
— every tile fell back to a flat id block and nothing pointed at items.dat. The
fallback now refuses a buffer containing a NUL byte, so an unknown version
reports the binary parse error instead of degrading quietly.

Reference: `src/Game/Items/ItemDatabase.cpp`, tests in
`tests/GameTests.cpp` (`ItemDatabase.readsTheRealRecordLayout`).

**Colour packing is `0xBBGGRRAA`** — blue in the most significant byte, alpha in
the least. Proof: item 3 (Dirt Seed) stores `0x13345677`, which unpacks to the
brown `r=0x56 g=0x34 b=0x13`. Do not write `0xAABBGGRR` in a comment; that
reading is wrong and has already been caught once.

`actionType` semantics, from GTPS (`MintSource/MintItems/items.go`):
`0` fist, `1` wrench, `2` door, `3` lock, `8` consumable, `0x11` foreground block,
`0x12` background block, `0x13` seed, `0x14` clothing, `0x6B` aura.
`collisionType` is what `World::isWalkable` uses: `0` passable, `2` platform,
`3/10/11` need permission, `4` needs `isOn`, `5` one way, `7` no going up,
`9` passable only when not `isOn`, anything else blocks.

The word at `dropChanceOrHitReset` is genuinely ambiguous: GrowNest calls it
drop chance, GTPS calls it hit reset time. They consume the same four bytes.
The field is named for the ambiguity on purpose.

### 5.3 Sprite atlases (`.rttex`) — VERIFIED against 8 real files

```
RTPACK  32 byte header, then a zlib stream
  0  6  "RTPACK"
  6  1  version
  7  1  reserved
  8  4  compressed size
  12 4  decompressed size
  16 1  compression type (the stream itself is authoritative)
  17 15 reserved
  32 .. zlib stream

RTTXTR  124 byte header, then w*h*4 bytes of RGBA
  0  6  "RTTXTR"
  6  1  version
  7  1  reserved
  8  4  width
  12 4  height
  16 4  format, must be 5121 (GL_RGBA, one byte per channel)
  20 4  original width
  24 4  original height
  28 1  has alpha
  29 1  isCompressed, must be 0
  30 2  reserved flags
  32 4  mipmap count
  36 64 16 x reserved i32
  100 4 mipmap width
  104 4 mipmap height
  108 4 mipmap buffer length (must equal width*height*4)
  112 12 padding
  124 .. pixels
```

**Rows are stored bottom up and must be flipped on decode.** This was confirmed
visually, not assumed: rendering `tiles_page17` without the flip puts every
banner's pole above its cloth. The C++ decoder was additionally checked
byte-for-byte against an independently written Python decoder (FNV-1a over the
whole RGBA buffer matches for `tiles_page17`, `player_cosmetics4`, `player_pet`).

All real atlases are 1024x1024, i.e. a 32 wide grid of 32 pixel sprites.
Reference: `src/Game/Render/Rttex.cpp`, tests `Rttex.*` in `GameTests.cpp`.

### 5.4 World tile stream — two independent references agree byte for byte

GTBot-JS `src/game/world.js` and GrowNest `src/world/mod_impl.rs` have
identical parsers, which is much stronger evidence than either alone.

```
u16 version                must be >= 0x19
u32 flags
u16 nameLen + name bytes
u32 width, u32 height, u32 tileCount
5 reserved bytes
tileCount * Tile
12 reserved bytes
u32 objectCount, u32 lastDroppedUid
objectCount * DroppedItem    (16 bytes each)
u16 baseWeather, 2 reserved, u16 currentWeather
```

```
Tile:  u16 foreground
       u16 background
       u16 parent                 a tile INDEX, not an item id
       u16 flags
       u16 parent                 repeated, only when flags & 0x0002
       u8  extraKind              only when flags & 0x0001
       .. extra payload          layout depends on extraKind
       u32 size + bytes          only for the 21 ids in CBOR_TILE_IDS
```

`flags`: `0x0001` hasExtraData, `0x0002` hasParent, `0x0004` wasSpliced,
`0x0008` willSpawnSeedsToo, `0x0010` isSeedling, `0x0020` flippedX,
`0x0040` isOn, `0x0080` isOpenToPublic, `0x0100` bgIsOn, `0x0200` fgAltMode,
`0x0400` isWet, `0x0800` glued, `0x1000` onFire, `0x2000/0x4000/0x8000` painted
rgb.

`DroppedItem`: `u16 itemId, f32 x, f32 y, u8 count, u8 flags, u32 uid`.
Positions are **world pixels, not divided by 32**; the renderer divides.
Ids 5996 and 1626 are remapped to 0 on read.

`extraKind` layouts for every kind the references decode are in
`World.cpp:readExtra`. **The eleven kinds neither reference handles — 5, 6, 7,
12, 13, 29, 46, 64, 71, 76, 78 — abort the parse with a precise error** rather
than guessing a length, because an unknown length desynchronises the entire
tile stream. That is deliberate.

Reference: `src/Game/World/World.cpp`, tests `World.*` in `GameTests.cpp`.

### 5.5 The wire format — the previous one was invented, not observed

Everything below was wrong until it was read out of the two references and
checked against them. Nothing the game sends matched it, so **no session ever
established**. There were three separate mistakes, and the outer framing was the
least of them.

**The outer frame is a bare `u32` message type.** There is no length prefix, no
16 bit net id and no flags byte:

```
u32  message type (little endian)
...  payload, whose shape the type determines
```

Exactly six types exist. Read from GrowNest `src/protocol/packet.rs` lines 5-10,
and confirmed by GTPS, which writes `binary.LittleEndian.PutUint32(pkt[0:], 4)`
for a game update packet:

| Type | Name | Payload |
| --- | --- | --- |
| 1 | ServerHello | variant list |
| 2 | Text | NUL terminated text |
| 3 | GameMessage | NUL terminated text |
| 4 | GameUpdatePacket | 56 byte header + `extra_data` |
| 6 | Track | NUL terminated text |
| 7 | ClientLogRequest | NUL terminated text |

The old `PacketTypes.hpp` invented fifty of these, and named the inner events
(`PlayerJoined`, `SetItem`, `SetCharacterData`, …) as if they were frame types.
They are not. See the CallFunction note below.

**There is no length prefix because the payload is self delimiting** once the
type is known: a variant list counts its own entries, a string carries a `u32`
length, text is NUL terminated, and a game update declares its extra data size at
offset 52. ENet preserves datagram boundaries anyway, so the length prefix was
never needed on the bot path; `GamePacket::Deframer` is for the TCP proxy, and
it measures per type. An unknown type is *unframeable* on a stream, so the
de-framer resynchronises on the next real one.

**Variants use the game's type numbers**, which the wire does not distinguish
beyond the tag. GrowNest `src/protocol/variant.rs` and GTPS
`MintSource/MintVariant/variant.go` agree exactly:

```
1 float (f32)   2 string (u32 len + bytes)   3 vec2 (2 x f32)
4 vec3 (3 x f32)   5 u32   6 entity   7 component   8 rect   9 i32
```

There is no 8, 16 or 64 bit width and no double on the wire, so a locally wider
value is narrowed on write. A variant list is:

```
u8  count
per entry:  u8 index, u8 type, payload
```

The index byte is the entry's position and is ignored on read. Both the `u8`
count and the index byte were missing: the old code wrote a `u32` count and no
index, so every list was unparseable by the server and by us.

`Variant::operator==` compares the **encoded bytes**, not the local C++
alternative. Comparing alternatives would make every round trip unequal, since a
double comes back as a float and a `uint64` as a `uint32`; comparing tags alone
would call a string equal to a number.

**Gameplay events are CallFunction names, not frame types.** A game update of
`packetType 1` carries a variant list whose first entry is the game's own
function name — `onPlayerJoined`, `onSetLocalPlayerData`, `onItemChangeObject`
and so on, in `callFunction` in `PacketTypes.hpp`. That is where "a player
joined" actually lives.

**Every action the client sends is text**, not a packet with its own type:
`action|<verb>` with pipe separated arguments, as a Text (2) or GameMessage (3)
frame. Verified verbs in GrowNest: `enter_game`, `wrench`, `drop`, `trash`,
`dialog_return`, `input`, `respawn`, `join_request`, `quit_to_exit`, `equip`.
There is no "set character data" or "join request" frame; the old code invented
one and sent a variant list the server cannot parse.

### 5.5b The inner GameUpdatePacket — the 56 byte header the old code did not have

The old implementation modelled the inner packet as a bare variant list, which
meant **no tile update, player move or ping was ever processed**. It is now
real:

```
0  1 packet_type     24 4 vector_x  (world pixels)
1  1 object_type     28 4 vector_y
2  1 jump_count      32 4 vector_x2
3  1 animation_type  36 4 vector_y2
4  4 net_id          40 4 particle_rotation
8  4 target_net_id   44 4 int_x     (tile)
12 4 flags           48 4 int_y     (tile)
16 4 float_variable  52 4 extra_data_size
20 4 value           56 .. extra_data
```

`packetType` values and their numbers are in `GameUpdatePacket.hpp::packetType`
and were taken from GrowNest's `src/protocol/packet.rs`. The ones that matter
here: `0` State (player move), `1` CallFunction, `4` SendMapData, `5` tile
update, `6` tile update multiple, `0x0C` tile tree state, `0x0E` item change
object (drops), `0x15` PingReply, `0x16` PingRequest, `0x22` Npc.

`extra_data` is a variant list for most types but the **raw world blob** for
`SendMapData`, which is why `objectData()` returns an empty list rather than
garbage when the parse fails.

`SendTileUpdateDataMultiple` is `x:u32, y:u32, <one tile record>` repeated, with
`x == 0xFFFFFFFF` terminating the run. There is no count prefix. GrowNest's
comment claims there is one; the code does not read one. Trust the code.

**`0x14 SetCharacterState` carries mod state, not a position.** `value` is the
local hack type, `vector_x2`/`vector_y2` are gravity/velocity, and
`jump_count`/`animation_type` are lengths biased by 126 (both references do
`jump_count - 126`). Zephyr used to multiply the last two by 32 and call it a
tile, which put a live bot at tile 128,128 in a 100x60 world — no character drawn,
every click refused. Positions come from `0x00 State` (`vector_x`/`vector_y`
world pixels) and `OnSetPos` only; `Bot::dispatchGameUpdate` no longer handles
0x14.

### 5.5c The ENet host, and the order the login happens in

`enet_host_create(address, peerCount, channelLimit, inBandwidth, outBandwidth)`.
The middle two are **counts**. The old code passed the socket buffer byte sizes
there, which asked for 262144 peers, above `ENET_PROTOCOL_MAXIMUM_PEER_ID`
(`0xFFF`), so the call returned `NULL` every single time and the connection never
reached the network. The values that work, matching GrowNest
`src/bot/core.rs::create_host`:

```rust
peer_limit: 1, channel_limit: 2,
compressor: Some(RangeCoder), checksum: Some(crc32), using_new_packet: true
```

**`third_party/enet` is the game's fork, and it carries a patch of ours.**
Upstream ENet (`lsalzman/enet`) has a four byte header
(`peerID`, `sentTime`) and no checksum; Growtopia's server expects the ten byte
`ENetNewProtocolHeader` (`integrity[3]`, `peerID`, `sentTime`) and verifies a
trailing `enet_crc32` on every datagram, so a vanilla host is not slower, it is
*invisible*: nothing is ever answered and the connect just times out. The
`checksum`, range coder and `usingNewPacket` lines above are what makes us
visible at all. `usingNewPacketForServer` must stay 0 on this side — the server
answers with the four byte header (GTProxy's `Server` only sets
`usingNewPacketForServer`, `src/network/server.cpp:45`), so we have to keep
reading that shape.

Two things in this directory are *not* the same as the other copies of the same
fork on this machine (`GTProxy/lib/enet`, `GTPS/enet_linux`,
`GTBot-JS-master/node_modules/gtenet`, `Luminous-Proxy/ThirdParty/enet`):

- `enet_protocol_send_outgoing_commands` builds the integrity words **per
  datagram**, not once per send pass. The receiver stores `integrity[2]` as the
  peer's nonce and discards a datagram that repeats it (the
  `integrity [2] == peer -> nonce` check in `enet_protocol_handle_input`), so
  generating them once per pass threw away every datagram after the first in
  that pass. A payload larger than the 1392 byte MTU leaves several datagrams in
  one pass, which meant its fragments were never acknowledged and the transfer
  only crept forward when each fragment happened to be first in a pass — a 64 KiB
  send did not arrive within five seconds. Regenerating per datagram keeps every
  datagram distinct and still satisfies the port relations the server checks.
- The integrity words are derived from `currentPeer->address.port`, the port
  actually being sent to, rather than `host->peers->address.port` (peer 0).

Three tests in `tests/NetworkTests.cpp` pin this: `EnetSocket` builds a raw host
configured exactly like `GTProxy/src/network/server.cpp` and drives a real
`EnetSocket` against it, so both the vanilla revert (handshake times out) and
the once-per-pass revert (payload never arrives) fail the suite. Both reverts
were applied and both failures observed.

**The login is a two step conversation, and step one is not a request.** The
server opens with a `ServerHello` (outer type 1) the moment the ENet connection
is up; only then does the client answer, with a Text (2) frame:

```
protocol|225
ltoken|<the ltoken>
platformID|2
```

Each line is `key|value`, and the frame is NUL terminated. The old code skipped
the `ServerHello` and sent a variant list built from an invented "Login" packet
type, which the server could not parse. There is also **no "login accepted"
packet**: neither reference waits for one. A bad ltoken shows up as a
`GameMessage` or as an immediate disconnect, so `performLogin` waits for the
`ServerHello` and then gets out of the way.

A `ServerHello` can be followed by a second one on a different port, which means
a redirect. That arrives as a `CallFunction` named `OnSendToServer` carrying the
new server, port and a `door_id`; the answer is the longer text packet carrying
the refreshed ltoken. `applyRedirectIdentity` rebuilds the `protocol|ltoken|...`
answer from the pipe data (the token is a bare token on the first hop and a pipe
map on later ones), and `performLogin` counts hops. **Verified against the live
server 2026-10-11:** the session was redirected once
(`OnSendToServer` → hop 1) and the second `ServerHello` accepted the login.

### 5.5d The world-entry conversation — enter_game alone buys silence

Live-verified 2026-10-12 on the retail server, and it is the opposite of what a
first reading of the references suggests. Two facts, both paid for:

1. **After `enter_game`, the server sends *nothing* until a `join_request`.**
   With no join_request, a session sat at `logon accepted` for 15 s: no
   inventory, no `OnRequestWorldSelectMenu`, no ping. The reactor was proven
   alive during the silent run (a `pump #N state=2` debug line — 2 is
   `SocketState::Connected`), so the silence is the server's, not a dead pump.
   With a `join_request` sent right after `enter_game`, the inventory (56
   items) arrived ~2.3 s later. The references do not model this because
   their scripts always call warp explicitly; a bot that only sends
   `enter_game` is one nobody ever wrote.
2. **`OnRequestWorldSelectMenu` is the server asking which world, not telling
   us we left one.** The old handler answered `quit_to_exit` — the "leave the
   world" verb, the exact opposite of the question — and the session then sat
   on the menu forever. The correct answer is a `join_request` for the world
   we want; GTBot-JS does exactly this for a pending warp in
   `client.js::_onLeaveWorld`.

So the shape of `Bot::start()` and its handlers. **Changed 2026-10-18 (owner
request): logins no longer send the initial `join_request` — a start stops at
`Connected` ("session established, no world yet"), which `isOnline` treats as
online, and entering a world is an explicit warp.** The auto-join of
`config_.world` was removed from `Bot::start` and from `acceptLogon` (which also
covered the redirected second host); the redirect handler stays in
`Authenticating` instead of arming the tick's join retry. The conversation below
is what a *warp* (or the old login) does:

```
logon accepted  (performLogin answers kLogonAccepted with enter_game)
  └─ explicit join_request (warp)        <- primes the server; without it: silence
        └─ inventory arrives (~2 s)
        └─ OnRequestWorldSelectMenu      <- the actual question
              └─ join_request again      <- the answer it wants
                    └─ SendMapData  ->  Bot::loadWorldData  ->  InWorld
```

`Bot::tick` carries a 30 s `EnteringWorld` timeout (entry time in
`stateEnteredAtMs_`, set by `publishState`) that disconnects with a logged
reason rather than sitting forever. `BotConnection::disconnect` now logs its
reason and detail — before that, every disconnect looked identical in the log.

**Not yet verified live:** the final hop `SendMapData` → `InWorld`. The runs
that should have reached it were soft-limited (see below), so the world parser
has not yet been fed a live world blob through this path. The next live run
needs a cold gap, one bot, and one explicit `bots start 1`.

**Saved bots load on launch and are NOT started** (changed 2026-10-13).
`Application::startup` restores bots from `bots/bots.json` so the Bots table is
populated, but starting them is now opt-in behind `bots.auto_start`, which
defaults to **false**. Opening the app no longer spends a login; you press
Start, or Start all, when you mean to. The old behaviour is one config key away.

The earlier `startAll`-ignores-`start_paused` bug (fixed 2026-10-12) was the
same hazard from a different angle, and the account was already soft-limited by
it before this change. For a Debug smoke test that must not log in at all, point
`ZEPHYR_HOME` at a copy with no saved bots.

**`ZEPHYR_HOME` must reach every component, and until 2026-10-13 it did not.**
`Storage::defaultRoot()` only consulted `ZEPHYR_HOME` and the platform
directory, so several components that build their own `Storage(defaultRoot())` —
`BotManager::load`/`save` (bots.json), `LuaManager` (scripts/), `Config`,
`License` — so `--root <copy>` moved logging, config and items to the copy while
bots and scripts stayed on the real `%LOCALAPPDATA%\Zephyr`. That is a split
brain: a run against a copy would read the real bots.json and then **write it
back**, which is how a saved bot was lost during testing.

`Storage::setDefaultRoot()` now exists and `Application::startup` calls it
before the first path is consumed. If you add a component that persists
anything, do **not** call `Storage::defaultRoot()` before startup has run — take
the root from the context or call `defaultRoot()` *after* the override is set.

Related: the logger buffers, so a launch killed with `Stop-Process` writes an
empty log. Close the window properly (post `WM_CLOSE`) before reading
`logs/zephyr.log`, or the evidence is not there.

Reference implementations for this conversation:

| File | What is in it |
| --- | --- |
| `Project/GTBot-JS-master/src/client.js` | `warpTo` (~567), the `enter_game` handler (~790), `_onLeaveWorld` (~864) |
| `Project/Mori/src/bot/core.rs` | `OnSuperMainStartAcceptLogon…` (~1468), `OnRequestWorldSelectMenu` (~1530), `warp` (~2788) |
| `Project/Lucifer v2.86/` | **Themida-packed native x64** (`.themida`/`.boot` sections, no CLR directory). Not decompilable; `login.json`/`pack.json` are configs only. Do not spend time there. |

There is temporary debug instrumentation that should be removed once world
entry is verified end-to-end: `BotConnection::pumpCount_` and the `pump #N
state=N` log line in `pumpOnce`. The join/disconnect INFO logs stay — they are
the diagnostics that found all of the above.

- `Bot::punch` sends item id 18, which the live capture shows is the **fist**
  (`actionId::kFistItemId`), not the wrench — the local constant
  `kWrenchItemId` is a misnomer kept only for its call sites.
- `scripts/pickaxe-dirt-break.lua` is the place/break test script: it punches a
  3x3 in front of the bot empty, places one dirt per tile, then punches it back,
  checking `getTile` between steps. It is the one to run against a live server
  to exercise the tile-action codec. There is no lua binary on this machine; a
  throwaway `cl` linked against `vcpkg_installed\x64-windows-static\lib\lua.lib`
  running `luaL_loadfile` is how a Lua chunk is syntax-checked here (the same
  check `ScriptingTests` does for `examples/lua/all-api.lua`).

### 5.5e Real-client tile action codec — VERIFIED against a live capture

`docs/packet-capture.md` holds the hex. The load-bearing facts:

- A tile action is `type=3` (value = acting item, tile in int_x/int_y, player in
  vector) followed by `type=0` State with `kTileChange|kPunch|kStanding` =
  **0xA20**, or `kTileChange|kPlace|kStanding` = **0xC20**, whose value is the
  placed item id (0 when punching). `actionId::kFistItemId` is **18**.
- S2C `type=3` (net_id = actor) is the only tile-change signal: types 5/6 never
  arrive, and 8/12 arrive with no extra data. `Bot::applyTileChangeEcho` handles
  it for placements only.
- Collect: the client puts the uid in `int_x`; Mori/GrowNest put it in `value`.
  `objectActivate` sets both.

### 5.6 Ping

The server sends `packetType 0x16` with `value` = its own elapsed millisecond
counter. The client answers with `packetType 0x15` carrying its own counter.
The difference is the latency estimate, which is how the game itself derives
ping. Implemented in `Bot::answerPingRequest`; the session clock is
`BotConnection::elapsedMs()` and samples are smoothed in `recordPingSample`.

This is a difference between two independently started monotonic clocks, so it
is an estimate and can read 0 on a very fast link. Do not present it as an exact
round trip. It is real protocol data, not a synthesized number.

### 5.7 Sprites, trees and avatars

- Sprite rect = `(textureX * 32, textureY * 32)`.
- `renderType` decides the neighbour variant. The two lookup tables
  (`kLut4Bit`, `kLut8Bit`) live in `src/Game/Render/SpriteAtlas.cpp` and are
  ported from the GrowNest web renderer. DIRECT8 uses bit0 topLeft, bit1 top,
  bit2 topRight, bit3 right, bit4 bottomRight, bit5 bottom, bit6 bottomLeft,
  bit7 left. DIRECT4 uses bit0 top, bit1 left, bit2 right, bit3 bottom.
  HORIZONTAL/CAVE_PLATFORM: right and left. VERTICAL: top and bottom.
  RANDOM: `abs(x*7919 + y*7919) % 4`, stable per position. An `isOn` tile adds
  one column.
- **Trees:** an ODD item id is the seed, its partner tile is `id - 1`. The seed
  itself carries `treeBaseSprite` (trunk) and `treeOverlaySprite` (leaves), both
  read from `tiles_page1.rttex`, row 19 for the trunk and row 18 for the
  leaves, each multiplied by `baseColor` / `overlayColor`. GrowNest's minimap
  looks up `id + 1` for the tree, which is **wrong** — verified against the real
  file, where item 3 (Dirt Seed) shares `textureX/Y` with item 2 (Dirt), not
  with item 4. The renderer uses the seed's own sprite fields and never needs the
  partner at all.
- Tinting multiplies RGB per channel and leaves alpha alone, and skips fully
  transparent texels so an edge cannot pick up a halo. White is a no-op.
- **Avatars:** the `avatar` pipe map of `OnSpawn` carries `skinColor`,
  `hairColor`, `punchID` and `clothing0`..`clothing9`, in the order
  hair, shirt, pants, feet, face, hand, back, mask/head, necklace/charm,
  ances. That numbering is verified from GTPS (`MintSource/MintPlayer/player.go`
  and `MintSource/MintServer/avatar_helpers.go`). The **layer order the renderer
  draws them in is not verified** — no reference decodes it.
  `WorldCanvas::drawCharacter` uses back, ances, feet, pants, shirt, hand, face,
  hair, mask, necklace, which is plausible but unconfirmed, and the comment in
  the source says so. If avatars look wrong, fix the order, not the slot
  mapping — and do not "fix" it without a screenshot of a real player. The
  compositing is what draws a player; the per-bot colour marker is only the
  fallback (`blocksOnly`, an empty avatar, or a clothing atlas that is not on
  disk — cosmetic pages are **not** embedded). See the world-view block at the
  top for the verified captures.
- A tile whose atlas is missing draws a flat block whose colour is a pure
  function of the item id, with the **real id printed on it** when there is
  room. That is the honest fallback; never substitute a guessed sprite.

### 5.8 Mirroring a tile (`flippedX`) — VERIFIED against the backend source

`Tile::isFlippedX()` (flag `0x0020`) is now applied. The implementation is one
line in `WorldCanvas::addSprite`: **swap `uvMin.x` and `uvMax.x`**.

That is not a trick that merely happens to work; it follows from two facts read
out of the vendored ImGui, both re-checkable:

- `imgui_impl_dx11.cpp` uses a **pass-through vertex shader**: the HLSL assigns
  `output.uv = input.uv` (`:480`) and the pixel shader samples with
  `texture0.Sample(sampler0, input.uv)` (`:533`). UVs therefore reach the sampler
  unmodified and the rasteriser interpolates them linearly across each triangle.
  There is no clamp, no `abs`, and no assumption that `uv_min.x <= uv_max.x`.
- `ImDrawList::PrimRectUV` only assigns the four corner UVs
  (`uv_b = (uv_c.x, uv_a.y)`, `uv_d = (uv_a.x, uv_c.y)`). It never inspects or
  normalises them. `AddImage` just forwards to it.

So a rect whose `uv_min.x` is **greater** than its `uv_max.x` samples the same
texels in reverse order: an exact horizontal mirror, in **one draw call**, with
no second texture, no scissor change, and no extra memory. The other two options
the brief offered are strictly worse here — a mirrored copy of the atlas doubles
VRAM per atlas (8 MB for a 1024x1024 RGBA sheet, times the cache), and "draw
twice and clip" doubles the draw calls on the hottest loop in the renderer while
perturbing the scissor rect the backend sets per clip rect.

Applied to the background, the foreground and the tree composite. It is **not**
applied to dropped items, players or the placeholder blocks: the wire format
carries the flag on tiles only, so there is nothing to apply it to.

### 5.9 The web login handshake — VERIFIED against a live capture

Growtopia does not accept credentials posted to a game server. The real client
runs four web steps first, and the game server only ever sees the `ltoken` they
produce. Reference: GrowNest, MIT licensed (Copyright (c) 2026 GrowNest),
`src/net/{server_data,dashboard,login}.rs` and `src/protocol/crypto.rs`.

```
1. POST https://www.growtopia1.com/growtopia/server_data.php
   form: platform=0 & protocol=225 & version=5.59
   UA:   UbiServices_SDK_2022.Release.9_PC64_ansi_static
   -> pipe-delimited "key|value" lines, terminated by RTENDMARKERBS1001
      yields: server, port, loginurl, meta   (beta_* and #maint are skipped)

2. POST https://{loginurl}/player/login/dashboard?valKey=40db4045f2d8c572efe8c4a060605726
   body: pipe format "key|value\n", NOT percent-encoded, carrying klv/fhash/rid/hash
   -> the Growtopia link, found by the onclick="optionChose('Grow')" attribute

3. GET  the entry URL -> scrape input[name=_token]
   POST https://login.growtopiagame.com/player/growid/login/validate
   form: _token, growId, password
   -> JSON {"token": "..."}   (a refusal is HTML, not JSON)

4. POST https://login.growtopiagame.com/player/growid/checktoken?valKey=...
   form: refreshToken, clientData      -> a renewed ltoken
```

**Constants:** `protocol=225`, `version=5.59`, `fhash=-716928004`,
`valKey=40db4045f2d8c572efe8c4a060605726`.

> The version string is the thing that goes stale, and it goes stale fast.
> Verified against the live server on 2026-10-11: `227/5.55` (GTBot-JS defaults)
> and `225/5.51` (Mori, `src/constants.rs`) both answered the login with
> `action|set_url` "Download Latest Version" + `action|logon_fail` (update
> required) — 5.55 shipped 2026-08-20 and 5.51 shipped 2026-07-09, while the
> current client is **5.59** (Steam/APK release 2026-10-05). Protocol 225 is
> stable across all current docs (grow-docs, GTProxy config, Mori). When this
> fails again with "Download Latest Version", bump `gameVersion` to the current
> release, keep `protocol` at 225, and do not touch the rest. The `computeKlv`
> known answer below still uses the 227/5.55 literals because that test pins the
> *algorithm* with fixed inputs, not the defaults.

**A 403 from `server_data` is not a stale version, and retrying cannot fix it.**
Measured 2026-10-22: after a burst of logins, `POST
https://www.growtopia1.com/growtopia/server_data.php` — and that host's `/` —
answered **403 Access Denied** (`errors.edgesuite.net` reference) for every
version and every header combination, while `www.growtopia2.com` answered **200**
for the same request from the same IP in the same minute. The block is per
**host and IP**; it lifts on its own. The client's answer is the alternate host:
`GrowtopiaAuthenticator::fetchServerDataWithFallback()` is the single definition,
and **every session path must use it** — the `tokenOnly()` and provider-token
branches of `BotConnection::connect` did not, so a Google-created bot failed
where a password bot logged in. `ProxyPanel`'s probe is the deliberate exception
(it measures the proxy, so it must ask the primary only). A version bump shows up
as HTTP **200** with `action|set_url` "Download Latest Version" in the *game*
login, which is a different failure at a later step.

**`growtopiaHash(s)`** is rotate-left five over the bytes **plus a NUL
terminator**, seeded `0x55555555`, returned as `int32_t`. Dropping the
terminator gives a different number and the login is refused — this is the
single easiest detail to get wrong.

**`computeKlv`** is `md5u` of nine concatenated pieces, and the nesting is
*not* uniform: version and rid are double-MD5'd, protocol is triple-MD5'd, and
the hash is double-MD5'd over its decimal form. The five keys are in
`GrowtopiaLogin.cpp`. Known answer, cross-checked against an independent
transcription of the reference:
`computeKlv("5.55","227","0123456789ABCDEF0123456789ABCDEF",0)` ==
`DA4FE7B59D9221BBF749292F6F602940`.

**Captured 2026-09-29 from growtopia1.com:** `server|213.179.209.175`,
**`port|17049`** — not 1701 — and the server was reporting maintenance. The
live body is in `GameTests` as `GrowtopiaLogin.parsesALiveServerDataBody`.

**Then, and only then, ENet:** `connect(server:port, 2 channels)` and
`protocol|{proto}\nltoken|{token}\nplatformID|2\n`.

=====================================================================
6. WHERE THINGS LIVE
=====================================================================

| Concern | File |
| --- | --- |
| items.dat loader, item definition, enums | `src/Game/Items/ItemDatabase.{hpp,cpp}` |
| web login handshake, KLV, response parsers | `src/Game/Net/GrowtopiaLogin.{hpp,cpp}` |
| running the handshake (network half) | `src/Bot/GrowtopiaAuthenticator.{hpp,cpp}` |
| finding the game's install on disk | `src/Game/Render/AssetLocator.{hpp,cpp}` |
| clothing slot table (shared by items and players) | `src/Game/Items/ClothingSlot.{hpp,cpp}` |
| the game's text colour palette, run splitting, `colorStripped` | `src/Game/Text/ColorCodes.{hpp,cpp}` |
| rich-text log painter (wrapping + the one-row `maxWidth` mode) | `src/UI/UIWidgets.cpp` (`growtopiaText`) |
| world model, tile parsing, dropped items, npcs | `src/Game/World/World.{hpp,cpp}` |
| per bot world wrapper | `src/Bot/World/BotWorld.{hpp,cpp}` |
| RTTEX decode | `src/Game/Render/Rttex.{hpp,cpp}` |
| sprite rects, connection rules, tree and sprite compositing | `src/Game/Render/SpriteAtlas.{hpp,cpp}` |
| D3D11 texture cache (SRVs), LRU, load budget | `src/UI/Render/AtlasTextures.{hpp,cpp}` |
| the map itself | `src/UI/Components/WorldCanvas.{hpp,cpp}` |
| game update packet codec, pipe map parsing | `src/Protocol/GameUpdatePacket.{hpp,cpp}` |
| outer frame: message type, text, de-framer | `src/Protocol/GamePacket.{hpp,cpp}` |
| variant encoding (the wire's type numbers) | `src/Protocol/Variant.{hpp,cpp}` |
| outer message types and CallFunction names | `src/Protocol/PacketTypes.hpp` |
| bot credentials and the resulting session | `src/Bot/BotCredentials.{hpp,cpp}` |
| per bot world state and packet handling, ping reply | `src/Bot/Bot.cpp` |
| session clock and ping smoothing | `src/Bot/BotConnection.{hpp,cpp}` |
| seed-cycle farming, world rotation, replant | `src/Bot/Farming/FarmingEngine.{hpp,cpp}` |
| no-tile farming (break a block, never place one) | `src/Bot/Farming/NoTileFarming.{hpp,cpp}` |
| theme / palette | `src/UI/UITheme.{hpp,cpp}` |
| the top navigation bar, page helpers, forms | `src/UI/UIChrome.{hpp,cpp}` |
| the Settings page (license, updates, preferences) | `src/UI/UIManager.cpp` (`drawSettings`) |
| shared widgets (cards, chips, badges, empty states) | `src/UI/UIWidgets.{hpp,cpp}` |
| the World page and its inspector | `src/UI/Panels/WorldPage.{hpp,cpp}` |
| license payload parsing, signature verification, bot cap | `src/Core/License.{hpp,cpp}` |
| code exchange with the license server | `src/Network/LicenseClient.{hpp,cpp}` |
| restore, redeem, sign out; shared by gate and popup | `src/Network/LicenseService.{hpp,cpp}` |
| the compiled public key (the private key is not here) | `src/Core/LicenseKeys.hpp` |
| crash handler: stack trace, registers, modules, minidump | `src/Core/CrashHandler.{hpp,cpp}` |
| the login gate | `src/UI/UIManager.cpp` (`drawLicenseGate`) |
| license popup, redeem, offline envelope, sign out | `src/UI/LicenseDialog.{hpp,cpp}` |
| the global log page (filter, pause, export, timestamps) | `src/UI/Panels/ConsolePanel.{hpp,cpp}` |
| HTTP cookies | `src/Network/CookieJar.{hpp,cpp}` |
| HTTP proxy routing (all bot web traffic) | `src/Network/HttpClient.cpp` (`openTransport`) |
| SOCKS5 UDP ASSOCIATE relay for ENet | `src/Network/Socks5UdpRelay.{hpp,cpp}` |
| the process-wide login gate | `src/Bot/LoginGate.{hpp,cpp}` |
| ASCII world render for headless mode | `src/Game/Render/AsciiWorld.{hpp,cpp}` |
| text inputs bound to a std::string | `src/UI/UIWidgets.cpp` (`textField`) |
| action pacing: delays, jitter, the one gate | `src/Bot/ActionPacer.{hpp,cpp}` |
| auto collection and the preset registry | `src/Bot/Automation/Presets.{hpp,cpp}` |
| the proxy pool and its assignment | `src/Bot/ProxyPool.{hpp,cpp}` |
| the periodic proxy health check | `src/Bot/ProxyHealth.{hpp,cpp}` |
| the SOCKS5-outbound proxy page | `src/UI/Panels/ProxyPanel.{hpp,cpp}` |
| the OS folder picker (ADM-6) | `src/UI/UIWidgets.cpp` (`pickFolder`) |
| SPKI pinning and the handshake check | `src/Network/TlsSocket.{hpp,cpp}` |
| the client identity both logins draw from | `src/Game/Net/GrowtopiaLogin.{hpp,cpp}` |
| browser Google sign-in pane (WebView2) | `src/UI/Login/GoogleSignIn.{hpp,cpp}` |
| the per-bot proxy link status resolver | `src/Bot/BotProxyStatus.{hpp,cpp}` |
| the fetched Google entry URL + ltoken handoff | `BotsPanel::startGoogleSignIn`, `BotManager::createFromToken` |
| Lua `addBot(details)` | `src/Scripting/Bindings/UtilAPI.cpp` |
| exe-directory lookup (for `scripts/` beside the exe) | `Storage::executableDirectory` (`src/Core/Storage.{hpp,cpp}`) |

### Three ways to break the Growtopia login

Every one of these was live, and all three showed up as the same two log lines
with no reason attached.

**1. `unexpected eof` is a close, not a failure.** `TlsSocket::receive` treated
OpenSSL's `SSL_ERROR_SYSCALL` + "unexpected eof while reading" as a hard error.
Growtopia's load balancer tears the connection down after a complete 302 without
sending `close_notify`, so a response that had fully arrived was discarded and
reported as "the dashboard could not be reached". Matched on the reason *string*,
because the SSL_R_ constant is not named the same across OpenSSL 1.1 and 3.x.
A genuine reset still reports an error.

**2. A 301/302 must become a GET.** `HttpClient::perform` re-sent the POST to the
redirect target with its body intact. Growtopia's dashboard answers POST with 302
to a route that only answers GET, so it replied **405 Method Not Allowed** — for
a request a browser completes. 307 and 308 keep the method and the body, because
those codes exist to say "only the URL moved".

`perform` now works on a local copy of the request. It takes a `const
HttpRequest&`, and rewriting the method in place would leave the caller's object
downgraded to a GET by a call they made once.

**3. The ltoken lives in a `Location` header, not in the body.** A successful
`login/validate` answers **302** to `/player/growid/login?token=<percent-encoded>`.
The old code looked for JSON in the body, so it never saw the success case and
reported "login refused: unexpected reply" for a login that had worked. The
redirect must therefore **not** be followed on that one request — following it
replaces the answer with an HTML support page carrying no token. The dashboard is
the opposite: its 302 *is* meant to be followed.

`game::tokenFromRedirectHeader` reads the token and percent-decodes it. Decoding
matters: an undecoded token is the wrong string and the ENet login refuses it
later with nothing pointing back here.

### Never hand ImGui a std::string

**This is the rule that broke the whole bot form, and it is the one thing in the
UI section worth reading before touching a panel.**

ImGui's text widgets take a raw `char*` and a buffer size. They write into that
buffer and **never update the length of whatever owns it**. Handing them a
`std::string`'s `data()` and `capacity()` therefore produces text that appears on
screen while the string still reads as empty:

```cpp
// WRONG. The text shows up. username_.empty() stays true forever.
ImGui::InputTextWithHint("##growid", "Grow ID", username_.data(), username_.capacity() + 1);
```

Every field of the bot form did this. Typing a Grow ID and a password filled the
widgets on screen, and the panel kept saying "Enter a Grow ID and a password" with
the Create button disabled — because `haveCredentials` is `!username_.empty() &&
!password_.empty()`, and both strings were still empty. No error, no assertion,
nothing in a log. It reads as the user failing to type.

`UIWidgets::textField`, `passwordField` and `textArea` are the fix: they copy the
string into a real local buffer, let ImGui own that, and **assign** the result
back. Assigning is the part that matters — writing bytes into a string without
changing its size is what left the original bug in place.

**Do not inline an `InputText` call in a panel.** Use the helpers. There were
fourteen such calls across five panels and every one of them was wrong.

Two related things:

- `UIManager::licenseCode_` was `char[33]` — exactly the length of a licence
  code. A paste of anything longer was a stack overflow. It is 64 now, and the
  reason is written next to the declaration.
- The Show/Hide button next to a password is a **flag on the same widget**, not a
  second widget. A second field would have its own empty buffer, and revealing a
  password would show nothing.

`tests/UITests.cpp` drives the real widgets through a headless ImGui context —
see section 1 for how it is built and its two sequencing rules.
`Core/UiSources` is a grep over `src/UI` for a `.data()` and a `.capacity()` near
an `InputText`. It cannot prove the fix works, which is what `UITests` is for,
but it catches the mistake the moment someone writes it again.

### Gotchas in the automation layer

- **A paced-out action must never be counted as a failure.** `pacedOut(status)` is
  the only thing separating "wait and retry" from "give up", and every task that
  acts has to check it. Miss it once and pacing turns into a retry storm, which
  is worse than no pacing at all.
- **An index that advances before its action went out is a silent skip.** This
  bit `ReplantTask` the moment pacing existed.
- `ZEPHYR_SOURCE_DIR` is defined per test project in `vs\*.vcxproj` so a test
  can reach files in the source tree. Test binaries run from `build-vs\x64\<cfg>`,
  so nothing relative works.
- The Lua examples are checked by **compiling** them (`luaL_loadbuffer`), not
  running them: running needs a bound bot and a loaded world, and a runtime
  failure there would be indistinguishable from a script written for a different
  situation.
- `LuaScript::run` returning success only means the chunk neither errored nor was
  interrupted: a chunk that yields inside `sleep()` and one that returns both
  come back that way. `LuaScript::refreshFinishedState` is what turns that into a
  state — Running while the runtime is `suspended()`, or the script has an event
  handler, or a live timer; Stopped once none of those hold, which is what makes a
  script that ran once show `stopped` instead of sitting there with a Stop button.
  Anything that acts on the state should use `state()`/`runtime->suspended()`, not
  the run result. Hot reload does.
- A timer is rescheduled when it fires: a one shot `after()` is marked dead, a
  repeating `every()` moves to its next deadline. Without that the entry stayed
  due and fired on every frame.

### Threading

`World` guards its tile array with a `std::shared_mutex`. Network writes take
the write lock inside `parse` / `applyTileUpdate` / the entity mutators. The
UI takes **one** read guard for a whole visible rectangle — do not lock per
tile, the draw calls cost more than the lock. `isWalkable` and `canTraverse`
deliberately do **not** lock, so a bulk caller holds a guard itself
(`Pathfinder::find` does).

`World` and `ItemDatabase` are neither copyable nor movable, so tests and
factories hand them out as `std::unique_ptr`.

`EventBus::subscribeDeferred` exists but still has no callers; the UI reads
worker-written state by taking a snapshot copy under a lock, the way
`ConsolePanel` and `ProxyPanel` do. Follow that pattern rather than inventing a
new one.

Two worked examples of that pattern, both new:

- The login gate (`LoginController::beginSignIn`), the license popup
  (`LicenseDialog::beginExchange`) and the license card's redeem all publish an
  HTTP result through a `std::shared_ptr` slot holding a mutex and an atomic
  `finished` flag, and all capture the `LicenseService` **by value**. A worker
  holding a raw `UIManager*` or a raw service pointer is a use-after-free waiting
  for the user to close the window mid request. `LicenseDialog::poll` is also
  called before its open check, so a request that lands while the popup is
  closed is drained instead of lost.

=====================================================================
5.10 PROXYING — every byte of a bot's session goes through one proxy

This is the highest-value section for a reader who only reads one. Getting it
wrong leaks the user's IP to Ubisoft while the UI says it is proxied, which is
worse than having no proxy at all.

**The requirement.** A bot's traffic is *two* things, and for a long time only
the second was proxied:

| Traffic | Transport | What carries it |
| --- | --- | --- |
| The four web login steps | HTTPS/TCP | `HttpClient`, and now the SOCKS5 tunnel |
| The game session | ENet over UDP | `EnetSocket`, and now a local UDP relay |

GTBot-JS proxies the ENet half and leaves the web steps on the global `fetch`,
so the account's real IP reaches Ubisoft's web servers while the game traffic
appears to come from elsewhere. Zephyr proxies both halves, per bot.

**Where each half is wired:**

- `Bot::applyConfiguration` copies `BotConfig::proxyHost/Port/User/Password` into
  `ConnectionSettings::socks5` and sets `useSocks5`. Per bot, not global: the
  point of many bots is that each presents a different address.
- `BotConnection::connect` hands the same options to `GrowtopiaAuthenticator`,
  which sets them on the `HttpClient` used for all four steps.
- `BotConnection::connect` also starts a `Socks5UdpRelay` and points ENet at
  `relay_.localEndpoint()` instead of the game server.

**The UDP relay, and why it is shaped this way.** ENet speaks raw UDP, which a
TCP-only SOCKS5 proxy cannot carry. RFC 1928 UDP ASSOCIATE solves it with a
separate control connection that hands back the address of a UDP relay:

```
ENet ──UDP──▶ 127.0.0.1:<ephemeral>   (relay_)   ──┐
                                                   ├─ SOCKS5 proxy ─▶ Growtopia
       ◀──UDP── 127.0.0.1:<ephemeral>   (reply_)  ──┘
```

Three properties are load-bearing, and each was learned by breaking it:

1. **The control TCP socket is held open for the whole session.** Closing it ends
   the association at the proxy, and every ENet packet after that is dropped. It
   is the single easiest way to get a session that connects and then silently
   stops moving. `Socks5UdpRelay::stop()` joins the pump before closing it.
2. **Two loopback sockets, not one.** The proxy's relay sends replies to
   whatever source address it saw in the zero-length announcement. With one
   socket, a reply arrives on the same socket ENet sends from and is therefore
   indistinguishable from a packet ENet sent — so every reply gets wrapped and
   sent back to the proxy, forever. Two sockets make direction a property of
   the descriptor.
3. **The announcement is sent from the reply socket, and that socket stays open.**
   Announcing from a throwaway socket leaves the proxy with a dead return path:
   the session looks connected and receives nothing.

**Fail-closed (`F-24`).** `BotConnection::connect` returns an error when
`relay_.start` fails, and `HttpClient::openTransport` returns an error when the
tunnel fails. Neither falls back to a direct connection. A silent fallback is an
IP leak with a success message attached.

**DNS goes through the proxy too.** `socks5Handshake` sends a host *name* as
ATYP 0x03 rather than resolving locally, which is what curl's `socks5h://` does.
Resolving here would issue the DNS query from the real IP, leaking the very
thing the proxy was configured to hide.

**Two bugs in this area that were found and fixed; do not reintroduce them.**

- `socks5Handshake` used the non-blocking `Socket::receive` and treated a `0`
  return as "the proxy closed the connection". A non-blocking read returns `0`
  for *no data yet*, so the whole handshake raced and failed on its first read.
  It uses `receiveBlocking` now, with the per-call slice clamped to the caller's
  remaining budget.
- The connect request built the IPv4 address by slicing the string at fixed
  three-character offsets (`substr(i*3, 3)`). The octets are not at fixed
  offsets — `"127.0.0.1"` puts the last one at character 9 — so it sent garbage.
  It uses `inet_pton` now. It only ever worked because nothing tested it.

**Do not store a native descriptor as `void*`.** `reinterpret_cast<intptr_t>`
then back to an int turns "no socket" (`nullptr`) into descriptor **0**, which
is a valid open file. `Socks5UdpRelay` holds `std::optional<NativeUdpSocket>` for
this reason. In the test suite the symptom was the listener mysteriously dying,
because its teardown closed whatever had landed on fd 0.

Tests: `NetworkTests.cpp`, `Socks5Server` / `TcpOnlySocks5Server` /
`UdpSocks5Server` are in-process SOCKS5 servers; the round-trip test sends a
datagram through the association and checks it comes back, which is the only way
to know the relay carries anything rather than merely being established.

5.11 THE LOGIN GATE — why a bot login is not a loop

Growtopia soft-blocks an account that logs in too often, and a soft block
retried hard enough becomes a **24 hour lock on the account**. Fifty bots
started at once is exactly that traffic pattern. So the pacing is shared across
bots rather than living inside one bot's reconnect loop, because what the server
counts is per account.

`Bot/LoginGate.{hpp,cpp}` is that gate. One process-wide instance
(`BotConnection::sharedLoginGate()`); a second gate would defeat the serialisation,
which is the entire point.

| Rule | Value | Where it comes from |
| --- | --- | --- |
| Attempts are serialised | one at a time | — |
| Backoff after a transient failure | 3 s, then 15 s from the third | GTBot-JS `lib/bot_auth.js` |
| Transient failures before giving up | 8 | same |
| A soft block waits | 60 s | same |
| Soft blocks before giving up | 3 | same |

**Do not lower the 60 s.** GTBot-JS arrived at it by getting itself soft-blocked
with a shorter one, and its `AGENTS.md` warns against it explicitly. It is not
padding; it is the difference between a slow recovery and a locked account.

`Exhausted` and `WrongCredentials` are **terminal**. Retrying either is how a
bot locks an account it simply has the wrong password for.

The gate's clock and wait are injected, so the whole schedule is verified in
microseconds instead of by spending 15 real seconds. That is what
`LoginGate.*` in `CoreTests.cpp` does, with a `FakeClock` whose `wait` jumps to
the deadline it was given and throws if asked too many times — so a gate that
spins on a turn which never comes fails the test rather than hanging it.

**The wait is charged to the next `acquire()`, not to `report()`.** `report`
only records the outcome and pushes the deadline out; the caller discovers the
cost when it asks for its turn. Two tests pin that split down.

### 5.12 The cookie jar

The login endpoint answers **HTTP 419** without a session cookie, even when the
CSRF token in the body is correct, and the response body never mentions it. The
cookie is set by the page fetch in step 3 and has to be on the form post in the
same step, so `GrowtopiaAuthenticator` uses **one** `HttpClient` for all four
steps and the jar lives on that client.

`Network/CookieJar` is enough RFC 6265 to be correct for a handshake: domain
suffix matching at a label boundary, path prefix matching, `Max-Age` and
`Expires`, deletion on a past expiry. `Secure`, `HttpOnly`, `SameSite` and
`Priority` are parsed and ignored — none of them change what a non-browser
client should send, and honouring `Secure` wrongly would drop a cookie the login
needs. A `Domain` the host is not part of makes the whole cookie invalid rather
than host-scoped, which is what RFC 6265 §5.3 step 6 says.

`HttpResponse` carries a `setCookies` **vector** alongside the header map, because
a response routinely sets more than one cookie and folding them into a
name-keyed map silently drops whichever came second.

### 5.13 ASCII world rendering (no longer reachable)

`--world`/`--headless` were removed with the rest of the CLI (see the top of
this file), so `AsciiWorld` is no longer reachable from any entry point. It is
kept because the code and its tests are correct and a future headless mode could
want it; do not mistake it for a live feature.

`Game/Render/AsciiWorld.{hpp,cpp}` follows GTBot-JS's `game/minimap.js` closely
enough that the two can be compared side by side — that is the point: a
behaviour difference should show up as a different glyph, not as an argument.

The glyph table is deliberately coarse: item ids are thousands deep, so tiles
map to a small set of marks by category. Anything unmapped falls back to a
generic block. A renderer that pretended to more precision would make a
screenshot look authoritative when it is a guess.

`renderAsciiWorld` takes **one** read guard for the whole grid. Per tile would
mean a few hundred shared locks per frame and would interleave with tile update
packets, giving a frame that is half old and half new.

`Application::buildWorldSignature` is what stops an unchanged world being
redrawn every tick: it is a short string that changes exactly when the render
would differ. Rendering to find out whether anything moved is the work the
comparison exists to avoid.

5.14 ACTION PACING — the part that keeps the fleet out of trouble

Twenty bots that each act every 500ms produce a burst pattern the server can
attribute. Jitter is not decoration: it is what stops every bot in the fleet from
looking like the same bot. Mori (`src/bot/core.rs`) sleeps a flat `place_delay`
after every action and therefore synchronises its whole fleet; we randomise.

`Bot/ActionPacer.{hpp,cpp}` owns five clocks — Walk, Tile, Chat, Inventory,
Warp — each with its own base delay and a shared jitter window. They are
separate on purpose: one shared timer would mean a bot mid-walk could not say
anything for half a second. **Warp is the fifth** (added 2026-10-13, default
3000 ms) and is the slowest on purpose: a burst of `join_request`s is a burst of
world *loads* on the server, not movement, and reusing Walk's 500 ms would let a
rotation loop ask for a new world twice a second.

**The gate is one function.** `Bot::gate(ActionKind)` is called by `moveTo`,
`sendTileAction` (which covers place, punch and collect), `say`, `drop`,
`wear`, `collectObject` and `warp`. Nothing else sends a rate-limited packet. A
refusal happens *before* anything is sent, so a refused action never
half-happens.

**A refusal is not a failure.** It returns `BOT_ACTION_RATE_LIMITED` carrying
`retry_after_ms`, and `pacedOut(status)` in `BotActions.hpp` is how a caller
tells the two apart. Every automation task that acts returns `TaskState::Waiting`
on a refusal and retries next tick, because nothing was sent and the target is
still valid. Getting this backwards is what would turn a pacing refusal into a
failed task and then a retry storm.

Two subtleties that cost real time:

- `walkTo` is a loop over `moveTo`, so a paced-out step ends the walk
  mid-path. That is fine and it is why it returns the refusal rather than an
  error: the player's position advanced, so the caller's retry recomputes the
  path from where the bot actually is.
- `ReplantTask` only advances `index_` after an action actually went out. A
  paced-out place leaves the tile in front of the cursor, or the bot silently
  skips tiles.
- **`WorldRotationTask` had both of those bugs at once** (fixed 2026-10-13): it
  called `joinWorld` directly, which bypasses the gate entirely, and it
  advanced `index_` *before* checking whether the warp succeeded — so every
  refused world was silently skipped and the rotation drifted out of sync with
  the bot. It also used to send a redundant join on `start()`. It now warps
  through `Bot::warp`, waits on a paced refusal without moving the index, and
  only positions its index on start.

### 5.14b WARPING a bot

`Bot::warp(world, remember)` is the user-facing world transition;
`joinWorld` is the wire primitive and is what the *login* flow calls, because a
join there is not a verb the server rate limits the same way — the login gate
(5.11) already paces that. Three things make `warp` different, and all three
matter:

1. **It refuses unless the bot is online** (`isOnline(state)`). A join_request
   written from a disconnected bot would "succeed" at the socket level and then
   be answered by nothing, which reads as a hang rather than a refusal.
2. **It refuses a warp to the world the bot is already in**
   (`BOT_ALREADY_IN_WORLD`). The server would answer with a full world load of
   the world it is standing in, costing seconds and respawning the player for
   nothing. This is a distinct error code from the state refusal on purpose:
   the fixes are different ("start it first" vs "pick a different world"), and
   a user told the wrong one retries the same warp.
3. **It rides the Warp pacer clock**, so a rotation or a script loop cannot
   stack world loads.

It also **cancels running automation**, because every task caches tile lists and
player positions from the world it started in — leaving them running means the
task farms coordinates in a world that no longer exists, which looks like a
working bot doing nothing.

`canWarp()` is the same checks with **no side effects**: it peeks at
`pacer_.readyAt()` instead of consuming the slot and sends nothing. It exists
because the World page's *Warp* button needs to decide whether to enable itself
and what its tooltip should say, and the obvious way to do that — call `warp`
and see whether it worked — is a UI that warps the bot while merely looking at
it.

**World names are validated for printable ASCII, not just length.** A name
travels inside a newline-delimited pipe packet (`action|join_request\nWORLD\n`),
so a name containing `\n` does not arrive as a world, it arrives as a *second
action line* and the caller has gained the ability to send arbitrary verbs.
`joinWorld` only checks the length; `warp` is the hardened door.

Three entry points, all going through the same checks so they refuse
identically: the World page toolbar, `bots warp <id> <world>` /
`bots warp all <world>`, and the Lua `bot:warp(name)` / `bot:join(name)`. The
`remember` flag defaults to true only for the UI; the command and the script pass
false, because typing a world once should not silently move where every future
reconnect lands.

`Bot::reconnect` calls `pacer_.reset(nowMs())`. Carrying the deadlines across a
reconnect would make the first action of the new session refused for a delay
that has no reason to still apply.

Pacing is per bot (`BotConfig::pacing`), persisted to `bots.json`, and editable
on the bot detail page. `setSeedForTesting` exists so the schedule is verifiable
in microseconds; production seeds from `std::random_device`, because two bots
sharing a seed would defeat the entire class.

### 5.15 Presets and automatic collection

`Bot/Automation/Presets.{hpp,cpp}`. Two things in one file because the preset is
a list of tasks and the collection task is one of its entries.

**`AutoCollectTask` exists because farming could not pick things up.**
`FarmingTask` harvests a tile and only collects by standing on it, which is why
a farm leaves half its yield on the floor.

The packet is the part that is not guessable: `ItemActivateObjectRequest` carries
the **dropped item's own** pixel position and uid, not the player's. Sending the
player's coordinates looks like it works and collects nothing.
`GameUpdatePacket::objectActivate` is the builder and `Bot::collectObject` is the
verb; it rides the **Tile** clock because the server counts it as a tile request.

Three rules that are policy, not mechanics:

| Rule | Why |
| --- | --- |
| Gems (112) and essences collect with a full bag | They are currency and do not consume a slot. Leaving money on the floor for as long as the bag stays full — which for a farmer is always — is the wrong default. |
| `maxPerTick` (default 8) | Otherwise a busy world spends the whole tick collecting and starves the task that was actually farming. |
| `sent_` is only cleared on an empty pass | Otherwise it grows without bound. A *failed* send is retried on purpose: remembering a uid for a request that never left would silently drop the item. |

`stopWhenFull` is checked *after* the pass, not before it, because of the gem
rule above. Checking it first made the gem case unreachable.

`PresetLibrary` is one registry of `{name, description, build}`, not three flags
on three panels. `auto-farm` queues farming *then* collection, and the order is
asserted in a test: collecting first would pick up the previous cycle's leftovers
and starve the farm of a tick.

### 5.16 The proxy pool

`Bot/ProxyPool.{hpp,cpp}`, wired into `BotManager`. Three decisions are
load-bearing and each was got wrong first.

1. **Passwords never go in the pool file.** `host:port:user` is stored plainly;
   the password goes to SecureStorage under a key derived from host, port and
   user. A pool file is the thing most likely to be screenshotted or pasted into
   a chat, and a file of plain proxy passwords is a credential leak with an extra
   step. `importText` returns the passwords separately, keyed for storage, and
   never writes them back.
2. **Sticky is the default.** Round-robin moves a bot's address between
   reconnects, which invalidates the server's session for that address and looks
   like a ban. Sticky assignment is keyed on **bot id**, so it survives the pool
   file being re-imported in a different order.
3. **An empty pool is not an error.** It means "none configured" and bots run
   direct. Only a pool where every entry has failed three times is a failure, and
   then it says so rather than handing out a dead proxy that fails on connect
   twenty times with a worse message.

`udpCapable()` treats an **unprobed** entry as capable. Requiring a probe first
would make the pool unusable until somebody pressed the button.

`loadFromJson` replaces the pool wholesale and only once the new contents parse
— a half-loaded pool hands bots addresses the user just deleted — and it clears
the assignments, whose indices referred to the old list.

### 5.17 Certificate pinning

`TlsOptions::pinnedSpki`, checked by `TlsSocket::verifyPinnedKey` at the end of
the handshake.

**The pin is the SPKI, not the leaf certificate.** A leaf is reissued every few
months, so pinning one turns an ordinary renewal into an outage the user cannot
diagnose; the public key behind it is stable. This is what HPKP did and what the
CA/B Forum's HPHP draft settled on.

**Pinning narrows, it never replaces.** `verifyPinnedKey` runs *after* chain and
host verification, and an empty pin set is a no-op rather than a bypass. The
`unpinnedIsNotTheSameAsUnverified` test pins that down because the alternative
reading — "pinning implies the chain check is redundant" — would be a downgrade.

`pinSpkiSha256` refuses anything that is not 64 hex characters, normalising away
colons, spaces and case. A user pasting from `openssl s_client` brings all three;
storing an unmatchable pin would fail every handshake with an error naming the
fingerprint rather than the typo.

A mismatch reports `spki_sha256` in the error context, so the user can update the
pin. "Connection refused" against a verified chain is otherwise undiagnosable.

**Not yet wired into the UI.** `TlsOptions::pinnedSpki` is settable and
`pinSpkiSha256` is public, but no panel populates it yet; only
`Socks5UdpRelay` and the plain `TlsSocket` path exist to consume it.

**On Windows, OpenSSL has no compiled-in path to a trust store.** Before
2026-10-09 every HTTPS request on this machine failed at the handshake with
`TLS_CERTIFICATE_ERROR: unable to get local issuer certificate`, which killed
web login step 1 before it ever reached the server — `SSL_CTX_set_default_verify_paths`
"succedeed" but had nothing to load. `TlsSocket` now seeds the context from the
OS certificate store (`CertOpenSystemStoreW` ROOT, `_WIN32` only) when no
`caFile` is configured, so the certificates Windows accepts are the ones
OpenSSL accepts. A configured `caFile` still wins and the non-Windows path is
unchanged. Verified live: the app's own `HttpClient` fetches a real
`server_data.php` over `TLS_AES_256_GCM_SHA384`, and `NetworkTests` (65) pass.
The Web login flow (section 5.9) is therefore reachable from this machine;
a real live login was still not run (no account).

### 5.18 One ClientIdentity

`GrowtopiaConstants` grew a second block of fields so that the **two** login
packets draw from one place. They were inline literals in two functions, which is
how the redirect ended up sending `protocol|211` while the dashboard call sent
225 — the exact inconsistency PRD2 §5.2.1 asks to clean up.

The two sets genuinely differ and that is correct:

| | Web form / checktoken | Door redirect |
| --- | --- | --- |
| protocol | 225 | **211** |
| fz | 22243512 | 47142936 |
| cbits | 1024 | 1536 |
| player_age | 20 | 18 |
| GDPR | 2 | 1 |
| zf | 31631978 | -821693372 |

Both come from the reference clients. `redirectProtocol` is a *named* field with
a comment saying so, because the next person to read `211` next to `225` will
assume it is a bug.

`applyIdentityOverrides` (PRD2 F-14) takes a JSON object and returns **the list of
keys it applied**. That return value is the point: a config edit with a typo'd
key is then visible in the startup log instead of silently doing nothing.
`Application::startup` applies `client.identity` once, before any login can
start.

`mutableIdentity()` exists only so startup can write once; every other caller
reads `growtopiaConstants()` and a change mid-session would make two packets
disagree.

### 5.19b The proxy pool UI, the health check, and failover (PRD2 §7.6)

The old Proxy tab — local listeners, MITM/TLS interception, HTTP/HTTPS/hosts —
was **replaced** on 2026-10-13, per the owner's explicit approval (AF-1), and the
engine behind it (`ProxyManager`, `HttpProxy`, …) was **deleted** on 2026-10-21
(see the block at the top). Nothing listens on `127.0.0.1:18080` any more. The
page is about **outbound SOCKS5 proxying for bots**, which is the half the app
actually uses.

There is no routing mode any more. A bot that names its own proxy keeps it; a
bot that does not takes one from the pool, and an empty pool means every bot
runs **direct**. Capacity is per endpoint: `bots_per_proxy` (default **5**,
`ProxyPool::kDefaultBotsPerProxy`) says how many bots may share one entry.
`ProxyAssignment` (`sticky`/`round-robin`) still says *which* entry a bot pulls
from the pool; sticky is the default because moving a bot's address between
reconnects invalidates the server's session for that address.

**The health check is on demand, not periodic.** `ProxyHealth` lost its timer on
2026-11-10: `Application::frame` no longer drives it, and the
`proxy.health_check_enabled` / `proxy.health_interval_seconds` keys are gone.
The panel's per-row **Test** button runs `checkProxy`, **Test all** submits
`checkAllParallel` to the task pool (never the frame thread — it joins its own
threads) with `proxy.health_max_concurrent` in flight, and both write through
`ProxyPool::recordCheck`. An entry is treated as down after 2 consecutive
failures (`ProxyEntry::isDown`), and a down entry is not handed out by `assign`.

The table's columns are the point: **TCP** (alive), **UDP** (can carry the game
— a proxy that passes TCP but refuses the association is tagged `No UDP`, not
marked down), **GT** (game-server reachability, **on demand only**), latency,
assigned bots, last check.

**The GT column is deliberately not periodic.** It runs `GrowtopiaAuthenticator::
fetchServerData` through the proxy and then opens a `Socks5UdpRelay` to the
server `server_data` named. Doing that for a whole pool on a timer is the
burst-login pattern the login gate (§5.11) exists to prevent — a hundred proxies
each opening a game session on a timer. The panel's **Test** button runs it; the
scheduler never does. Documented as the ceiling: add a scheduled GT check only
if a game session per proxy per interval is acceptable.

**Failover is HTTP-discovery only** (`GrowtopiaAuthenticator::setDiscoveryFallbacks`,
`BotConnection::discoveryFailover_`). UDP and every game packet stay on the
bot's own proxy for the whole session. When `server_data.php` fails with a
transport error, discovery tries the other pool entries, then goes **direct**
from the machine's own route; a `429`/HTTP refusal is never retried that way,
because it is the server's answer rather than a broken exit. A bot whose own
proxy fails to connect still fails closed — **no path silently downgrades the
game session to direct** (F-24). The bot detail page shows the two routes
separately ("GT proxy" and "Discovery HTTP").

A fallback entry only has to be alive and not known to be HTTP-broken. It does
**not** have to have been tested: with no periodic checker, `httpOk` is set only
by a manual Test, so requiring it left a fresh pool with no fallback at all.
Tested-green entries are tried first, then the never-checked ones.

`BotManager::prepareProxy` keeps a saved `proxy_from_pool` pairing rather than
redrawing it, and records it through `ProxyPool::reserve` — after a restart the
assignment table is empty, and an unrecorded pairing is invisible to the
capacity check, which is how a fresh batch could overfill one endpoint.

Passwords never enter the pool file (`proxy.pool` in config holds host/port/user
and a credential *key*); they live in `SecureStorage` (F-4).

5.19 LICENSING — the gate, the envelope, the heartbeat and the bot cap
=====================================================================

**The heartbeat is what makes a revoke mean anything.** The envelope the client
holds is a signed blob that stays valid for its own lifetime, and nothing in it
changes when an admin revokes the code. Without a heartbeat a revoked license
keeps working until that envelope expires. So:

- the server answers `POST /v1/heartbeat`, re-checking entitlement and re-issuing
  a fresh envelope (which is how a bot-count change reaches a running app);
- `LicenseClient::heartbeat` returns a `HeartbeatResponse` carrying it plus the
  server's own `next_in_seconds`, so the cadence is the server's to set;
- `LicenseService::heartbeat` runs on the task pool and distinguishes a **refusal**
  from an **unreachable server**, because the two need opposite responses;
- `Application::maybeHeartbeatLicense` schedules it from the frame loop, and
  `AppContext::noteLicenseRefused` locks the app when it is refused.

**The asymmetry, which is the part worth arguing about.** When the server cannot
be reached, the license **keeps working** and the UI says so
(`LicenseState::offlineGrace`). The envelope verified locally and nothing has
invalidated it. Locking a paying user out because their proxy blinked is worse
than the revocation delay it buys. The grace is bounded
(`kOfflineLockSeconds`, **7 days** — raised from 30 minutes on 2026-10-18 because
this product's users run through SOCKS5 proxies, so an unreachable server is
routine rather than an incident) and past that the app reports `reason ==
"grace"` and stops — at which point the trade has tipped the other way.

The code is stored beside the envelope under `license.code`, because a heartbeat
has nothing to quote without it, and cleared with it so a later sign-in cannot
heartbeat against the previous license's code.

`machineId()` composes several signals rather than one — `MachineGuid`, the
volume name and serial, and CPUID. Each is length-prefixed
when appended, because without the prefix `"ab"+"c"` and `"a"+"bc"` hash the same
and moving a character between two signals would leave the id unchanged. The
result is salted per application and truncated to 32 hex characters: long enough
that a collision is not practical, short enough for a user to read aloud in a
support thread. **Only the hash leaves the process.**

The app is not usable without a license. The gate is the whole viewport, not a
modal over a running app: `UIManager::renderFrame` returns early and draws only
`drawLicenseGate()` until `signedIn_` is true. There is no headless or `--exec`
path any more (the CLI was removed); every entry point is the gated GUI.

The flow, and the order that matters:

```
code  ->  POST <activation_url>/v1/activate  ->  envelope  ->  verify  ->  store
```

1. `AppContext::restoreLicense()` runs inside `Application::startup`, once, before
   anything reads the license. That is the only place a restore happens: the
   gate, the `license` command and the Settings page all read that one answer.
   Two independent restores is how a windowed run and a headless run end up
   disagreeing. It performs no network I/O — a machine that cannot reach the
   server still starts, it just reports the license it already has.
2. A code is exchanged on the task pool. The worker captures the service and the
   result slot by value.
3. The envelope is `{"payload":"<base64>","signature":"<base64>"}`, signed
   RSASSA-PKCS1-v1_5 over SHA-256 by the server. Only the **public** key is in
   `src/Core/LicenseKeys.hpp`; the private key lives with the server and must
   never enter this repo.
4. Verified envelopes are stored in `SecureStorage` under `license.envelope`,
   never in `zephyr.json`. `license.key`, `license.edition` and
   `license.online_validation` were removed from `Config` because nothing read
   them any more and a plaintext license field is a bad thing to leave lying in
   a config file.

**`max_bots` is a hard cap, not advice.** `BotManager::create` takes the stricter
of `bots.max_bots` (the user's own guard rail) and the license cap, and reports
which one bound — `LICENSE_BOT_LIMIT_EXCEEDED` when the license did, so the
message says "ask the seller" instead of "edit a number in a text file". A
payload with no `max_bots` field means unlimited, because that is what every
license issued before the field existed means. A `max_bots` that is present but
is **not an integer** is rejected outright: `getInt` would read a string or a
`null` as `0`, and `0` is unlimited, so a typo at the minting tool would hand
out an unlimited license. That is the one direction a mistake must not go.

**An unknown feature name is skipped, not fatal.** A license outlives the build
that minted it. `proxy`, `packet_inspector` and `mitm` were removed with the
local MITM proxy on 2026-10-21, but every license issued before that still
carries them, and the license server's tier list used to mint them. Rejecting
the payload locked those customers out with `LICENSE_MALFORMED: license
references an unknown feature: proxy`. `LicenseData::fromJson` now logs
`license grants unknown feature '<name>'; ignoring` and keeps the edition, the
bot cap and every feature this build still knows. That is fail-closed: the
payload is signature verified, and a name with no `Feature` enum value can only
grant something this build cannot check. Do not "fix" it by adding a tombstone
enum value — the next retired feature would need another one.

**The server stopped minting them on 2026-10-22.** `FEATURE_NAMES`,
`FREE_FEATURES`, `PREMIUM_FEATURES` and `VIP_FEATURES` in
`src/domain/tiers.ts` lost `proxy`, `packet_inspector` and `mitm`, so
`featuresFor(tier)` now emits exactly the client's ten names; the doc comment
and the README's tier table were corrected to match, and the Premium/VIP blurbs
in `src/domain/pricing.ts` no longer sell a capability that does not exist. The
tolerance above is for licenses already in the wild, not a licence to keep
minting names the client cannot grant — a name it ignores is a feature the buyer
paid for and did not get.

Server: `~/Desktop/Project/luminous-license-server`, Node + TypeScript + Fastify +
`node:sqlite` + discord.js. **Its suite is not green on this machine: 166 tests,
132 pass, 34 fail**, and every failure is in two files that have nothing to do
with the feature vocabulary — `tests/integration-auth.test.ts` (10, the OAuth
routes answering 401/undefined) and `tests/integration-deposits.test.ts` (24,
price/voucher message text). The files that *are* about the vocabulary pass:
`tests/unit-domain.test.ts` 23/23 and `tests/integration-legacy-activate.test.ts`
**13/13**. That last one needed a real fix on 2026-10-22:
`revokeOthersForLicense`'s SQL is `id <> $4` against a `uuid` column and
`src/services/internal.ts` passed `''` for `keepSessionId`, which SQLite tolerates
and Postgres refuses (`22P02 invalid input syntax for type uuid: ""`), so
"revoking in Discord stops the app on its next call" threw instead of revoking.
The parameter is `string | null` now and the predicate is
`($4::uuid IS NULL OR id <> $4)` — **pass `null`, never `''`**, for "keep
nothing". `npm run
keygen` writes the private key
(0600, refuses to overwrite) and prints the public key to paste into
`LicenseKeys.hpp`; its test suite asserts the compiled key still matches the
private key on disk, so an unrotated key fails loudly. Payment is manual;
`/grant` is the admin path. See its `README.md`.

Its tables beyond the original three are **additive**; an existing database keeps
working and nothing rewrites it:

| Table | Why |
| --- | --- |
| `users`, `roles` | `/register` and the Owner/Admin/Reseller hierarchy. A default role of `user`, never admin. |
| `sessions` | one row per (license, machine); `started_at` is preserved across heartbeats because when the client connected is a different fact from when it last checked in. |
| `session_addresses` | **separate from `sessions` on purpose.** `sessions` holds one row per machine, so its `ip` column is only the *current* address and a key moving between two would show one address instead of two — the signal would disappear exactly when it appears. |
| `hwid_history` | what the binding was before each reset, so "this key has been on three PCs" is answerable after `licenses.machine_id` has been overwritten. |
| `session_failures`, `notes` | refused heartbeats and owner-facing timeline entries, in the same database as the licences. A failure count that can disagree with the authorisation it is counting about is worse than no count. |

The HWID reset limit is counted from the **audit** table rather than from
`hwid_history`, because a reset performed on an unbound license writes no
history row and would not be counted — and that is exactly the reset a user asks
for when they say "it says my PC is wrong" on a license they never activated.

Tests: `tests/LicenseTests.cpp`, 23 cases covering the payload round trip, a
missing `max_bots`, an impossible or non-integer one, a tampered payload, a
foreign key, a machine mismatch, expiry, malformed envelopes, offline restore,
all three cap orderings, machine-id stability and opacity, and five heartbeat
outcomes. The heartbeat tests run against a real loopback HTTP server rather
than a stubbed client: `HttpClient::perform` is not virtual, and making it
virtual only so a test could replace it would be the wrong trade.

=====================================================================
7. GOTCHAS
=====================================================================

- The command line is gone: every flag (including `--help` and `--version`) exits
  2 with usage on stderr. There is no `--exec` pump any more.
- Credentials never go through the config file — they use `SecureStorage`.
- Never commit key material. The license private key belongs nowhere in the repo.
- **No dummy data, anywhere.** Every number on screen comes from real state. If
  a value is not available, show an honest empty or error state instead. When
  the old world model was replaced, the tile inspector's `health`, `owner` and
  `spawn net id` rows were deleted rather than kept, because the real wire
  format carries no per-tile health or owner.
- `docs/scripting.md` was corrected on 2026-10-16 against the bindings in
  `src/Scripting/Bindings/*`. It now records the real surface, including the
  verbs that are honest no-ops and the four `scripts.*` keys that are read but
  unused. Keep it in sync when a binding changes.
- `BotConnection::connect()` no longer builds a login manager of its own: the
  `LoginManager` class and its hardcoded port are gone, and the address comes
  from the `server_data` handshake. There is no `network.login_port` setting
  either, because a value offered there would be a guess that quietly sends the
  bot to the wrong machine.
- **`Edition` is ordered, and the order is the permission model.** `FeatureFlags::has`
  compares `edition >= requiredEdition(feature)`. `Development` used to be `0`,
  which put it *below* `Free`, so a development build failed **every** feature
  check — including `bots`, with a valid Pro license and the message
  "this edition does not include bots". The enum is now `Free < Pro < Ultimate <
  Development`. Nothing persists these numbers (the payload carries `edition` as a
  name), so reordering is safe; putting `Development` back at the bottom is not.
  `has()` also consults the override table, which it used to ignore, so
  `setAllOverrides` actually bites. Tests: `Features.*` in `CoreTests.cpp`.
- **There are two event families, and the same tag means two different layouts.**
  `Bot/BotEvents.hpp` holds the typed payloads that the bot engine actually
  publishes (`BotDisconnectedEvent`, `BotWorldEvent`, `BotConnectedEvent`, …), and
  `Core/EventBus.hpp` holds older same-tagged structs (`core::BotEvent`,
  `core::WorldEvent`). The layouts do **not** match:
  `BotDisconnectedEvent` is `{botId, botName, DisconnectReason, detail}` while
  `core::BotEvent` is `{botId, botName, from, to, detail}`. Casting between them
  makes `detail` land on the enum plus the head of a `std::string` — a null data
  pointer with a non-zero length, which segfaults in the copy. This was a real
  crash on every shutdown with a bot attached. `LuaManager::buildPayload` reaches
  every payload by `dynamic_cast` and returns false on a mismatch, so a
  wrong-shaped event is skipped rather than reinterpreted. **Use `dynamic_cast`
  for anything published on the bus**; `core::Event` has a virtual destructor.
  Tests: `Scripting.*` in `GameTests.cpp`.
- `toString(DisconnectReason)` is display text (`"server closed"`) and may be
  reworded. Scripts branch on `disconnectReasonName()` (`"ServerClosed"`), which
  is the stable enum spelling. Same for the other Bot enums: display string and
  machine token are separate on purpose. `toString(BotState)` is the same case:
  it is Title Case for the interface ("Offline", "In World"), and the stable
  token a script needs is `stateName(BotState)` ("created", "in world").
- `getaddrinfo` blocks with no timeout of its own, and neither `SO_RCVTIMEO` nor a
  socket timeout covers it. On an unreachable resolver it blocks for the
  resolver's whole retry schedule — over two minutes, so a login looks hung.
  `NetworkUtils::resolve` now runs it on a detached thread with a 5s budget. The
  thread is deliberately detached: a `std::future` destructor blocks on a
  not-yet-ready promise, which would reintroduce the wait being avoided.
- **A detached thread that captures `this` is a use-after-free, not a leak.**
  ASan found this in the two local proxy classes that used to live in
  `src/Proxy` (deleted 2026-10-21, but the rule outlives them): each spawned a
  per-connection worker that read its members through `this`, and the owner's
  destructor deleted the object while a tunnel was still pumping. It reproduced
  roughly one run in six as `malloc(): unaligned tcache chunk detected` or
  `corrupted double-linked list`, with no useful stack, because the freed memory
  was a `std::vector` inside the proxy. The rule: **no `.detach()` on a thread
  whose body touches a member.** Join in `stop()`, after closing the listener so
  no new worker starts. With the CMake/sanitizer tree gone there is nothing to
  re-run this under ASan on this machine, so keep the rule by reading rather
  than by testing.
- A `std::atomic<bool>` plus a `std::mutex` around a *reason string* is a common
  pairing here; note that `std::lock_guard` deduces a `const std::mutex` from a
  `const` `this` and will not compile. `AppContext::licenseRefusalReason` uses an
  explicit `const_cast` on the mutex rather than marking it `mutable`, because
  the heartbeat task genuinely writes it and `mutable` would hide that.
- **`LogSink` writes are asynchronous.** `Logger::drain()` empties the queue it
  sees; a record logged immediately after can land in the next batch. Tests that
  assert a sink received something must poll with a bounded retry rather than
  checking once. `Logger.sinksReceiveRecords` in `CoreTests.cpp` is the example.
- **`Logger::isEnabled` is a severity *floor*, and until 2026-10-18 it was
  inverted.** `logging.level` is the quietest thing worth recording, so the
  predicate is `level >= level_`. It read `level <= level_`, which with the
  default (`info`) enabled Trace/Debug/Info and discarded **every** Warn, Error
  and Fatal record in the process — the whole log file held 0 WARN and 0 ERROR
  lines. A failed login logs its reason at Warn (`BotConnection::publishError`,
  `Bot::start`), so the UI showed `authenticating -> error` with no cause
  anywhere, which read as a mystery server refusal. If a failure ever again
  appears without a reason, check this predicate first. `Application::setupLogging`
  clamps `level < Info` to Info under `NDEBUG` (it used to clamp only `Debug`,
  which was harmless while the comparison was backwards and a token leak once it
  was not).
- **A code default that a config key overrides is not a fix.** `AtlasTextures`
  was raised 24 → 512 to stop the world canvas blinking, but
  `UIManager::refreshAssets` reads `assets.atlas_cache_size`, and both the
  `Config` default and every existing `config/zephyr.json` still said 24 — so
  the fix reached new installs only through the code default, and the running
  profile kept thrashing. When changing a default, grep for the config key.
- An assertion that depends on the wall clock crossing a boundary will fail
  about one run in six and look like a real intermittent bug. Two were real and
  are now pinned: `Update.reportsNewerReleaseFromManifest` needed a non-zero
  minimum interval (with zero, the second check really does run again and the
  timestamp moves), and `AsciiWorld`'s viewport arithmetic needed the world
  bounds written out rather than assumed.
- **`inet_pton` needs a real buffer even when you only want the return value.**
  Passing `nullptr` segfaults on exactly the input that parses, because glibc
  writes through the address unconditionally.
- A `recvfrom` returning **0** is a zero-length datagram, not "nothing
  arrived". SOCKS5's UDP ASSOCIATE is announced with one, and treating it as a
  would-be retry loop means the proxy never learns where to send replies.
- GCC 16 fires a **false positive** `-Warray-bounds` on a `std::vector` that
  grows past the size of its initialiser. It was found in `Socks5.cpp` and fixed
  by `reserve()`ing the known final size. It is a compiler bug, not a real
  overrun: the same pattern reproduced on an untouched copy of the tree, so if
  another one appears, confirm it against a pristine copy before "fixing" real
  code.

=====================================================================
8. NOT STARTED
=====================================================================

**The end-to-end live login has been run and works (2026-10-11).** With
`protocol=225` and `gameVersion=5.59` (the current retail client), a real
Growtopia account went through server data → dashboard → ltoken → ENet
`ServerHello` → an `OnSendToServer` redirect (hop 1) → a second `ServerHello` →
`logon accepted`, then `action|enter_game` delivered the world data (inventory
and balance arrived) and the bot stayed online until the app shut down. The
composition nobody had tested together — cookie jar, web handshake, the login
gate, the redirect identity and the two-step ENet login — is proven against the
real server.

Two adjustments were needed before it worked, both now in this file:

- **`gameVersion` had to match the current client.** 5.51 and 5.55 both drew a
  live `action|set_url` "Download Latest Version" + `action|logon_fail`; 5.59
  is accepted. Protocol 225 is stable. When it fails again with "Download
  Latest Version", bump the version — see section 5.9.
- **The dashboard answers "Please try login again." to recent logins**, and the
  same body succeeds minutes later. `GrowtopiaAuthenticator` now classifies it
  as a soft-limit, retries with a 3 s then 15 s backoff (matching GTBot-JS
  `bot_auth.js`), and reports `LoginFailure::RateLimited` when every try is
  soft-limited — which the login gate paces at 60 s. It is still worth one
  headless test over a cold gap before assuming the account is unusable.

**The next frontier is the world itself (see 5.5d).** The entry conversation is
implemented — `enter_game` followed by a `join_request`, and a `join_request`
answering `OnRequestWorldSelectMenu` — but the final hop `SendMapData` →
`InWorld` has not been observed live, because the runs that would have reached
it each spent a login on auto-start and soft-limited the account. Verify with
one cold run: `bots.auto_start` false, then press Start for exactly one bot,
then read the log for `join_request` → inventory →
`SendMapData`. Pace every retry by 5.11 — the dashboard counts logins, not
intentions.

**Discord Rich Presence is implemented** (2026-10-13), in
`Core/DiscordPresence.{hpp,cpp}`, pumped from `Application::frame`.

It speaks Discord's IPC protocol **directly** over `\\.\pipe\discord-ipc-N` — a
u32 opcode, a u32 length, then that many bytes of JSON — rather than vendoring
`discord-rpc`. That is deliberate: PRD v0.2 §1.2 forbids adding a dependency
without approval, the protocol is four opcodes, and upstream `discord-rpc` is
unmaintained. Verified frame-by-frame against a fake server (see below).

Four things that are load-bearing:

- **The application id lives in config (`discord.app_id`) and defaults to
  empty.** It belongs to an application registered at discord.com/developers and
  there is no default value, so an unset id means "no presence" and nothing else.
  There is deliberately **no placeholder id compiled in**: a placeholder would
  make the app look wired up while never working. Setting a wrong id is not a
  crash — Discord answers the handshake with CLOSE, which the code reports once
  as `discord refused the application id`.
- **Discord not running is not an error.** It is the normal state for most
  launches, so failure is silent and retried every 15 s. Never surface it to the
  user.
- **Closing the pipe is what clears the presence**, so a crash cannot leave a
  ghost presence. No shutdown handshake is required; the CLOSE frame is best
  effort.
- **`pid` is not cosmetic.** Discord ties the presence to the process, which is
  the crash-safety story above.

Two bugs found while verifying this, both of which would have shipped broken:

- The `SET_ACTIVITY` frame was **never written**. The loop computed the payload,
  set a `send` flag, and fell straight through to the reply read. The symptom was
  a successful handshake followed by silence, which looks exactly like "Discord
  accepted it" until you read the transcript. `buildActivityPayload` was an unused
  function in an anonymous namespace, and nothing warned about it.
- The presence text used `·` (U+00B7) in a narrow string literal. It arrived as
  `A?` on the payload. **Keep that string ASCII**: it crosses a source file
  compiled without a guaranteed `/utf-8` into a UTF-8 wire payload.

Verified by pointing the probe at a throwaway pipe name and running a fake
Discord server (`NamedPipeServerStream`, byte mode) through the whole
conversation: HANDSHAKE `{"v":1,"client_id":"..."}` → READY with
`heartbeat_interval` honoured at the **top level** of the frame (not inside
`data`, which is the easy mistake) → SET_ACTIVITY with the expected payload →
reply consumed → CLOSE. Then the probe name was reverted and the real
`discord-ipc-0` confirmed to answer a bogus app id with CLOSE.

**To turn it on:** create the application at discord.com/developers, upload an
asset whose key matches `discord.large_image` (default `zephyr`), and set
`discord.app_id` to the numeric Application ID. `discord.invite_url` defaults to
`bit.ly/LuminousHub`, the same link the Settings page uses.

`Core/Version.hpp` holds the version constant that appears in the presence.

## 2026-11-15: Google sign-in fallback is a separate BrowserHost helper exe

WebView2 is optional on Windows Server VPSen, so the Google pane dead-ended
there. The Chromium/CDP fallback was restructured into a standalone CLI helper
exe so Zephyr never links against browser internals:

- New `tools/BrowserHost/main.cpp`: Console subsystem exe (Console subsystem),
  links `ZephyrEngine.lib`, following `vs\ProxyLiveCheck.vcxproj` convention.
  Spawns `chrome\chrome.exe` (bundled beside the exe via PostBuild xcopy from
  `..\gl_server_1.6\chrome\`) with `--remote-debugging-port` on loopback, talks
  CDP over a raw RFC 6455 WebSocket (`CdpSocket`), attaches to a page target via
  `Target.attachToTarget` (+ `setAutoAttach`) for a sessionId, then polls
  `document.cookie` through `Runtime.evaluate` until an `ltoken` appears.
  Prints one JSON object to stdout: `{"state":"Success","ltoken":"..."}` or
  `{"state":"Failed","detail":"..."}`. Exit codes 0 / 1 / 2.
- `ZEPHYR_CHROMIUM_PATH` overrides the chrome search exclusively inside
  BrowserHost; `ZEPHYR_BROWSER_HOST_PATH` overrides the host search exclusively
  in `BrowserSignIn`. Otherwise `findBrowserHost()` searches beside `Zephyr.exe`,
  then a shallow scan (2 levels deep) under the exe dir so a copy placed in a
  subfolder is still discovered. The found path is cached; if the cached file
  moves or disappears, the next sign-in re-scans. Returns empty (and shows an
  error) when not found.
- `src/Network/HttpClient.cpp`: `parseUrl` gained `ws://`/`wss://` scheme
  support so the CDP WebSocket URL parses (port taken from the URL, not
  overridden to 80).
- `src/UI/Login/BrowserSignIn.cpp`: reworked as a thin launcher `SignInBackend`.
  `start()` synchronously spawns `BrowserHost.exe` via `CreateProcessW`
  (stdout pipe inherited), `WaitForSingleObject`, `drainStdout`, then parses the
  JSON into `state`/`ltoken`/`detail`/`accountName`. No debug logging.
- Bundled chrome folder is copied to the output dir by `PostBuild` xcopy in
  `vs/BrowserHost.vcxproj`.

All six suites green on Debug x64, 2026-11-15: UITests 50, GameTests 279,
ProtocolTests 33, SmokeTests 60, CoreTests 48, LicenseTests 25 — 0 failed each.
No live game session run. Tree dirty; do not commit without user say-so.
