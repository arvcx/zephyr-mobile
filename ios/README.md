# Zephyr iOS — build & install guide

There is no download link until the app is signed. iOS refuses unsigned apps.
This guide covers the three realistic paths, in order of effort.

## Path 0: Self-sign the CI's unsigned IPA (no Mac, no secrets)

The `Build mobile artifacts` workflow already builds an **unsigned** IPA on a
GitHub macOS runner and uploads it as the `zephyr-ios-unsigned` artifact (job
`iOS IPA (unsigned, TrollStore-ready)`). Download that `.ipa` and sign it
yourself with your own certificate — Sideloadly, Feather, AltStore, ESign or
a local Xcode re-sign all accept an unsigned `Payload/` IPA. No repository
secrets are needed for this path.

## Path A: Free sideload with Xcode (no developer account)

If you have a Mac with Xcode 15+:

1. Open `ios/Zephyr.xcodeproj` in Xcode.
2. In the project settings under "Signing & Capabilities", choose your Apple ID
   (the free one is enough; Xcode will create a personal development team).
3. Connect your iPhone via USB, trust the computer, select it as the run
   destination, and press Run (⌘R).
4. On the iPhone, go to Settings → General → VPN & Device Management, trust
   the developer profile that matches your Apple ID.
5. The app installs and runs. Free personal teams expire after 7 days; reconnect
   and re-run to refresh.

This path needs no CI, no secrets, no $99/year. It is the fastest way to try
the app on your own device.

## Path B: TestFlight (needs Apple Developer $99/year)

If you have a paid developer account:

1. Add these four secrets to the GitHub repo
   (Settings → Secrets and variables → Actions):
   - `IOS_DEVELOPMENT_TEAM` — your 10-character Team ID from
     developer.apple.com → Membership.
   - `IOS_BUILD_CERTIFICATE_P12` — base64 of an .p12 export of your
     "Apple Development" certificate (export from Keychain Access, include the
     private key).
   - `IOS_BUILD_CERTIFICATE_PASSWORD` — the password you set when exporting.
   - `IOS_PROVISIONING_PROFILE` — base64 of a development .mobileprovision for
     bundle id `com.arvcx.zephyr`.

2. Push to `main`. The iOS job in `.github/workflows/build-mobile.yml` builds
   an archive and exports an `.ipa` to the workflow run's artifacts.

3. Upload the `.ipa` to App Store Connect (Transporter app or
   `xcrun altool --upload-app`). Wait for processing, then add internal
   testers.

4. Install the TestFlight app on the iPhone, accept the invite, install Zephyr.

TestFlight builds last 90 days and need a re-upload before they expire.

## Path C: Enterprise / Ad-hoc distribution

If you distribute to many devices without the App Store, you need an
Enterprise developer account ($299/year, requires a D-U-N-S number) or an
ad-hoc provisioning profile listing each device's UDID. The CI workflow can be
extended to export with `method=enterprise` or `method=ad-hoc` instead of
`development`; the secret setup is identical to Path B.

## What the iOS app currently is

A SwiftUI app (iOS 16+) with five tabs:

- **Bots** — full vault CRUD: add/edit/delete bots, GrowID or ltoken login,
  password/ltoken in the encrypted vault, per-bot proxy route, Auto Collect
  toggle, collect range 1–25, ignore gems/essences.
- **Proxy** — SOCKS5 proxy list CRUD with a TCP reachability test
  (`NWConnection`), passwords stored in the vault.
- **Database** — the bundled retail `items.dat` (16 304 records, v26) parsed
  on device; search by item name or exact/prefix ID.
- **Console** — the app event log (vault saves, proxy tests, license
  activation).
- **Settings** — six live themes (the whole app re-tints immediately, persisted
  in UserDefaults), license activation against the default license server
  (`POST /v1/activate?discord_approval=request`, machine id from a
  Keychain-persisted UUID, 32-hex SHA-256 like the other clients), decoded
  payload details, sign out, about.

The C++ engine bridge (bot login, automation, world rendering, Lua) is still
not ported to iOS; the app is a native management client over the same
encrypted vault format. The Android app remains the engine-parity reference.

## Build the Android APK instead

The Android app is complete and builds locally:

```powershell
cd android
$env:ANDROID_HOME='C:\android'
.\gradlew.bat :app:assembleDebug -PzephyrLoginProbe=true -PzephyrFullBotProbe=true
```

The APK lands at `android/app/build/outputs/apk/debug/app-debug.apk`. The CI
also publishes it as the `zephyr-android-debug` artifact on every push to
`main`.
