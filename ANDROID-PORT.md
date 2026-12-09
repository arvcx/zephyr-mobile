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
