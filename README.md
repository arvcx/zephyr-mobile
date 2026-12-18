# Zephyr Mobile

Feature-parity port of the Zephyr Growtopia client: the shared desktop C++
engine (protocol, networking, bot engine, licensing, Lua) plus two mobile
front ends. The Android app is the shipped shape; the iOS front end reuses the
same engine and vault/license rules with a native UIKit portrait shell.

## Layout

```
desktop/          the Windows/desktop client: src/, vs/, tests/, assets/
android/          Kotlin app + CMake/JNI bridge + android/engine native probes
ios/              UIKit app (Swift) + Xcode project
third_party/      enet (Growtopia fork), imgui, glfw, WebView2
.github/workflows CI: build APK and IPA artifacts
```

`desktop/` is the reference implementation every mobile feature is checked
against. Nothing in `android/` or `ios/` may diverge from it silently.

## Android

Portrait Kotlin app. Builds with the NDK 27.2 toolchain against the shared
protocol and network sources in `desktop/src`.

```powershell
# from android/, with ANDROID_HOME pointing at the SDK
gradlew.bat :app:assembleDebug
```

The full bot engine is behind two Gradle properties, both defaulting to off so
an ordinary build never links the experimental bridge:

- `-PzephyrLoginProbe=true` links `zephyr_login_bridge` (login only).
- `-PzephyrFullBotProbe=true` additionally enables the full `Bot` engine,
  automation, item database and world commands. It requires the login probe.

Both need `ANDROID_HOME` (or `-PzephyrAndroidDeps`) pointing at an
OpenSSL/Lua tree built for `arm64-android26`; `android/engine/CMakeLists.txt`
takes `OPENSSL_ANDROID_ROOT` for that.

## iOS

`ios/` holds a SwiftUI app (iOS 16+) sharing the Android vault format: bots and
proxies CRUD, a bundled `items.dat` search, app console, live themes and
license activation. An `.ipa` needs a Mac with Xcode and an Apple Developer
signing identity; the CI workflow builds an unsigned IPA on a macOS runner
every push to `main` (artifact `zephyr-ios-unsigned`) so it can be self-signed
with any certificate. No signing material belongs in this repository.

## Verification

Run the desktop suites before trusting any mobile change: they are the only
place the engine's protocol, bot, licensing and UI behaviour is pinned. See
`desktop/AGENTS.md` for the build commands and the traps that have already
bitten this codebase.
