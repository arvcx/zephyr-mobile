#pragma once

// Sprite atlas decoding.
//
// Growtopia's texture files come in two nested containers:
//
//   RTPACK  32 byte header, then a zlib stream
//   RTTXTR  124 byte header, then w * h * 4 bytes of RGBA
//
// Both layouts were verified byte for byte against real atlases from the game
// client: a 1024x1024 tiles_page17.rttex inflates to exactly the size its
// RTPACK header declares, its RTTXTR header declares format 5121 (GL_RGBA,
// one byte per channel) and bufferLength equal to width * height * 4.
//
// Pixel rows are stored bottom up, so a decode flips them. That was confirmed
// visually, not assumed: rendering tiles_page17 without the flip puts every
// banner's pole above its cloth and every balloon below the ground it floats
// over.
//
// This lives in the game layer rather than the UI layer so it is covered by
// the engine test suite; the renderer only uploads what comes out of it.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.hpp"

namespace zephyr::game {

using core::Error;
using core::ErrorCode;
using core::Status;

/// Edge length of one world tile, in pixels. Every sprite in the atlas is this
/// size and the tile grid is exactly this.
inline constexpr int kTilePixels = 32;

/// A decoded atlas: tightly packed RGBA rows, top row first.
struct AtlasImage {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;

    [[nodiscard]] bool empty() const noexcept { return width <= 0 || height <= 0; }
    /// Non zero when the decoded size matches what the header declared, which
    /// is the cheapest way to catch a truncated decode.
    [[nodiscard]] bool consistent() const noexcept {
        return rgba.size() == static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    }
};

namespace rttex {

/// Container magic.
inline constexpr std::string_view kPackMagic = "RTPACK";
inline constexpr std::string_view kImageMagic = "RTTXTR";

/// RTPACK: magic + 26 more bytes, then the compressed stream.
inline constexpr size_t kPackHeaderSize = 32;
/// RTTXTR: magic + 118 more bytes, then the pixels.
inline constexpr size_t kImageHeaderSize = 124;
/// The only pixel layout the client ships: GL_RGBA with one byte per channel.
inline constexpr int32_t kFormatRgba = 5121;

[[nodiscard]] bool looksLikeAtlas(std::span<const uint8_t> data) noexcept;

/// Decodes an atlas, inflating and flipping as needed. A file that is neither
/// container, or that declares a layout this engine cannot read, is reported
/// rather than approximated.
Status decode(std::span<const uint8_t> data, AtlasImage& out);

/// Reads a file and decodes it.
Status loadFile(const std::string& path, AtlasImage& out);

} // namespace rttex

} // namespace zephyr::game
