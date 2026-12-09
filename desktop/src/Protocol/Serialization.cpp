#include "Protocol/Serialization.hpp"

#include <algorithm>
#include <limits>
#include <zlib.h>

namespace zephyr::protocol {

// ---------------------------------------------------------------------------
// ByteWriter
// ---------------------------------------------------------------------------

void ByteWriter::writeU16(uint16_t value) {
    buffer_.push_back(static_cast<uint8_t>(value & 0xFF));
    buffer_.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
}

void ByteWriter::writeU32(uint32_t value) {
    buffer_.push_back(static_cast<uint8_t>(value & 0xFF));
    buffer_.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    buffer_.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    buffer_.push_back(static_cast<uint8_t>((value >> 24) & 0xFF));
}

void ByteWriter::writeI32(int32_t value) { writeU32(static_cast<uint32_t>(value)); }

void ByteWriter::writeU64(uint64_t value) {
    writeU32(static_cast<uint32_t>(value & 0xFFFFFFFFULL));
    writeU32(static_cast<uint32_t>((value >> 32) & 0xFFFFFFFFULL));
}

void ByteWriter::writeI64(int64_t value) { writeU64(static_cast<uint64_t>(value)); }

void ByteWriter::writeF32(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    writeU32(bits);
}

void ByteWriter::writeF64(double value) {
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    writeU64(bits);
}

void ByteWriter::writeBytes(std::span<const uint8_t> bytes) {
    if (!bytes.empty()) buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
}

void ByteWriter::writeBytes(const void* data, size_t size) {
    if (size == 0) return;
    const auto* bytes = static_cast<const uint8_t*>(data);
    buffer_.insert(buffer_.end(), bytes, bytes + size);
}

void ByteWriter::writeString(std::string_view text) {
    writeU32(static_cast<uint32_t>(text.size()));
    buffer_.insert(buffer_.end(), text.begin(), text.end());
}

core::Status ByteWriter::writeZlibCompressed(std::span<const uint8_t> data) {
    if (data.size() > std::numeric_limits<uLong>::max()) {
        return core::Error(core::ErrorCode::PACKET_TOO_LARGE, "zlib input exceeds the size limit");
    }
    uLongf bound = compressBound(static_cast<uLong>(data.size()));
    if (bound < data.size() || bound > std::numeric_limits<uint32_t>::max()) {
        return core::Error(core::ErrorCode::PACKET_TOO_LARGE, "zlib block exceeds the wire size limit");
    }
    std::vector<uint8_t> scratch(bound);
    const uint8_t empty = 0;
    const auto* input = data.empty() ? &empty : data.data();
    const int result = compress2(scratch.data(), &bound, input, static_cast<uLong>(data.size()), 6);
    if (result != Z_OK) {
        return core::Error(core::ErrorCode::PACKET_PARSE_ERROR, "zlib compression failed")
            .with("zlib", std::to_string(result));
    }
    writeU32(static_cast<uint32_t>(bound));
    writeBytes(scratch.data(), bound);
    return core::Status::ok();
}

void ByteWriter::patchU32(size_t offset, uint32_t value) {
    if (offset > buffer_.size() || buffer_.size() - offset < sizeof(value)) {
        return;
    }
    buffer_[offset] = static_cast<uint8_t>(value & 0xFF);
    buffer_[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    buffer_[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    buffer_[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}

// ---------------------------------------------------------------------------
// ByteReader
// ---------------------------------------------------------------------------

void ByteReader::skip(size_t bytes) noexcept {
    if (!has(bytes)) {
        overflow_ = true;
        offset_ = size_;
        return;
    }
    offset_ += bytes;
}

uint8_t ByteReader::readU8() noexcept {
    if (!has(1)) {
        overflow_ = true;
        return 0;
    }
    return data_[offset_++];
}

uint16_t ByteReader::readU16() noexcept {
    if (!has(2)) {
        overflow_ = true;
        return 0;
    }
    const uint16_t value = static_cast<uint16_t>(static_cast<uint16_t>(data_[offset_]) |
                                                 (static_cast<uint16_t>(data_[offset_ + 1]) << 8));
    offset_ += 2;
    return value;
}

uint32_t ByteReader::readU32() noexcept {
    if (!has(4)) {
        overflow_ = true;
        return 0;
    }
    const uint32_t value = static_cast<uint32_t>(data_[offset_]) |
                           (static_cast<uint32_t>(data_[offset_ + 1]) << 8) |
                           (static_cast<uint32_t>(data_[offset_ + 2]) << 16) |
                           (static_cast<uint32_t>(data_[offset_ + 3]) << 24);
    offset_ += 4;
    return value;
}

int32_t ByteReader::readI32() noexcept { return static_cast<int32_t>(readU32()); }

uint64_t ByteReader::readU64() noexcept {
    const uint64_t low = readU32();
    const uint64_t high = readU32();
    return low | (high << 32);
}

int64_t ByteReader::readI64() noexcept { return static_cast<int64_t>(readU64()); }

float ByteReader::readF32() noexcept {
    const uint32_t bits = readU32();
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

double ByteReader::readF64() noexcept {
    const uint64_t bits = readU64();
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

std::span<const uint8_t> ByteReader::readBytes(size_t bytes) noexcept {
    if (!has(bytes)) {
        overflow_ = true;
        return {};
    }
    if (data_ == nullptr) return {};
    const auto* begin = data_ + offset_;
    offset_ += bytes;
    return std::span<const uint8_t>(begin, bytes);
}

std::string ByteReader::readString(size_t maxLength) {
    const uint32_t length = readU32();
    if (overflow_) {
        return {};
    }
    if (length > maxLength) {
        overflow_ = true;
        return {};
    }
    const auto bytes = readBytes(length);
    if (bytes.empty()) return {};
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::vector<uint8_t> ByteReader::readZlibDecompressed(size_t maxOutput) {
    const uint32_t compressedSize = readU32();
    if (overflow_) {
        return {};
    }
    const auto bytes = readBytes(compressedSize);
    if (overflow_ || bytes.empty()) {
        overflow_ = true;
        return {};
    }

    // Grow on Z_BUF_ERROR instead of handing back a truncated prefix.
    maxOutput = std::min<size_t>(maxOutput, std::numeric_limits<uLongf>::max());
    const size_t limit = std::max<size_t>(maxOutput, 1);
    const size_t estimate = bytes.size() > limit / 4 ? limit : bytes.size() * 4;
    size_t capacity = std::min<size_t>(limit, std::max<size_t>(estimate, 1u << 16));
    while (true) {
        std::vector<uint8_t> output(capacity);
        uLongf produced = static_cast<uLongf>(output.size());
        const int result =
            uncompress(output.data(), &produced, bytes.data(), static_cast<uLong>(bytes.size()));
        if (result == Z_OK && produced <= maxOutput) {
            output.resize(produced);
            return output;
        }
        if (result != Z_BUF_ERROR || capacity >= limit) {
            overflow_ = true;
            return {};
        }
        capacity = capacity > limit / 2 ? limit : capacity * 2;
    }
}

} // namespace zephyr::protocol
