#pragma once

// Cryptographic primitives used by the protocol layer, the login flow and the
// license verifier. Backed by OpenSSL so there is a single audited
// implementation on both target platforms.

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Core/Encoding.hpp"
#include "Core/Error.hpp"

namespace zephyr::crypto {

using core::Error;
using core::ErrorCode;
using core::Result;

// Re-exported so callers only need one crypto header.
using core::base64Decode;
using core::base64Encode;
using core::fromHex;
using core::toHex;

using Digest = std::array<uint8_t, 32>;
using Md5Digest = std::array<uint8_t, 16>;
using Sha1Digest = std::array<uint8_t, 20>;

Digest sha256(std::span<const uint8_t> data);
std::string sha256Hex(std::string_view data);
std::string sha256Hex(const std::vector<uint8_t>& data);

Sha1Digest sha1(std::span<const uint8_t> data);
std::string sha1Hex(std::string_view data);

Md5Digest md5(std::span<const uint8_t> data);
std::string md5Hex(std::string_view data);

Digest hmacSha256(std::string_view key, std::string_view message);
std::string hmacSha256Hex(std::string_view key, std::string_view message);

std::vector<uint8_t> randomBytes(size_t count);
std::string randomHex(size_t byteCount);
std::string randomToken(size_t length = 10);

/// RSASSA-PKCS1-v1_5 over SHA-256. Signing needs a private key (license tool
/// and login flow); verification only needs the public key.
Result<std::vector<uint8_t>> signRsaSha256(std::string_view data, std::string_view privateKeyPem);
bool verifyRsaSha256(std::string_view data, std::span<const uint8_t> signature,
                     std::string_view publicKeyPem);

/// RSASSA-PKCS1-v1_5 over SHA-1, the signature flavour the game login packet
/// expects.
Result<std::vector<uint8_t>> signRsaSha1(std::string_view data, std::string_view privateKeyPem);
bool verifyRsaSha1(std::string_view data, std::span<const uint8_t> signature,
                   std::string_view publicKeyPem);

/// Generates a key pair. Only used by the development tooling and tests.
Result<std::pair<std::string, std::string>> generateRsaKeyPair(int bits = 2048);

} // namespace zephyr::crypto
