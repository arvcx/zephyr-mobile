#include "Game/Render/Rttex.hpp"

#include <cstring>
#include <fstream>

#include <zlib.h>

#include "Protocol/Serialization.hpp"

namespace zephyr::game {

namespace rttex {

namespace {

std::string_view magicOf(std::span<const uint8_t> data) {
    if (data.size() < 6) {
        return {};
    }
    return std::string_view(reinterpret_cast<const char*>(data.data()), 6);
}

/// Inflates a zlib stream whose uncompressed size the container declares. The
/// declared size is used to size the output exactly, which avoids a growing
/// buffer for a multi megabyte atlas.
core::Status inflateExact(std::span<const uint8_t> input, size_t expected, std::vector<uint8_t>& out) {
    if (expected == 0 || expected > (256u * 1024u * 1024u)) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED,
                     "atlas declares an implausible uncompressed size")
            .with("size", std::to_string(expected));
    }
    out.resize(expected);
    uLongf produced = static_cast<uLongf>(expected);
    const int status = uncompress(out.data(), &produced, input.data(),
                                  static_cast<uLong>(input.size()));
    if (status != Z_OK || produced != expected) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "atlas could not be decompressed")
            .with("zlib", std::to_string(status))
            .with("produced", std::to_string(static_cast<uint64_t>(produced)))
            .with("expected", std::to_string(expected));
    }
    out.resize(static_cast<size_t>(produced));
    return core::Status::ok();
}

/// Reads the RTTXTR header and the pixels that follow it, flipping the rows.
core::Status decodeImage(std::span<const uint8_t> data, AtlasImage& out) {
    if (magicOf(data) != kImageMagic) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "atlas image block has a bad signature");
    }
    if (data.size() < kImageHeaderSize) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "atlas image header is truncated")
            .with("size", std::to_string(data.size()));
    }
    protocol::ByteReader reader(data);
    reader.seek(6);
    (void)reader.readU8(); // version
    (void)reader.readU8(); // reserved
    const int32_t height = reader.readI32();
    const int32_t width = reader.readI32();
    const int32_t format = reader.readI32();
    (void)reader.readI32(); // original height
    (void)reader.readI32(); // original width
    (void)reader.readU8();  // has alpha
    const uint8_t compressed = reader.readU8();
    (void)reader.readU16(); // reserved flags
    (void)reader.readI32(); // mipmap count
    for (int i = 0; i < 16; ++i) {
        (void)reader.readI32(); // reserved
    }
    (void)reader.readI32(); // mipmap height
    (void)reader.readI32(); // mipmap width
    const int32_t bufferLength = reader.readI32();

    if (format != kFormatRgba) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "atlas uses an unsupported pixel format")
            .with("format", std::to_string(format));
    }
    if (compressed != 0) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "atlas pixels are block compressed")
            .with("isCompressed", std::to_string(compressed));
    }
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "atlas has implausible dimensions")
            .with("width", std::to_string(width))
            .with("height", std::to_string(height));
    }
    const size_t expected = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    if (bufferLength > 0 && static_cast<size_t>(bufferLength) != expected) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED,
                     "atlas pixel buffer does not match its dimensions")
            .with("bufferLength", std::to_string(bufferLength))
            .with("expected", std::to_string(expected));
    }
    if (data.size() < kImageHeaderSize + expected) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "atlas pixels are truncated")
            .with("have", std::to_string(data.size() - kImageHeaderSize))
            .with("need", std::to_string(expected));
    }

    out.width = width;
    out.height = height;
    out.rgba.resize(expected);
    const size_t stride = static_cast<size_t>(width) * 4u;
    const uint8_t* source = data.data() + kImageHeaderSize;
    // Rows are stored bottom up, so the last stored row is the first drawn one.
    for (int y = 0; y < height; ++y) {
        const uint8_t* from = source + static_cast<size_t>(height - 1 - y) * stride;
        std::memcpy(out.rgba.data() + static_cast<size_t>(y) * stride, from, stride);
    }
    return core::Status::ok();
}

} // namespace

bool looksLikeAtlas(std::span<const uint8_t> data) noexcept {
    const std::string_view magic = magicOf(data);
    return magic == kPackMagic || magic == kImageMagic;
}

Status decode(std::span<const uint8_t> data, AtlasImage& out) {
    out = AtlasImage{};
    const std::string_view magic = magicOf(data);
    if (magic == kImageMagic) {
        return decodeImage(data, out);
    }
    if (magic != kPackMagic) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED,
                     "file is not a Growtopia atlas (expected RTPACK or RTTXTR)")
            .with("magic", std::string(magic));
    }
    if (data.size() <= kPackHeaderSize) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "atlas container is truncated")
            .with("size", std::to_string(data.size()));
    }
    protocol::ByteReader reader(data);
    reader.seek(8);
    const uint32_t compressedSize = reader.readU32();
    const uint32_t decompressedSize = reader.readU32();
    (void)reader.readU8(); // compression type; the stream itself says what it is

    if (compressedSize != 0 && kPackHeaderSize + compressedSize > data.size()) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "atlas stream is shorter than its header claims")
            .with("declared", std::to_string(compressedSize))
            .with("available", std::to_string(data.size() - kPackHeaderSize));
    }

    std::vector<uint8_t> inflated;
    core::Status status =
        inflateExact(data.subspan(kPackHeaderSize), decompressedSize, inflated);
    if (!status.isOk()) {
        return status;
    }
    return decodeImage(inflated, out);
}

Status loadFile(const std::string& path, AtlasImage& out) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "atlas file could not be opened").with("path", path);
    }
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(stream)),
                                    std::istreambuf_iterator<char>());
    const Status status = decode(bytes, out);
    if (!status.isOk()) {
        return Error(status.error().code(), std::string(status.error().message()))
            .with("path", path);
    }
    return status;
}

} // namespace rttex

} // namespace zephyr::game
