#pragma once

// The license-server endpoint, kept out of plaintext in the binary.
//
// The URL is not a secret in the cryptographic sense -- anyone who watches the
// app's traffic can read it -- but leaving it as a readable string means
// `strings Zephyr.exe | grep http` hands a casual reverse engineer the exact
// host to probe or block. Storing it obfuscated (a per-byte rotate) raises the
// cost of that one trivial step. This is string hiding, not encryption, and it
// is documented as such: it buys nothing against a determined analyst.
//
// One place builds the string; every caller uses defaultLicenseServer().
//
// The endpoint is also not a *setting*: it is not in the settings file beside
// the executable, because a user who can edit that file could otherwise point
// the license check at a server of their own. A build that has to talk to
// another host keeps the override in the secret store, which is where the
// license envelope lives too.

#include <string>

#include "Core/Storage.hpp"

namespace zephyr::core {

/// The compiled-in default endpoint, decoded on each call. Empty when nothing
/// is compiled in (an unbranded dev build).
[[nodiscard]] std::string defaultLicenseServer();

/// The license server this build talks to: the override in the secret store,
/// or the compiled-in default.
[[nodiscard]] std::string licenseServerUrl(const SecureStorage& secrets);

/// Points the app at another license server. The value is stored in the
/// secret store, so it never lands in the settings file the user can edit. An
/// empty URL clears the override and returns the build to its default.
[[nodiscard]] Status setLicenseServerUrl(SecureStorage& secrets, std::string url);

} // namespace zephyr::core
