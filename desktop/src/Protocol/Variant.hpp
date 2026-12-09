#pragma once

// The Variant: the atom of the game's data format.
//
// A variant is a type tag plus a value. Both the legacy four type format and
// the extended numeric format are supported on read; writing always uses the
// extended format, which every current server understands.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "Core/Error.hpp"
#include "Protocol/PacketTypes.hpp"
#include "Protocol/Serialization.hpp"

namespace zephyr::protocol {

class VariantList;

/// Deepest nesting a variant list may reach before the parser refuses it. The
/// real game nests one list inside another at most a couple of levels; the
/// limit exists so a payload of repeated list tags is an error rather than a
/// stack overflow.
inline constexpr int kMaxVariantDepth = 32;

/// Two and three component float vectors, which the game carries as their own
/// variant types rather than as repeated scalars.
struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};
struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

class Variant {
public:
    using Type = uint8_t;

    /// Type tags as they appear on the wire. These are the game's numbers, not
    /// a local enum: they are read out of both GrowNest (src/protocol/variant.rs)
    /// and GTPS (MintSource/MintVariant/variant.go), which agree exactly.
    ///
    /// The game has no 8, 16 or 64 bit widths and no double. Locally wider
    /// values are narrowed on write, so a tag above is all a reader can ever
    /// observe.
    static constexpr Type kUnused = 0;
    static constexpr Type kFloat32 = 1;
    static constexpr Type kString = 2;
    static constexpr Type kVector2 = 3;
    static constexpr Type kVector3 = 4;
    static constexpr Type kUInt32 = 5;
    static constexpr Type kInt32 = 9;

    /// Nested lists. Not one of the numbers the game itself uses, but it is the
    /// tag GrowNest emits for a nested list, so it round trips with it.
    static constexpr Type kList = 13;

    /// Nested lists are held through a pointer so the two types can reference
    /// each other without a fragile ordering dance in every translation unit.
    using ListPtr = std::shared_ptr<VariantList>;
    using Value = std::variant<int32_t, std::string, float, double, uint64_t, int64_t, int8_t, uint16_t,
                               uint32_t, int16_t, uint8_t, ListPtr, Vec2, Vec3>;

    Variant() : value_(int32_t(0)) {}
    Variant(int32_t value) : value_(value) {}                      // NOLINT
    Variant(int64_t value) : value_(static_cast<int64_t>(value)) {} // NOLINT
    Variant(uint32_t value) : value_(static_cast<uint32_t>(value)) {} // NOLINT
    Variant(float value) : value_(value) {}                        // NOLINT
    Variant(double value) : value_(value) {}                       // NOLINT
    Variant(bool value) : value_(static_cast<int32_t>(value ? 1 : 0)) {} // NOLINT
    Variant(const char* value) : value_(std::string(value ? value : "")) {} // NOLINT
    Variant(std::string value) : value_(std::move(value)) {}      // NOLINT
    Variant(std::string_view value) : value_(std::string(value)) {} // NOLINT
    Variant(uint8_t value) : value_(value) {}                     // NOLINT

    Variant(Vec2 value) : value_(value) {}                         // NOLINT
    Variant(Vec3 value) : value_(value) {}                         // NOLINT

    /// Builds a variant that owns a nested list.
    static Variant makeList(VariantList list);

    /// Explicit constructors for the widths that would otherwise be ambiguous.
    static Variant makeUnsigned(uint64_t value);
    static Variant makeSigned(int64_t value);
    static Variant makeUnsignedWord(uint16_t value);
    static Variant makeSignedWord(int16_t value);
    static Variant makeDouble(double value);

    /// Wire type tag of the held value. Several local widths share a tag,
    /// because the wire format has no way to tell them apart.
    [[nodiscard]] Type type() const noexcept;
    [[nodiscard]] bool isString() const noexcept { return std::holds_alternative<std::string>(value_); }
    [[nodiscard]] bool isNumber() const noexcept;
    [[nodiscard]] bool isList() const noexcept {
        return std::holds_alternative<ListPtr>(value_);
    }

    [[nodiscard]] int32_t asInt(int32_t fallback = 0) const;
    [[nodiscard]] int64_t asInt64(int64_t fallback = 0) const;
    [[nodiscard]] uint32_t asUInt(uint32_t fallback = 0) const;
    [[nodiscard]] float asFloat(float fallback = 0.0f) const;
    [[nodiscard]] double asDouble(double fallback = 0.0) const;
    [[nodiscard]] bool asBool(bool fallback = false) const;
    [[nodiscard]] std::string asString(std::string fallback = {}) const;
    [[nodiscard]] const Vec2* vec2() const noexcept { return std::get_if<Vec2>(&value_); }
    [[nodiscard]] const Vec3* vec3() const noexcept { return std::get_if<Vec3>(&value_); }
    [[nodiscard]] const VariantList& asList() const;
    [[nodiscard]] VariantList& asList();
    [[nodiscard]] VariantList* listPtr();

    /// Renders the value for the packet inspector. Strings are returned as is,
    /// numbers and nested lists get a readable representation.
    [[nodiscard]] std::string toString() const;
    [[nodiscard]] std::string toHex() const;

    void serialize(ByteWriter& writer) const;
    /// `depth` is the nesting level this value sits at, used to stop a crafted
    /// packet of repeated list tags from recursing until the stack is gone.
    static Result<Variant> parse(ByteReader& reader, int depth = 0);

    bool operator==(const Variant& other) const;
    bool operator!=(const Variant& other) const { return !(*this == other); }

private:
    friend class VariantList;
    [[nodiscard]] core::Status validateForWire(int depth) const;
    Value value_;
};

} // namespace zephyr::protocol
