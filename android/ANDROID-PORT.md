
- **2026-12-15 (hardening: xollvm Android + dex, license popup):**
  xollvm now obfuscates `License.cpp`/`SecurityIntegrity.cpp` in the
  Android build via `clang-cl.exe` (`C:/xollvm/bin/clang-cl.exe`, cache
  var `XOLLVM_CLANG_CL`; absent -> plain compile, byte-identical
  fallback). `clang++.exe` from the same toolchain hangs on exit and
  does not transform — clang-cl with manual `/I` sysroot includes
  (libc++ v1, usr/include, arch dir) is the working recipe; exceptions
  must be forced on (`-Xclang -fexceptions -fcxx-exceptions`) and the
  MSVC `.deplibs` section stripped (`llvm-objcopy --remove-section`).
  armeabi-v7a initially plain-compiled (clang-cl cannot express thumb;
  ARM-mode CAS libcall `__sync_val_compare_and_swap_1` undefined in
  this NDK) — fixed with `ArmAtomicShim.S` (LDREXB/STREXB retry loop,
  `dmb sy` fences; the ONLY missing symbol needed) linked into the
  armeabi bridge, so all three ABIs are obfuscated. Black-box audit of
  the release APK (strings/nm on a copy, no source): native exports are
  87 symbols, all `Java_*`; fixed dex leaks — license server URL was a
  plaintext Kotlin const (now XOR-encoded byte array, decoded lazy;
  0 strings hits) and over-broad R8 keeps (BotSessions/
  LicenseCoordinator/LicenseRuntime/DiscordRpc now renamed; only
  AndroidTrustVerifier.verify/nativeRegister and EngineSecretStore
  load/store/erase kept by name, signatures verified against the
  desktop JNI lookups; Settings license restore verified on emulator
  after narrowing). License popup: server field removed (activation
  always uses the default; a previously saved custom server in the
  LicenseRecord still heartbeats until re-activation) and footer
  "Have a problem? or buy a license? Join Discord" added with Discord
  in blurple #5865F2 linking the invite. Final multi-ABI release APKs
  (arm64 13.2MB / armeabi-v7a 9.8MB / x86_64 13.9MB / universal 27.1MB)
  staged in Desktop\Zephyr-Beta\; x86_64 release smoke-verified on the
  emulator (Bots/List/Settings + popup screenshot). Closed-beta ready;
  public release still needs upload keystore/AAB and live Google/
  automation/background verification with a real session.
