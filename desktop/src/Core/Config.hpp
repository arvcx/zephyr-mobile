#pragma once

// Layered application configuration.
//
// Values resolve in this order (last wins):
//   1. built in defaults
//   2. config file (JSON)
//   3. command line overrides
//   4. runtime changes from the Settings panel
//
// Secrets are never stored here: credentials live in SecureStorage.

#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Core/Error.hpp"
#include "Core/Json.hpp"

namespace zephyr::core {

/// Enumerates the configuration categories surfaced in Settings.
enum class ConfigCategory : uint8_t {
    General = 0,
    Appearance,
    Network,
    Proxy,
    Bots,
    Scripts,
    Logging,
    Storage,
    Advanced,
    License,
    Updates,
    Assets,
    Count,
};

const char* toString(ConfigCategory category) noexcept;

/// Per key change notification. Listeners must not call back into Config from
/// the same thread that triggered the change.
class Config {
public:
    using Listener = std::function<void(std::string_view key, const JsonValue& value)>;

    Config();

    /// Loads defaults, then merges the file if it exists.
    Status load(const std::string& path);
    Status loadFromString(std::string_view json);
    Status save(const std::string& path) const;
    [[nodiscard]] std::string serialize() const;
    void resetToDefaults();

    /// Applies `--key value` style overrides coming from the command line.
    Status applyOverrides(const std::vector<std::pair<std::string, std::string>>& overrides);

    // Typed accessors --------------------------------------------------------
    [[nodiscard]] bool getBool(std::string_view key, bool fallback = false) const;
    [[nodiscard]] int64_t getInt(std::string_view key, int64_t fallback = 0) const;
    [[nodiscard]] double getDouble(std::string_view key, double fallback = 0.0) const;
    [[nodiscard]] std::string getString(std::string_view key, std::string fallback = {}) const;
    [[nodiscard]] JsonValue getValue(std::string_view key) const;

    void set(std::string_view key, const JsonValue& value);
    void setBool(std::string_view key, bool value);
    void setInt(std::string_view key, int64_t value);
    void setDouble(std::string_view key, double value);
    void setString(std::string_view key, std::string value);
    void remove(std::string_view key);

    /// Snapshot of a whole category, used by the Settings panel.
    [[nodiscard]] JsonValue section(ConfigCategory category) const;
    void setSection(ConfigCategory category, const JsonValue& value);
    [[nodiscard]] static const char* sectionName(ConfigCategory category) noexcept;

    /// Every key that currently has a value.
    [[nodiscard]] std::vector<std::string> keys() const;

    void setListener(Listener listener);

    [[nodiscard]] bool dirty() const;
    void markClean();

private:
    void applyDefaultsLocked();
    void notify(std::string_view key, const JsonValue& value);
    void setLocked(std::string_view key, const JsonValue& value);
    [[nodiscard]] const JsonValue& getValueLocked(std::string_view key) const;

    mutable std::mutex mutex_;
    JsonValue root_;
    /// The compiled-in schema, captured at construction. `serialize()` writes
    /// the settings and nothing else: the presence identity, the version, the
    /// internal limits and everything else that is not a setting stay hardcoded
    /// in the binary, and the licence server is kept in the secret store.
    JsonValue defaults_;
    std::vector<std::pair<std::string, std::string>> overrides_;
    Listener listener_;
    mutable bool dirty_ = false;
};

/// The curated configuration written beside the executable on a machine that
/// has never run Zephyr before. It lists only the knobs a user has reason to
/// touch; every other value (Discord presence, the version, protocol constants,
/// internal limits) is a compiled-in default and is deliberately absent.
[[nodiscard]] std::string freshInstallConfigText();

} // namespace zephyr::core
