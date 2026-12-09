#include "Protocol/VariantList.hpp"

#include <limits>
#include <sstream>

#include "Protocol/Serialization.hpp"

namespace zephyr::protocol {

namespace {
const Variant kEmptyVariant{};
}

const Variant& VariantList::at(size_t index) const {
    if (index >= values_.size()) {
        return kEmptyVariant;
    }
    return values_[index];
}

Variant& VariantList::at(size_t index) {
    if (index >= values_.size()) {
        resize(index + 1);
    }
    return values_[index];
}

size_t VariantList::find(std::string_view key) const {
    if (values_.size() < 2) {
        return npos;
    }
    for (size_t i = 0; i + 1 < values_.size(); i += 2) {
        if (values_[i].asString() == key) {
            return i + 1;
        }
    }
    // Fall back to scanning odd positions: some packets are arrays whose first
    // element happens to be a string.
    for (size_t i = 1; i < values_.size(); i += 2) {
        if (values_[i].asString() == key) {
            return i;
        }
    }
    return npos;
}

void VariantList::set(std::string_view key, Variant value) {
    const size_t index = find(key);
    if (index != npos) {
        values_[index] = std::move(value);
        return;
    }
    values_.emplace_back(key);
    values_.push_back(std::move(value));
}

void VariantList::setOrReplace(std::string_view key, Variant value) {
    const size_t index = find(key);
    if (index != npos) {
        values_[index] = std::move(value);
        return;
    }
    set(key, std::move(value));
}

void VariantList::erase(std::string_view key) {
    const size_t index = find(key);
    if (index == npos || index == 0) {
        return;
    }
    values_.erase(values_.begin() + static_cast<ptrdiff_t>(index));
    values_.erase(values_.begin() + static_cast<ptrdiff_t>(index - 1));
}

Variant VariantList::get(std::string_view key) const {
    const size_t index = find(key);
    return index == npos ? Variant{} : values_[index];
}

Variant VariantList::getOr(size_t index, Variant fallback) const {
    return index < values_.size() ? values_[index] : std::move(fallback);
}

Variant VariantList::getOr(std::string_view key, Variant fallback) const {
    const size_t index = find(key);
    return index == npos ? std::move(fallback) : values_[index];
}

std::string VariantList::getString(std::string_view key, std::string fallback) const {
    const size_t index = find(key);
    return index == npos ? std::move(fallback) : values_[index].asString(std::move(fallback));
}

const VariantList* VariantList::getList(std::string_view key) const {
    const size_t index = find(key);
    if (index == npos || !values_[index].isList()) {
        return nullptr;
    }
    return &values_[index].asList();
}

std::string VariantList::keyAt(size_t index) const {
    if (index >= values_.size() || !values_[index].isString()) {
        return {};
    }
    return values_[index].asString();
}

std::string VariantList::toString() const {
    std::ostringstream out;
    for (size_t i = 0; i < values_.size(); ++i) {
        if (i > 0) {
            out << (values_[i - 1].isString() ? ": " : ", ");
        }
        out << values_[i].toString();
        if (values_[i].isString() && i + 1 < values_.size() && values_[i + 1].isString()) {
            // keep "key: value" formatting
        }
    }
    return out.str();
}

core::Status VariantList::validateForWire(int depth) const {
    if (values_.size() > std::numeric_limits<uint8_t>::max()) {
        return Error(core::ErrorCode::PACKET_TOO_LARGE, "variant list cannot exceed 255 entries");
    }
    for (const auto& value : values_) {
        const auto status = value.validateForWire(depth);
        if (!status.isOk()) return status;
    }
    return core::Status::ok();
}

void VariantList::serialize(ByteWriter& writer) const {
    // The count is a single byte, and every entry is preceded by its own index
    // byte. Both are from the game's format: GrowNest reads
    // "u8 count, then per entry {u8 index, u8 type, payload}" and GTPS writes
    // the same, so the index is positional and is written here rather than
    // being carried by the Variant.
    writer.writeU8(static_cast<uint8_t>(values_.size()));
    for (size_t i = 0; i < values_.size(); ++i) {
        writer.writeU8(static_cast<uint8_t>(i));
        values_[i].serialize(writer);
    }
}

Result<VariantList> VariantList::parse(ByteReader& reader, int depth) {
    const uint8_t count = reader.readU8();
    if (reader.overflowed()) {
        return Error(core::ErrorCode::PACKET_TRUNCATED, "variant list length missing");
    }
    // Each entry is at least an index byte plus a type byte, so a count larger
    // than the remaining buffer is proof of a malformed packet.
    if (count > reader.remaining() / 2) {
        return Error(core::ErrorCode::PACKET_TRUNCATED, "variant list count is impossible")
            .with("count", std::to_string(count));
    }

    VariantList list;
    list.reserve(count);
    for (uint8_t i = 0; i < count; ++i) {
        const uint8_t index = reader.readU8();
        if (reader.overflowed()) {
            return Error(core::ErrorCode::PACKET_TRUNCATED, "variant list index missing");
        }
        Result<Variant> value = Variant::parse(reader, depth);
        if (value.hasError()) {
            return value.error();
        }
        // The index is the entry's position and is ignored on read, exactly as
        // GrowNest does. Validating it would reject nothing real and would make
        // a reordered packet fail instead of parsing.
        static_cast<void>(index);
        list.push_back(value.value());
    }
    return list;
}

} // namespace zephyr::protocol
