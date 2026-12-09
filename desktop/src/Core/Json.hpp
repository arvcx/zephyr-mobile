#pragma once

// Minimal, dependency free JSON value used for configuration, storage,
// licensing and item/world metadata files.
//
// The parser is strict about malformed input: every external file is treated as
// untrusted and produces an Error instead of throwing or aborting.

#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.hpp"

namespace zephyr::core {

class JsonValue;

using JsonArray = std::vector<JsonValue>;
using JsonObject = std::map<std::string, JsonValue>;

class JsonValue {
public:
    enum class Type : uint8_t {
        Null = 0,
        Bool,
        Int,
        Double,
        String,
        Array,
        Object,
    };

    JsonValue() = default;
    JsonValue(std::nullptr_t) {}                                     // NOLINT(google-explicit-constructor)
    JsonValue(bool value) : type_(Type::Bool), bool_(value) {}        // NOLINT(google-explicit-constructor)
    JsonValue(int value) : type_(Type::Int), int_(value) {}           // NOLINT(google-explicit-constructor)
    JsonValue(int64_t value) : type_(Type::Int), int_(value) {}       // NOLINT(google-explicit-constructor)
    JsonValue(uint32_t value) : type_(Type::Int), int_(static_cast<int64_t>(value)) {} // NOLINT
    JsonValue(uint64_t value) : type_(Type::Int), int_(static_cast<int64_t>(value)) {} // NOLINT
    JsonValue(double value) : type_(Type::Double), double_(value) {} // NOLINT
    JsonValue(const char* value) : type_(Type::String), string_(value ? value : "") {} // NOLINT
    JsonValue(std::string value) : type_(Type::String), string_(std::move(value)) {}  // NOLINT

    static JsonValue array() {
        JsonValue value;
        value.type_ = Type::Array;
        return value;
    }

    static JsonValue array(JsonArray items) {
        JsonValue value;
        value.type_ = Type::Array;
        value.array_ = std::move(items);
        return value;
    }

    static JsonValue object() {
        JsonValue value;
        value.type_ = Type::Object;
        return value;
    }

    static JsonValue object(JsonObject members) {
        JsonValue value;
        value.type_ = Type::Object;
        value.object_ = std::move(members);
        return value;
    }

    [[nodiscard]] Type type() const noexcept { return type_; }
    [[nodiscard]] bool isNull() const noexcept { return type_ == Type::Null; }
    [[nodiscard]] bool isBool() const noexcept { return type_ == Type::Bool; }
    [[nodiscard]] bool isNumber() const noexcept { return type_ == Type::Int || type_ == Type::Double; }
    [[nodiscard]] bool isString() const noexcept { return type_ == Type::String; }
    [[nodiscard]] bool isArray() const noexcept { return type_ == Type::Array; }
    [[nodiscard]] bool isObject() const noexcept { return type_ == Type::Object; }

    [[nodiscard]] bool asBool(bool fallback = false) const noexcept;
    [[nodiscard]] int64_t asInt(int64_t fallback = 0) const noexcept;
    [[nodiscard]] double asDouble(double fallback = 0.0) const noexcept;
    [[nodiscard]] std::string asString(std::string fallback = {}) const;
    [[nodiscard]] const JsonArray& asArray() const noexcept { return array_; }
    [[nodiscard]] JsonArray& asArray() noexcept { return array_; }
    [[nodiscard]] const JsonObject& asObject() const noexcept { return object_; }
    [[nodiscard]] JsonObject& asObject() noexcept { return object_; }

    [[nodiscard]] size_t size() const noexcept;
    [[nodiscard]] bool empty() const noexcept { return size() == 0; }
    [[nodiscard]] bool contains(std::string_view key) const;

    /// Object member access. Returns a shared static null value when missing.
    const JsonValue& operator[](std::string_view key) const;
    JsonValue& operator[](std::string_view key);

    const JsonValue& at(size_t index) const;

    void push(JsonValue value);
    void set(std::string key, JsonValue value);
    bool erase(std::string_view key);

    /// Typed getters with defaults, so callers never have to branch on type.
    [[nodiscard]] std::string getString(std::string_view key, std::string fallback = {}) const;
    [[nodiscard]] int64_t getInt(std::string_view key, int64_t fallback = 0) const;
    [[nodiscard]] double getDouble(std::string_view key, double fallback = 0.0) const;
    [[nodiscard]] bool getBool(std::string_view key, bool fallback = false) const;

    std::string dump(int indent = 2) const;

    static Result<JsonValue> parse(std::string_view text);
    static Result<JsonValue> parseFile(const std::string& path);

private:
    void dumpTo(std::string& out, int indent, int depth) const;

    Type type_ = Type::Null;
    bool bool_ = false;
    int64_t int_ = 0;
    double double_ = 0.0;
    std::string string_;
    JsonArray array_;
    JsonObject object_;
};

} // namespace zephyr::core
