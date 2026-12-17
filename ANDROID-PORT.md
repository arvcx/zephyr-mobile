# Android port starting point

This checkout was cloned locally from Zephyr at commit 8f4ef34 on 2026-12-03 and overlaid with the source checkout's tracked changes, deletions, and non-ignored untracked files. Generated `dist/` and `.omx/` content was excluded. The original checkout was not modified.

## Goal

An Android app in portrait orientation with feature parity with the current desktop client, using an iOS-inspired mobile design while respecting Android navigation and accessibility. The design image generated for this work is a concept, not an implemented screen.

## Current status

`android/` contains a Kotlin portrait application shell with the eight desktop navigation destinations, animated page transitions, six locally persisted appearance choices, Gradle build configuration, a JNI bridge and a CMake target compiling the desktop protocol code. The Kotlin shell now includes local bot and SOCKS5 proxy forms with Android Keystore-backed encryption; login and automation remain explicitly unavailable in the app. Device-specific RID/MAC/WK fields are preserved in the encrypted vault when present. The bridge performs a small serialization check; it is not a game connection.

The shared protocol target and the existing ProtocolTests suite build on Windows: 39 passed. The debug APK builds successfully for arm64-v8a, armeabi-v7a, x86 and x86_64, and its debug signature verifies. Installed and launched on the connected CPH2577 running Android 14 on 2026-12-04. The Kotlin portrait preview displayed, navigation and theme persistence were checked, and its native serialization self-check reported success; this does not verify networking or gameplay. The Android native networking target now builds the shared TCP, SOCKS5 CONNECT and UDP-association code with a POSIX resolver/socket implementation. A local SOCKS5 test on the CPH2577 exercised authenticated CONNECT, proxy-side DNS, credential rejection and a UDP datagram roundtrip. DNS-only mode currently rejects non-literal hosts instead of silently consulting the hosts file. Android ARM64 now builds the original patched ENet and a POSIX reactor. Local tests on the phone exercised the game-configured ENet handshake and a fragmented 64 KiB exchange, directly and through a local SOCKS5 UDP proxy; a missing proxy is rejected. Because the ENet UDP envelope currently supports only IPv4 addresses, proxied hostnames are rejected rather than resolved outside the proxy. These engine pieces are not yet connected to the app or bot engine; TLS/HTTP, bot login, Lua, automation, rendering, licensing and the complete mobile UI still need porting and validation. No real proxy or game login was tested.

Android CLI SDK, JDK 17 and NDK 27.2 are installed under `C:/android`. The Gradle wrapper pins and verifies its distribution checksum. Once the SDK and JDK are ready, set `ANDROID_HOME` and `JAVA_HOME`, then run `./gradlew.bat :app:assembleDebug` from the `android` directory. The debug APK is `android/app/build/outputs/apk/debug/app-debug.apk`.

## Work needed

1. Inventory desktop features and platform dependencies against the current working tree, including login, proxy, networking, license, bots, automation, scripting, world view, settings, and background lifecycle.
2. Build and test portable engine components with the Android NDK, then provide Android implementations for platform-specific networking, secure storage, authentication, filesystem and lifecycle behavior. Preserve existing security and proxy behavior.
3. Build a native portrait mobile interface with accessible controls and responsive layouts; implement each feature against real engine state, including loading and failure states.
4. Verify each feature against desktop behavior and test on real Android devices, including lifecycle, process death, network changes, battery restrictions and performance. Report limitations rather than treating a UI mockup as parity.

Do not copy runtime credentials, signing material, user data or built artifacts into the app or repository.

## Device network test

Build the Android `network_socket_tests` CMake target for arm64, push it to `/data/local/tmp`, chmod it executable and run it via ADB. It starts only loopback test servers and uses no account or external proxy.

## Login integration in progress

The desktop BotConnection/authenticator and the Android network stack link together in an isolated ARM64 probe. It is disabled in the application and is not yet evidence of a successful game login. The probe currently does not implement the production licensing gate or full Bot/world lifecycle. TLS Android TrustManager integration and license activation are under development; do not send credentials until those are integrated and verified. Android OpenSSL API 26 builds are being prepared independently of the existing API 28 test libraries.

## 2026-12-13 pass: background hardening, floating popup, GTPS server override

- **Background**: `BotForegroundService` now holds a rolling partial WakeLock
  only while a session is live (Doze/OEM savers otherwise freeze the bot tick
  thread), returns `START_STICKY`, and keeps the ongoing notification's text
  in sync with the live session count.
- **Popup controls**: new `OverlayService` draws a draggable floating panel
  (`TYPE_APPLICATION_OVERLAY`, not focusable) over other apps — bot list with
  live status, tap a row to Connect/Stop or open the app, collapse to the
  header. Toggled from the "Popup controls" card on the Bots screen, which
  routes to the system draw-over-apps setting when permission is missing.
  Started from the foreground app only; it does not survive process death.
- **GTPS (private server) on Android**: per-bot `serverOverride`
  (host or host:port) now runs end to end — vault field, bot form field,
  JNI `nativeStart`, `BotConfig.serverOverride`, and the desktop engine's
  existing override at ENet connect time. Empty means retail. This matches
  the PC client's existing behaviour; the shared engine needs no change.
- **Still pending**: per-bot login identity constants (protocol / game
  version / fhash) in the style of Mori 2.1.0's `setup.rs` cache config —
  today those stay global (`client.identity` on desktop). GTPS servers that
  run their own dashboard (custom `server_data`/`loginurl`) are also not
  covered; Mori does not do that either. A PC-side floating mini monitor is
  not built yet (the PC client has always-on-top, but no compact popup).
- **Verification (2026-12-13)**: default APK and full-bot-probe APK both
  build (`libzephyr_login_bridge.so` relinked). Runtime-verified the same day
  on the x86_64 API 28 emulator over ADB: app launches, the overlay panel
  shows over the launcher with live bot rows and expands to Connect/Open app,
  and the full-bot probe build (new `-PzephyrAbi` + vcpkg `x64-android`
  OpenSSL/Lua deps) runs the real engine path — Connect reaches the license
  gate instead of the default build's "bot engine unavailable". A real
  account login was not attempted.
- **Google sign-in + Console/Settings polish (2026-12-13)**: the exchange now
  tries the measured shapes in order — seller/macOS checktoken
  (platformID|2,1,1, MACOS64 UA, protocol-217 KLV, server_data meta) →
  legacy shape → token candidates lifted from the login-choice HTML reply
  (JSON, `token=` links, hidden inputs) → the redirect token itself (the
  engine refreshes it at login, as desktop does with its pane token).
  Verified on the emulator: dashboard fetch launches the system browser to
  the live Google account chooser; a simulated `grow://` redirect runs the
  fallback and the engine's refusal is readable in Console. Console rows
  collapse the game's padded space runs, tint by severity, and Jump is now a
  floating pill over the list. Settings gained a Discord Rich Presence card
  (bot-token gateway presence; fake-token attempts reach the gateway and
  back off — a real bot token finishes the handshake). Automation surfaces
  added: Auto Buy Pack and Place & Break (5×5 picker, punch-only switch,
  delay sliders) through vault → JNI → live BotConfig/preset queue. Auto
  Wear and the PnB punch/place split need the engine sync pass (mobile
  `desktop/` snapshot predates them); see AGENTS.md.
- **License 1:1 with desktop (2026-12-13)**: restore/heartbeat now mirror
  `LicenseService` — a locally verified envelope authorizes immediately,
  unreachable server = offline grace with a 7-day monotonic cutoff (lock
  without erasing the stored envelope), only an explicit refusal forgets.
  The server's refusal message reaches the Settings UI
  (`nativeLicenseErrorDetail` → `LicenseResult.Failed.detail`). Verified on
  the emulator: the stored envelope restores into "Active; offline grace",
  and a fake code shows the server's own "that license code was not found
  (unknown)". Coordinator self-test updated and passing. A real-code
  activation still needs the owner's code (machine binding is per-device,
  as on desktop).
- **Bot detail page, full automation port, engine sync, custom popups,
  bulk ltoken (2026-12-13)**: the Bots list is now one compact row per bot
  (name, kind / proxy / GTPS, live status, Connect); tapping a row opens
  the bot detail page hosting Connection, Farm, Collect, every automation
  (Place & Break, Dirt Farm, Clear World, No-Tile Farm, Fish, Factory,
  Geiger, Cook, Malady, Ghost Hunt, Surgery + dialog readout, Chat Spam,
  Auto Buy WL, Rotation) and the always-on helpers (Auto Buy Pack, Auto
  Wear), plus Edit/Remove. All per-feature forms landed through the same
  vault, JNI and live BotConfig path, with sliders (Geiger recharge, Ghost
  shot/idle/misses, Chat Spam interval) matching desktop ranges. Place &
  Break now uses the desktop split switches (Enable Punch / Enable Place),
  and Auto Buy Pack can pick the pack (World Lock x1 / x10, Signal Jammer)
  with the limit validated against that pack's price. Tile selection lives
  in Place & Break's 5x5 grid on mobile exactly as on desktop; desktop
  Dirt Farm itself has no tile picker (it works the world's rows).
  `desktop/` was synced to the Dec 13 PC engine (Android adaptations in
  the Network/Core files and `initializeAndroidMachineId` preserved;
  `parseDouble` back-ported), and the synced strings (`auto_wear`,
  `place_break_place`, `signal_jammer`, `world_lock_10_pack`) are present
  in the built probe `.so`. **All popups are ours now**: AlertDialog,
  Toast and the native Spinner dropdown are gone from MainActivity —
  forms, confirms, single-choice pickers and dropdowns render as a dimmed
  overlay + themed Zephyr card (`ZephyrDialog`/`PopupBuilder`,
  `ZephyrSpinner`), feedback is a custom bottom pill, and Back dismisses
  the top popup before navigating. "+ Add bot" gained a sibling **Add
  bulk ltoken** button: one token per line, optional `name|token`,
  duplicates skipped, one vault save.
  Verified on the x86_64 emulator (full probe): compact list, detail page,
  Fish/Geiger/Cook forms, PnB grid + split switches, Auto Buy Pack pack
  dropdown (popup over popup, selection sticks), bulk import of two test
  ltokens ("Added 2 ltoken bot(s)", auto-uniquified names, named bot via
  `name|token`) followed by removing both test bots again. Default and
  probe x86_64 builds are green. Still pending an owner decision: commit
  of the zephyr-mobile tree (engine sync + this batch sit on top of older
  uncommitted WIP in the same files).
- **Movement controls, Discord header, beta release track (2026-12-13)**:
  WorldView double-tap pathfinds through the same tick-driven
  `Bot.walkPath` the desktop click-walk uses (JNI `requestWalkPath`/
  `stopWalk` consumed on the session worker between commands and tick;
  like desktop, starting a walk cancels automation), hold-to-step
  ◀ ▶ ▲ buttons walk one tile per step from the bot's live tile, ■ stops.
  The header PREVIEW pill is now a Discord logo button to the desktop
  default invite (`bit.ly/LuminousHub`), subtitle reads ANDROID BETA,
  the bulk/import and executor buttons no longer wrap, and the content
  column caps at 720dp on tablets. Version is 1.0.0-beta.1 (code 2);
  the release buildType enables R8 (JNI keep rules in proguard-rules.pro,
  shrinkResources, debug signing for sideload beta until an upload
  keystore exists) and release only ships with the full-bot probe flags.
  Native hardening verified on the release .so: symbol table fully
  stripped, `-ffile-prefix-map` on every engine/network target leaves
  no build-machine paths in strings, and a linker version script hides
  every non-JNI symbol (exported defined symbols dropped from ~10.1k
  OpenSSL/engine exports to the 75 JNI entry points). xollvm was spiked for Android
  (xollvm clang 22 with `--target=aarch64-linux-android35` on the
  annotated License.cpp): the compile hung past 15 minutes at ~0 CPU and
  was killed, so xollvm is **not** integrated on Android yet; strip + R8 +
  prefix-map are the current bar.
  Verified on the CPH2577: the release APK installs and launches (Discord
  header button renders, the stored license envelope survives the update,
  the new walk/world JNI symbols are present in the stripped .so). Live
  login + double-tap verification on the phone is still pending a device
  unlock (the phone locked during the test; the identical debug-track
  build logged in and rendered the world minutes earlier).
  Still uncommitted by owner decision.
- **Multi-ABI beta builds + UI polish (2026-12-13)**: builds now cover
  arm64-v8a, armeabi-v7a (32-bit) and x86_64 from one `assembleRelease`
  (ABI splits + universal APK; `-PzephyrAbi=...` still gives single-ABI
  developer builds). CMake picks the per-ABI vcpkg root itself by
  `ANDROID_ABI` (armeabi deps installed via a custom
  `armeabi-v7a-android26` triplet: OpenSSL 3.6.5 + Lua 5.5.1; NDK 27
  rejects `ANDROID_ARM_NEON=OFF`, so the triplet leaves NEON on).
  Verified: all three ABIs compile the full engine, the universal APK
  carries all three `.so` sets, the arm32 bridge is `elf32-littlearm`,
  and the x86_64 split installs/runs on the emulator. Beta APKs are
  staged in `Desktop/Zephyr-Beta/` for the owner to sideload on the real
  phone (debug-signed; Play needs an upload keystore + AAB). UI polish
  pass: status-bar inset header (no more collision with the clock),
  card/popup elevation, ripple feedback on buttons, accent bar under
  page subtitles, bot status dots (●/◐/▲/○), and wrap fixes on the
  bulk/executor button rows.
  Still uncommitted by owner decision.
- **Release license fix (2026-12-13)**: the first R8 releases reported
  "Native license engine is unavailable" on launch. Root cause: native
  code looks up Kotlin members by name (`AndroidTrustVerifier.verify`
  via GetStaticMethodID from TlsSocket, `EngineSecretStore.load/store/
  erase` via GetMethodID from AndroidSecureStorage), and R8 renamed
  both because no keep rule covered them — `NativeLogin.initialize()`
  then failed and restore reported UNAVAILABLE. Both classes are now
  kept whole in proguard-rules.pro; the rebuilt release restores the
  stored envelope to Active again (verified on the emulator). The
  failure did not erase vault data (`safelyForget` only clears the
  native in-memory license), so affected installs recover on the fixed
  build with no re-activation. The fixed multi-ABI APKs are the copies
  in `Desktop/Zephyr-Beta/`.
- **Automation gate messages + Inventory port (2026-12-13)**: preset/
  task starts refused with a generic "connect the bot" for every cause.
  Root cause on the owner's phone: their code activated as **Free**
  ("license activated for 'apocii' (free)"), and Automation requires
  **Pro** (`Features.cpp` requiredEdition) — exactly like desktop, so
  the bot connects (SingleBot is Free) but every automation start is
  refused. Starts now go through a native gate
  (`nativeAutomationGate`: no-session / inactive / edition-too-low /
  busy) and the UI reports the real reason inline (offline, not
  activated, needs Pro with the current edition named, or another
  automation already running); Settings shows the edition next to
  Active (`nativeLicenseEdition`). Farm and Place & Break pre-check
  the same gate. Inventory is ported to the bot detail page with
  desktop parity: aggregated stacks (gems excluded), used/capacity,
  the always-visible Drop/Trash amount slider (1-200), tap-to-select
  rows, Wear (clothing only, slot from the item's clothing type),
  Drop/Trash limited to stock, and Request bag when the bag has not
  arrived. Actions queue onto the session worker (drop/trash/wear/
  refresh) and report the wire result code back to the section.
  Verified compile + emulator rendering (offline states); populated-
  bag and Pro-gated paths await a connected Pro bot on a real device.
  Still uncommitted by owner decision.
- **Google sign-in failure surfacing + paste-link fallback (2026-12-13)**:
  the browser-side validate step can answer
  `{"status":"failed","message":"Please try login again."}` — Growtopia's
  dashboard soft-limit text for repeat sign-ins, and the validate link
  token is single-use by construction, so reloading that tab never
  recovers. The exchange now captures the server's `message` field and
  surfaces it verbatim, and the Google form gained a "Browser result
  link" paste fallback: users copy the address-bar link the browser
  lands on (a `grow://` redirect Chrome would not hand to the app, or a
  `token=` result) and Zephyr completes the same checktoken exchange
  from it; pasting a dead `/validate/` URL explains the single-use
  token and the fresh-link retry instead of failing silently. Verified
  on the emulator (form renders, validate-URL guidance path taken);
  a live Google account completion remains owner-side.
  Sentinel (`Downloads/sentinel.apk`, decompiled with JADX CLI +
  llvm-objdump/strings on `libsentinel.so` — REA's Android provider
  needs a caller-supplied jadx-headless-mcp JAR that is not on this
  host, and REA's Windows Ghidra rejects ELF targets) works the same
  flow natively: it opens `google/redirect?token=…` in the external
  browser, polls the grow-intent queue in `waiting_google` (~60 s),
  requires **info+token**, reconstructs
  `https://login.growtopiagame.com`+path, follows the validate URL
  itself to harvest the session token (with a logon-name fallback),
  then checktoken-exchanges it. When Growtopia answers validate with
  the JSON `failed / "Please try login again."` instead of the
  grow:// redirect, no intent ever fires — Sentinel times out
  ("Google login gagal/timeout") and so did we until the capture was
  mirrored (info+token+validate-URL blob, harvest-then-checktoken
  candidates, server message surfaced, 75 s pending timeout).

- **2026-12-14 (WorldView controls + dialogs, PC parity pass):**
  Growtopia-style overlay on the canvas 1:1 with the reference screenshot:
  translucent ◀ ▶ squares bottom-left (hold-repeat), ▲/🔧/▼ translucent
  circles right, bottom-center hotbar (✊ fist selected gold, 🔧 wrench,
  honest empty slots). No gravity control anywhere. Canvas long-press
  wrenches tile/player; action button punches facing / wrenches tapped
  tile; all via FullBotSession pending commands (punch/wrench/
  wrenchPlayer, replyToWrenchDialog) consumed on the session worker.
  Server dialogs render as a custom overlay card (rows/inputs/
  checkboxes/buttons, PC field-building order incl. embed_data and
  legacy button labels) — verified live against the Growtopia Gazette
  dialog on world entry, incl. pinned Close footer and inner scroll.
  Landscape exists only on the World page: toggle button there, any
  other tab forces portrait; landscape World is full-bleed (no 720dp
  cap bars), title block hidden, canvas sized from screenHeightDp.
  Owner rule after this round: do NOT live-test with a real bot
  account (ban risk) — verify UI without connecting; the real-bot
  session used for the dialog check was force-stopped and left offline.
- **2026-12-14 (iOS-style Bots flow + automation any-license):**
  Bots list/detail restyled to iOS HIG patterns (presentation only; PC
  labels/behaviour unchanged): large titles without the accent bar,
  grouped inset bot rows with avatar circle, coloured status dot,
  Connect/Stop pill + chevron disclosure, "‹ Bots" back chevron with
  the bot name as large title on detail, and a skeleton loading state
  (with 8s Retry) replacing the bare "Opening encrypted fleet..." text;
  the fleet/vault load runs on its own executor so session/login waits
  can no longer stall it. Automation's required edition is now Free in
  the mobile snapshot (`desktop/src/Core/Features.cpp`): every
  automation feature works with any active license; an inactive
  license still refuses. PC tiering unchanged. Verified on the owner's
  phone (CPH2577) by screenshot without connecting any bot: grouped
  list, detail header, single status glyph; release arm64 APK staged
  at Desktop\Zephyr-Beta\app-arm64-v8a-release.apk.
