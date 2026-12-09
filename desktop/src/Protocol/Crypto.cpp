#include "Protocol/Crypto.hpp"

#include <chrono>
#include <memory>
#include <utility>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>

#include "Core/Encoding.hpp"
#include "Core/Logger.hpp"

namespace zephyr::crypto {
namespace {

constexpr const char* kSubsystem = "protocol.crypto";

std::string opensslError() {
    const unsigned long code = ERR_get_error();
    if (code == 0) {
        return "unknown OpenSSL error";
    }
    char buffer[256] = {};
    ERR_error_string_n(code, buffer, sizeof(buffer));
    return buffer;
}

void drainOpenSslErrors() {
    while (ERR_get_error() != 0) {
        // Discard stale entries from earlier operations.
    }
}

using BioPtr = std::unique_ptr<BIO, decltype(&BIO_free_all)>;
using KeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using CtxPtr = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;

BioPtr bioFromString(const std::string& text) {
    return BioPtr(BIO_new_mem_buf(text.data(), static_cast<int>(text.size())), &BIO_free_all);
}

KeyPtr loadPrivateKey(const std::string& pem) {
    drainOpenSslErrors();
    BioPtr bio = bioFromString(pem);
    if (!bio) {
        return KeyPtr(nullptr, &EVP_PKEY_free);
    }
    return KeyPtr(PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr), &EVP_PKEY_free);
}

KeyPtr loadPublicKey(const std::string& pem) {
    drainOpenSslErrors();
    BioPtr bio = bioFromString(pem);
    if (!bio) {
        return KeyPtr(nullptr, &EVP_PKEY_free);
    }
    return KeyPtr(PEM_read_bio_PUBKEY(bio.get(), nullptr, nullptr, nullptr), &EVP_PKEY_free);
}

Result<std::vector<uint8_t>> signDigest(std::string_view data, std::string_view privateKeyPem,
                                        const EVP_MD* digest) {
    KeyPtr key = loadPrivateKey(std::string(privateKeyPem));
    if (!key) {
        return Error(ErrorCode::CRYPTO_FAILURE, "cannot load private key: " + opensslError());
    }
    CtxPtr ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!ctx) {
        return Error(ErrorCode::CRYPTO_FAILURE, "EVP_MD_CTX_new failed");
    }
    if (EVP_DigestSignInit(ctx.get(), nullptr, digest, nullptr, key.get()) != 1) {
        return Error(ErrorCode::CRYPTO_FAILURE, "EVP_DigestSignInit failed: " + opensslError());
    }

    size_t signatureSize = 0;
    if (EVP_DigestSign(ctx.get(), nullptr, &signatureSize,
                       reinterpret_cast<const unsigned char*>(data.data()), data.size()) != 1) {
        return Error(ErrorCode::CRYPTO_FAILURE, "EVP_DigestSign size query failed: " + opensslError());
    }
    std::vector<uint8_t> signature(signatureSize);
    if (EVP_DigestSign(ctx.get(), signature.data(), &signatureSize,
                       reinterpret_cast<const unsigned char*>(data.data()), data.size()) != 1) {
        return Error(ErrorCode::CRYPTO_FAILURE, "EVP_DigestSign failed: " + opensslError());
    }
    signature.resize(signatureSize);
    return signature;
}

bool verifyDigest(std::string_view data, std::span<const uint8_t> signature,
                  std::string_view publicKeyPem, const EVP_MD* digest) {
    if (signature.empty()) {
        return false;
    }
    KeyPtr key = loadPublicKey(std::string(publicKeyPem));
    if (!key) {
        return false;
    }
    CtxPtr ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!ctx) {
        return false;
    }
    if (EVP_DigestVerifyInit(ctx.get(), nullptr, digest, nullptr, key.get()) != 1) {
        return false;
    }
    const int result = EVP_DigestVerify(
        ctx.get(), signature.data(), signature.size(),
        reinterpret_cast<const unsigned char*>(data.data()), data.size());
    return result == 1;
}

} // namespace

Digest sha256(std::span<const uint8_t> data) {
    Digest digest{};
    unsigned int length = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx == nullptr) {
        return digest;
    }
    if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1) {
        EVP_DigestUpdate(ctx, data.data(), data.size());
        EVP_DigestFinal_ex(ctx, digest.data(), &length);
    }
    EVP_MD_CTX_free(ctx);
    return digest;
}

std::string sha256Hex(std::string_view data) {
    const Digest digest =
        sha256(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(data.data()), data.size()));
    return toHex(digest);
}

std::string sha256Hex(const std::vector<uint8_t>& data) {
    return toHex(sha256(std::span<const uint8_t>(data)));
}

Sha1Digest sha1(std::span<const uint8_t> data) {
    Sha1Digest digest{};
    unsigned int length = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx == nullptr) {
        return digest;
    }
    if (EVP_DigestInit_ex(ctx, EVP_sha1(), nullptr) == 1) {
        EVP_DigestUpdate(ctx, data.data(), data.size());
        EVP_DigestFinal_ex(ctx, digest.data(), &length);
    }
    EVP_MD_CTX_free(ctx);
    return digest;
}

std::string sha1Hex(std::string_view data) {
    const Sha1Digest digest =
        sha1(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(data.data()), data.size()));
    return toHex(digest);
}

Md5Digest md5(std::span<const uint8_t> data) {
    Md5Digest digest{};
    unsigned int length = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx == nullptr) {
        return digest;
    }
    if (EVP_DigestInit_ex(ctx, EVP_md5(), nullptr) == 1) {
        EVP_DigestUpdate(ctx, data.data(), data.size());
        EVP_DigestFinal_ex(ctx, digest.data(), &length);
    }
    EVP_MD_CTX_free(ctx);
    return digest;
}

std::string md5Hex(std::string_view data) {
    const Md5Digest digest =
        md5(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(data.data()), data.size()));
    return toHex(digest);
}

Digest hmacSha256(std::string_view key, std::string_view message) {
    Digest result{};
    unsigned int length = 0;
    HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
         reinterpret_cast<const unsigned char*>(message.data()), message.size(), result.data(), &length);
    return result;
}

std::string hmacSha256Hex(std::string_view key, std::string_view message) {
    return toHex(hmacSha256(key, message));
}

std::vector<uint8_t> randomBytes(size_t count) {
    std::vector<uint8_t> bytes(count);
    if (count == 0) {
        return bytes;
    }
    if (RAND_bytes(bytes.data(), static_cast<int>(count)) != 1) {
        // Fall back to a counter mixed with the clock: the fallback is only
        // used for nonces, never for key material.
        static uint64_t counter = 0;
        const auto seed = std::chrono::steady_clock::now().time_since_epoch().count();
        for (size_t i = 0; i < count; ++i) {
            const uint64_t seedBits = static_cast<uint64_t>(seed);
            const uint64_t mixed = (seedBits >> (i % 8 * 8)) ^ (counter + i) ^
                                   (static_cast<uint64_t>(i) * 31u);
            bytes[i] = static_cast<uint8_t>(mixed & 0xFFu);
        }
        ++counter;
        LUM_WARN(kSubsystem, "RAND_bytes failed, using degraded nonce source");
    }
    return bytes;
}

std::string randomHex(size_t byteCount) {
    return toHex(randomBytes(byteCount));
}

std::string randomToken(size_t length) {
    static constexpr char kAlphabet[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    const std::vector<uint8_t> bytes = randomBytes(length);
    std::string out;
    out.reserve(length);
    for (const uint8_t byte : bytes) {
        out.push_back(kAlphabet[byte % 36]);
    }
    return out;
}

Result<std::vector<uint8_t>> signRsaSha256(std::string_view data, std::string_view privateKeyPem) {
    return signDigest(data, privateKeyPem, EVP_sha256());
}

bool verifyRsaSha256(std::string_view data, std::span<const uint8_t> signature,
                     std::string_view publicKeyPem) {
    return verifyDigest(data, signature, publicKeyPem, EVP_sha256());
}

Result<std::vector<uint8_t>> signRsaSha1(std::string_view data, std::string_view privateKeyPem) {
    return signDigest(data, privateKeyPem, EVP_sha1());
}

bool verifyRsaSha1(std::string_view data, std::span<const uint8_t> signature,
                   std::string_view publicKeyPem) {
    return verifyDigest(data, signature, publicKeyPem, EVP_sha1());
}

Result<std::pair<std::string, std::string>> generateRsaKeyPair(int bits) {
    drainOpenSslErrors();
    EVP_PKEY_CTX* keyContext = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
    if (keyContext == nullptr) {
        return Error(ErrorCode::CRYPTO_FAILURE, "EVP_PKEY_CTX_new_id failed");
    }
    struct CtxGuard {
        EVP_PKEY_CTX* ctx;
        ~CtxGuard() { EVP_PKEY_CTX_free(ctx); }
    } ctxGuard{keyContext};

    EVP_PKEY* generated = nullptr;
    if (EVP_PKEY_keygen_init(keyContext) != 1 ||
        EVP_PKEY_CTX_set_rsa_keygen_bits(keyContext, bits) != 1 ||
        EVP_PKEY_keygen(keyContext, &generated) != 1) {
        return Error(ErrorCode::CRYPTO_FAILURE, "RSA key generation failed: " + opensslError());
    }
    struct KeyGuard {
        EVP_PKEY* key;
        ~KeyGuard() { EVP_PKEY_free(key); }
    } keyGuard{generated};

    BioPtr privateBio(BIO_new(BIO_s_mem()), &BIO_free_all);
    BioPtr publicBio(BIO_new(BIO_s_mem()), &BIO_free_all);
    if (!privateBio || !publicBio) {
        return Error(ErrorCode::CRYPTO_FAILURE, "cannot allocate BIO");
    }
    if (PEM_write_bio_PrivateKey(privateBio.get(), generated, nullptr, nullptr, 0, nullptr, nullptr) != 1 ||
        PEM_write_bio_PUBKEY(publicBio.get(), generated) != 1) {
        return Error(ErrorCode::CRYPTO_FAILURE, "cannot serialise key: " + opensslError());
    }

    char* privateData = nullptr;
    const long privateSize = BIO_get_mem_data(privateBio.get(), &privateData);
    char* publicData = nullptr;
    const long publicSize = BIO_get_mem_data(publicBio.get(), &publicData);
    if (privateSize <= 0 || publicSize <= 0) {
        return Error(ErrorCode::CRYPTO_FAILURE, "serialised key is empty");
    }
    return std::pair<std::string, std::string>(
        std::string(privateData, static_cast<size_t>(privateSize)),
        std::string(publicData, static_cast<size_t>(publicSize)));
}

} // namespace zephyr::crypto
