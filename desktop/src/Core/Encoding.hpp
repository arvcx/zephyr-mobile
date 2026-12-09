#pragma once

// Hex and base64 helpers shared by the crypto layer, the packet inspector and
// the credential store. Implemented locally so the engine keeps a single,
// testable definition instead of relying on platform behaviour.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace zephyr::core {

std::string toHex(std::span<const uint8_t> bytes);
std::string toHex(std::string_view bytes);

/// Parses hex text. Whitespace, ':' and '-' separators are ignored.
std::vector<uint8_t> fromHex(std::string_view text);

std::string base64Encode(std::span<const uint8_t> bytes);
std::string base64Encode(std::string_view bytes);

/// Lenient base64 decoder: unknown characters are skipped, missing padding is
/// tolerated. Returns an empty string only when no valid data is present.
std::vector<uint8_t> base64Decode(std::string_view text);

} // namespace zephyr::core
