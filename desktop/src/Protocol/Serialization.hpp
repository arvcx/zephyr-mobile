#pragma once

// Little endian, bounds checked binary reader/writer.
//
// Every byte Zephyr reads from the network goes through these types, so a
// malformed or hostile packet produces a PACKET_TRUNCATED error instead of
// undefined behaviour.

#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.hpp"

namespace zephyr::protocol {

class ByteWriter {
public:
    ByteWriter() = default;
    explicit ByteWriter(std::vector<uint8_t> initial) : buffer_(std::move(initial)) {}

    void writeU8(uint8_t value) { buffer_.push_back(value); }
    void writeU16(uint16_t value);
    void writeU32(uint32_t value);
    void writeI32(int32_t value);
    void writeU64(uint64_t value);
    void writeI64(int64_t value);
    void writeF32(float value);
    void writeF64(double value);
    void writeBytes(std::span<const uint8_t> bytes);
    void writeBytes(const void* data, size_t size);
    void writeString(std::string_view text);
    [[nodiscard]] core::Status writeZlibCompressed(std::span<const uint8_t> data);

    void patchU32(size_t offset, uint32_t value);

    [[nodiscard]] const std::vector<uint8_t>& buffer() const noexcept { return buffer_; }
    [[nodiscard]] std::vector<uint8_t> take() { return std::move(buffer_); }
    [[nodiscard]] size_t size() const noexcept { return buffer_.size(); }
    [[nodiscard]] bool empty() const noexcept { return buffer_.empty(); }
    void clear() { buffer_.clear(); }
    void reserve(size_t bytes) { buffer_.reserve(bytes); }

private:
    std::vector<uint8_t> buffer_;
};

class ByteReader {
public:
    ByteReader() = default;
    ByteReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}
    explicit ByteReader(std::span<const uint8_t> data) : data_(data.data()), size_(data.size()) {}

    [[nodiscard]] bool has(size_t bytes) const noexcept { return bytes <= remaining(); }
    [[nodiscard]] size_t remaining() const noexcept { return size_ - offset_; }
    [[nodiscard]] size_t offset() const noexcept { return offset_; }
    [[nodiscard]] bool overflowed() const noexcept { return overflow_; }
    [[nodiscard]] const uint8_t* data() const noexcept { return data_; }
    [[nodiscard]] size_t size() const noexcept { return size_; }

    void seek(size_t offset) noexcept {
        if (offset > size_) {
            offset_ = size_;
            overflow_ = true;
            return;
        }
        offset_ = offset;
    }

    void skip(size_t bytes) noexcept;

    uint8_t readU8() noexcept;
    uint16_t readU16() noexcept;
    uint32_t readU32() noexcept;
    int32_t readI32() noexcept;
    uint64_t readU64() noexcept;
    int64_t readI64() noexcept;
    float readF32() noexcept;
    double readF64() noexcept;
    std::span<const uint8_t> readBytes(size_t bytes) noexcept;
    std::string readString(size_t maxLength = 4096);
    std::vector<uint8_t> readZlibDecompressed(size_t maxOutput = 8u * 1024u * 1024u);

private:
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    size_t offset_ = 0;
    bool overflow_ = false;
};

} // namespace zephyr::protocol
