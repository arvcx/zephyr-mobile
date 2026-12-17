#include "Bot/SaveDat.hpp"

#include <cstdint>

namespace zephyr::bot {

namespace {

/// The window of flag bytes between a field's name and its length prefix.
///
/// Measured against the observed layout (`Token`, then five to nine option
/// bytes, then the uint32), so the scan starts at five. Anything narrower misses
/// the field entirely; anything wider starts reading the length out of the
/// value itself.
constexpr size_t kMinGap = 5;
constexpr size_t kMaxGap = 10;

/// A refresh token is a few hundred bytes. The bounds are wide on purpose —
/// they are here to reject an absurd length, not to guess the real one.
constexpr uint32_t kMinTokenLength = 50;
constexpr uint32_t kMaxTokenLength = 4000;

bool isPlausibleToken(const std::string_view value) {
    if (value.empty()) {
        return false;
    }
    for (const char ch : value) {
        const unsigned char c = static_cast<unsigned char>(ch);
        // A token is text on the wire; a length that lands on binary data means
        // the prefix was read from the middle of a value, not from a length.
        if (c < 0x20 || c == 0x7F) {
            return false;
        }
    }
    return true;
}

constexpr std::string_view kFieldName = "Token";
constexpr std::string_view kSkipPrefix = "FCM";

} // namespace

std::string refreshTokenFromSaveDat(std::string_view blob) {
    size_t at = 0;
    while ((at = blob.find(kFieldName, at)) != std::string_view::npos) {
        // `FCMToken` contains `Token`; a notification id is not a credential.
        if (at >= kSkipPrefix.size() &&
            blob.substr(at - kSkipPrefix.size(), kSkipPrefix.size()) == kSkipPrefix) {
            at += kFieldName.size();
            continue;
        }
        const size_t nameEnd = at + kFieldName.size();
        for (size_t gap = kMinGap; gap <= kMaxGap; ++gap) {
            const size_t lengthAt = nameEnd + gap;
            if (lengthAt + sizeof(uint32_t) > blob.size()) {
                break;
            }
            uint32_t length = 0;
            for (size_t i = 0; i < sizeof(uint32_t); ++i) {
                length |= static_cast<uint32_t>(static_cast<unsigned char>(blob[lengthAt + i]))
                          << (8 * i);
            }
            if (length < kMinTokenLength || length > kMaxTokenLength) {
                continue;
            }
            const size_t valueAt = lengthAt + sizeof(uint32_t);
            if (valueAt + length > blob.size()) {
                continue;
            }
            const std::string_view value = blob.substr(valueAt, length);
            if (isPlausibleToken(value)) {
                return std::string(value);
            }
        }
        at = nameEnd;
    }
    return {};
}

bool looksLikeSaveDat(std::string_view blob) {
    return !refreshTokenFromSaveDat(blob).empty();
}

} // namespace zephyr::bot
