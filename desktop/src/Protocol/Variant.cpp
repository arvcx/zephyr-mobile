#include "Protocol/Variant.hpp"

#include <cmath>
#include <cstdio>
#include <iterator>
#include <sstream>

#include "Core/Encoding.hpp"

#include "Protocol/VariantList.hpp"

namespace zephyr::protocol {

bool Variant::isNumber() const noexcept {
    // index 1 is std::string and index 11 is a nested list.
    return value_.index() != 1 && value_.index() != 11;
}

int32_t Variant::asInt(int32_t fallback) const {
    switch (value_.index()) {
    case 0: return std::get<0>(value_);
    case 2: return static_cast<int32_t>(std::get<2>(value_));
    case 3: return static_cast<int32_t>(std::get<3>(value_));
    case 4: return static_cast<int32_t>(std::get<4>(value_));
    case 5: return static_cast<int32_t>(std::get<5>(value_));
    case 6: return std::get<6>(value_);
    case 7: return std::get<7>(value_);
    case 8: return static_cast<int32_t>(std::get<8>(value_));
    case 9: return std::get<9>(value_);
    case 10: return std::get<10>(value_);
    default: return fallback;
    }
}

int64_t Variant::asInt64(int64_t fallback) const {
    switch (value_.index()) {
    case 4: return static_cast<int64_t>(std::get<4>(value_));
    case 5: return std::get<5>(value_);
    case 0: return std::get<0>(value_);
    case 2: return static_cast<int64_t>(std::get<2>(value_));
    case 3: return static_cast<int64_t>(std::get<3>(value_));
    case 8: return std::get<8>(value_);
    case 7: return std::get<7>(value_);
    case 9: return std::get<9>(value_);
    case 6: return std::get<6>(value_);
    case 10: return std::get<10>(value_);
    default: return fallback;
    }
}

uint32_t Variant::asUInt(uint32_t fallback) const {
    const int64_t wide = asInt64(static_cast<int64_t>(fallback));
    if (wide < 0) {
        return fallback;
    }
    return static_cast<uint32_t>(wide);
}

float Variant::asFloat(float fallback) const {
    switch (value_.index()) {
    case 2: return std::get<2>(value_);
    case 3: return static_cast<float>(std::get<3>(value_));
    case 0: return static_cast<float>(std::get<0>(value_));
    default: return static_cast<float>(asInt64(static_cast<int64_t>(fallback)));
    }
}

double Variant::asDouble(double fallback) const {
    switch (value_.index()) {
    case 3: return std::get<3>(value_);
    case 2: return std::get<2>(value_);
    default: return static_cast<double>(asInt64(static_cast<int64_t>(fallback)));
    }
}

bool Variant::asBool(bool fallback) const {
    if (isString()) {
        const std::string text = asString();
        if (text == "true" || text == "1") {
            return true;
        }
        if (text == "false" || text == "0" || text.empty()) {
            return false;
        }
        return fallback;
    }
    return asInt64(0) != 0;
}

std::string Variant::asString(std::string fallback) const {
    if (isString()) {
        return std::get<1>(value_);
    }
    if (isList()) {
        std::string out = "[";
        for (const auto& entry : asList()) {
            out += entry.asString();
            out += ", ";
        }
        if (out.size() > 2) {
            out.pop_back();
            out.pop_back();
        }
        out += ']';
        return out;
    }
    if (!isNumber()) {
        return fallback;
    }

    switch (value_.index()) {
    case 0: return std::to_string(std::get<0>(value_));
    case 2: {
        char buffer[40];
        std::snprintf(buffer, sizeof(buffer), "%g", static_cast<double>(std::get<2>(value_)));
        return buffer;
    }
    case 3: {
        char buffer[40];
        std::snprintf(buffer, sizeof(buffer), "%g", std::get<3>(value_));
        return buffer;
    }
    default: return std::to_string(asInt64(0));
    }
}

Variant Variant::makeUnsigned(uint64_t value) {
    Variant variant;
    variant.value_ = static_cast<uint64_t>(value);
    return variant;
}

Variant Variant::makeSigned(int64_t value) {
    Variant variant;
    variant.value_ = static_cast<int64_t>(value);
    return variant;
}

Variant Variant::makeUnsignedWord(uint16_t value) {
    Variant variant;
    variant.value_ = static_cast<uint16_t>(value);
    return variant;
}

Variant Variant::makeSignedWord(int16_t value) {
    Variant variant;
    variant.value_ = static_cast<int16_t>(value);
    return variant;
}

Variant Variant::makeDouble(double value) {
    Variant variant;
    variant.value_ = value;
    return variant;
}

Variant Variant::makeList(VariantList list) {
    Variant variant;
    variant.value_ = ListPtr(std::make_shared<VariantList>(std::move(list)));
    return variant;
}

const VariantList& Variant::asList() const {
    static const VariantList kEmpty;
    if (!isList()) {
        return kEmpty;
    }
    const ListPtr& list = std::get<11>(value_);
    return list ? *list : kEmpty;
}

VariantList* Variant::listPtr() {
    if (!isList()) {
        return nullptr;
    }
    return std::get<11>(value_).get();
}

VariantList& Variant::asList() {
    VariantList* list = listPtr();
    if (list != nullptr) {
        return *list;
    }
    Variant variant = makeList(VariantList{});
    value_ = variant.value_;
    return *std::get<11>(value_);
}

std::string Variant::toString() const { return asString(); }

std::string Variant::toHex() const {
    ByteWriter writer;
    serialize(writer);
    return core::toHex(std::span<const uint8_t>(writer.buffer().data(), writer.buffer().size()));
}

Variant::Type Variant::type() const noexcept {
    // Several local widths share a tag: the wire format carries no width, so a
    // reader cannot tell a uint16 from a uint32, only from a signed value.
    if (std::holds_alternative<std::string>(value_)) return kString;
    if (std::holds_alternative<float>(value_) || std::holds_alternative<double>(value_)) {
        return kFloat32;
    }
    if (std::holds_alternative<Vec2>(value_)) return kVector2;
    if (std::holds_alternative<Vec3>(value_)) return kVector3;
    if (std::holds_alternative<ListPtr>(value_)) return kList;
    if (std::holds_alternative<uint32_t>(value_) || std::holds_alternative<uint64_t>(value_) ||
        std::holds_alternative<uint16_t>(value_) || std::holds_alternative<uint8_t>(value_)) {
        return kUInt32;
    }
    return kInt32;
}

core::Status Variant::validateForWire(int depth) const {
    if (const auto* text = std::get_if<std::string>(&value_); text != nullptr &&
        text->size() > kMaxStringLength) {
        return Error(core::ErrorCode::PACKET_TOO_LARGE, "variant string exceeds the size limit");
    }
    if (isList()) {
        if (depth >= kMaxVariantDepth) {
            return Error(core::ErrorCode::PACKET_INVALID_TYPE, "variant nesting is too deep");
        }
        return asList().validateForWire(depth + 1);
    }
    return core::Status::ok();
}

void Variant::serialize(ByteWriter& writer) const {
    writer.writeU8(type());
    switch (value_.index()) {
    case 0:  // int32
        writer.writeI32(std::get<0>(value_));
        break;
    case 1:  // string
        writer.writeU32(static_cast<uint32_t>(std::get<1>(value_).size()));
        writer.writeBytes(std::get<1>(value_).data(), std::get<1>(value_).size());
        break;
    case 2:  // float
        writer.writeF32(std::get<2>(value_));
        break;
    case 3:  // double, narrowed: the game has no 64 bit float
        writer.writeF32(static_cast<float>(std::get<3>(value_)));
        break;
    case 4:  // uint64, narrowed
        writer.writeU32(static_cast<uint32_t>(std::get<4>(value_)));
        break;
    case 5:  // int64, narrowed
        writer.writeI32(static_cast<int32_t>(std::get<5>(value_)));
        break;
    case 6:  // int8
        writer.writeI32(std::get<6>(value_));
        break;
    case 7:  // uint16
        writer.writeU32(std::get<7>(value_));
        break;
    case 8:  // uint32
        writer.writeU32(std::get<8>(value_));
        break;
    case 9:  // int16
        writer.writeI32(std::get<9>(value_));
        break;
    case 10: // uint8
        writer.writeU32(static_cast<uint32_t>(std::get<10>(value_)));
        break;
    case 11: {  // nested list
        const VariantList& list = asList();
        list.serialize(writer);
        break;
    }
    case 12: {  // vec2
        const Vec2& v = std::get<12>(value_);
        writer.writeF32(v.x);
        writer.writeF32(v.y);
        break;
    }
    case 13: {  // vec3
        const Vec3& v = std::get<13>(value_);
        writer.writeF32(v.x);
        writer.writeF32(v.y);
        writer.writeF32(v.z);
        break;
    }
    default:
        writer.writeI32(0);
        break;
    }
}

Result<Variant> Variant::parse(ByteReader& reader, int depth) {
    const Type type = reader.readU8();
    if (reader.overflowed()) {
        return Error(core::ErrorCode::PACKET_TRUNCATED, "variant type byte missing");
    }
    if ((type == kInt32 || type == kUInt32 || type == kFloat32) &&
        !reader.has(sizeof(uint32_t))) {
        return Error(core::ErrorCode::PACKET_TRUNCATED, "variant scalar truncated");
    }

    switch (type) {
    case kInt32: return Variant(static_cast<int32_t>(reader.readU32()));
    case kString: {
        const uint32_t length = reader.readU32();
        if (reader.overflowed()) {
            return Error(core::ErrorCode::PACKET_TRUNCATED, "variant string length missing");
        }
        if (length > kMaxStringLength) {
            return Error(core::ErrorCode::PACKET_TOO_LARGE, "variant string exceeds the size limit")
                .with("length", std::to_string(length));
        }
        const auto bytes = reader.readBytes(length);
        if (reader.overflowed()) {
            return Error(core::ErrorCode::PACKET_TRUNCATED, "variant string body truncated");
        }
        if (bytes.empty()) return Variant(std::string{});
        return Variant(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    }
    case kFloat32: return Variant(reader.readF32());
    case kVector2: {
        const float x = reader.readF32();
        const float y = reader.readF32();
        if (reader.overflowed()) {
            return Error(core::ErrorCode::PACKET_TRUNCATED, "variant vec2 truncated");
        }
        return Variant(Vec2{x, y});
    }
    case kVector3: {
        const float x = reader.readF32();
        const float y = reader.readF32();
        const float z = reader.readF32();
        if (reader.overflowed()) {
            return Error(core::ErrorCode::PACKET_TRUNCATED, "variant vec3 truncated");
        }
        return Variant(Vec3{x, y, z});
    }
    case kUInt32: return Variant(static_cast<uint32_t>(reader.readU32()));
    case kList: {
        // A nested list is itself a list, so it carries the same u8 count and
        // the same per-entry index byte. The count check in VariantList::parse
        // bounds the *width* of each level, not the nesting, so without the
        // depth check three bytes per level turn a 300 KB payload into a stack
        // overflow -- a crash rather than an error, from data the server (or
        // anything between us and it) chooses.
        if (depth >= kMaxVariantDepth) {
            return Error(core::ErrorCode::PACKET_INVALID_TYPE, "variant nesting is too deep")
                .with("depth", std::to_string(depth));
        }
        Result<VariantList> nested = VariantList::parse(reader, depth + 1);
        if (nested.hasError()) {
            return nested.error();
        }
        return Variant::makeList(std::move(nested.value()));
    }
    default:
        return Error(core::ErrorCode::PACKET_INVALID_TYPE, "unknown variant type tag")
            .with("type", std::to_string(type));
    }
}

bool Variant::operator==(const Variant& other) const {
    // Equality is equality on the wire, not equality of the local C++ type.
    //
    // The wire has no 8, 16 or 64 bit widths and no double, so a value written
    // and read back is not the same local alternative it started as: a double
    // comes back as a float, a uint64 as a uint32. Comparing the stored
    // alternative indexes would make every round trip unequal, and comparing
    // the tag alone would call a string equal to a number. The encoded bytes
    // are the thing the server actually sees, so they are what is compared, and
    // that cannot drift away from the encoding.
    if (type() != other.type()) {
        return false;
    }
    ByteWriter mine;
    serialize(mine);
    ByteWriter theirs;
    other.serialize(theirs);
    return mine.buffer() == theirs.buffer();
}

} // namespace zephyr::protocol
