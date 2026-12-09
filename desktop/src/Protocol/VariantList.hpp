#pragma once

// Ordered list of variants.
//
// The protocol uses lists both as arrays and as objects. Object style entries
// carry a string as their first element, which find()/get() use as the key.

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.hpp"
#include "Protocol/Variant.hpp"

namespace zephyr::protocol {

class VariantList {
public:
    using Container = std::vector<Variant>;
    static constexpr size_t npos = static_cast<size_t>(-1);

    VariantList() = default;
    explicit VariantList(Container values) : values_(std::move(values)) {}

    VariantList(std::initializer_list<Variant> values) : values_(values) {}

    [[nodiscard]] size_t size() const noexcept { return values_.size(); }
    [[nodiscard]] bool empty() const noexcept { return values_.empty(); }
    void clear() { values_.clear(); }
    void reserve(size_t count) { values_.reserve(count); }
    void resize(size_t count) { values_.resize(count); }

    [[nodiscard]] Container::const_iterator begin() const noexcept { return values_.begin(); }
    [[nodiscard]] Container::const_iterator end() const noexcept { return values_.end(); }
    [[nodiscard]] Container::iterator begin() noexcept { return values_.begin(); }
    [[nodiscard]] Container::iterator end() noexcept { return values_.end(); }

    [[nodiscard]] const Container& values() const noexcept { return values_; }
    [[nodiscard]] Container& values() noexcept { return values_; }

    [[nodiscard]] const Variant& at(size_t index) const;
    [[nodiscard]] Variant& at(size_t index);
    [[nodiscard]] const Variant& operator[](size_t index) const { return at(index); }

    void push_back(Variant value) { values_.push_back(std::move(value)); }
    void push_back(const char* key, Variant value) { set(key, std::move(value)); }
    void push_back(std::string_view key, Variant value) { set(key, std::move(value)); }
    void insert(size_t index, Variant value) { values_.insert(values_.begin() + static_cast<ptrdiff_t>(index), std::move(value)); }
    void remove(size_t index) { values_.erase(values_.begin() + static_cast<ptrdiff_t>(index)); }
    void removeFirst() {
        if (!values_.empty()) {
            values_.erase(values_.begin());
        }
    }

    /// Position of a key entry, or npos.
    [[nodiscard]] size_t find(std::string_view key) const;
    [[nodiscard]] bool contains(std::string_view key) const { return find(key) != npos; }

    void set(std::string_view key, Variant value);
    void setOrReplace(std::string_view key, Variant value);
    void erase(std::string_view key);

    [[nodiscard]] Variant get(size_t index) const { return at(index); }
    [[nodiscard]] Variant get(std::string_view key) const;
    [[nodiscard]] Variant getOr(size_t index, Variant fallback) const;
    [[nodiscard]] Variant getOr(std::string_view key, Variant fallback) const;

    [[nodiscard]] int32_t getInt(size_t index, int32_t fallback = 0) const { return at(index).asInt(fallback); }
    [[nodiscard]] int32_t getInt(std::string_view key, int32_t fallback = 0) const {
        return getOr(key, Variant(fallback)).asInt(fallback);
    }
    [[nodiscard]] int64_t getInt64(std::string_view key, int64_t fallback = 0) const {
        return getOr(key, Variant(static_cast<int32_t>(fallback))).asInt64(fallback);
    }
    [[nodiscard]] float getFloat(std::string_view key, float fallback = 0.0f) const {
        return getOr(key, Variant(fallback)).asFloat(fallback);
    }
    [[nodiscard]] std::string getString(std::string_view key, std::string fallback = {}) const;
    [[nodiscard]] const VariantList* getList(std::string_view key) const;

    /// First element interpreted as a key.
    [[nodiscard]] std::string keyAt(size_t index) const;

    [[nodiscard]] std::string toString() const;
    [[nodiscard]] core::Status validateForWire(int depth = 0) const;
    void serialize(ByteWriter& writer) const;
    static Result<VariantList> parse(ByteReader& reader, int depth = 0);

    bool operator==(const VariantList& other) const { return values_ == other.values_; }

private:
    Container values_;
};

} // namespace zephyr::protocol
