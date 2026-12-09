#include "Core/LicenseEndpoint.hpp"

#include <array>
#include <cstddef>
#include <string_view>

namespace zephyr::core {

namespace {

// The default endpoint, XOR-masked. To change the host: recompute each byte as
// `plain ^ kKey[i % n]` and paste the array. The mask is a fixed constant and
// is not a secret; it only stops the URL appearing in `strings`.
//
// Plaintext: "http://13.55.183.221"
constexpr std::array<unsigned char, 20> kMasked = {
    0x12, 0x0f, 0x08, 0x0d, 0x44, 0x50, 0x5f, 0x40, 0x49, 0x55,
    0x49, 0x48, 0x50, 0x4e, 0x48, 0x42, 0x54, 0x49, 0x4e, 0x4c,
};
constexpr unsigned char kKey[] = {0x7a, 0x7b, 0x7c, 0x7d, 0x7e, 0x7f, 0x70, 0x71};

// The key the override is stored under. The secret store is the same place the
// license envelope and the bot passwords live: it is protected by DPAPI on
// Windows and by file permissions elsewhere, so nothing in it is readable by
// the person the file is handed to.
constexpr std::string_view kServerKey = "license.server";

} // namespace

std::string defaultLicenseServer() {
    std::string out;
    out.reserve(kMasked.size());
    for (size_t i = 0; i < kMasked.size(); ++i) {
        out.push_back(static_cast<char>(kMasked[i] ^ kKey[i % (sizeof(kKey))]));
    }
    return out;
}

std::string licenseServerUrl(const SecureStorage& secrets) {
    if (secrets.available()) {
        const Result<std::string> stored = secrets.load(kServerKey);
        if (stored.hasValue() && !stored.value().empty()) {
            return stored.value();
        }
    }
    return defaultLicenseServer();
}

Status setLicenseServerUrl(SecureStorage& secrets, std::string url) {
    if (url.empty()) {
        const Status erased = secrets.erase(kServerKey);
        // Nothing stored is the state the caller asked for, not a failure.
        if (!erased.isOk() && erased.error().code() == ErrorCode::BOT_CREDENTIALS_MISSING) {
            return Status::ok();
        }
        return erased;
    }
    return secrets.store(kServerKey, url);
}

} // namespace zephyr::core
