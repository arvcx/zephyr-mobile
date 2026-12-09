#pragma once

// Product feature flags.
//
// Commercial gating must never leak into business logic: engines ask for a
// capability, the flag decides, and the implementation stays untouched.

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace zephyr::core {

/// Ordered by how much a tier unlocks, because `FeatureFlags::has` compares
/// with `>=`. Development sits at the top: it is a superset of every paid
/// tier, and the comment on FeatureFlags says it unlocks everything. It used
/// to be 0, which made it compare *below* Free and therefore fail every single
/// feature check, so a development build with a valid Pro license was told it
/// did not include bots.
///
/// Nothing persists these numbers. The license payload carries `edition` as a
/// name and `editionFromName` maps it, so the values are free to be ordered
/// for the comparison rather than for the wire.
enum class Edition : uint8_t {
    Free = 0,
    Pro = 1,
    Ultimate = 2,
    Development = 3,
};

const char* toString(Edition edition) noexcept;

enum class Feature : uint16_t {
    Core = 0,             ///< Application boots, console and settings work.
    SingleBot = 1,        ///< One bot instance.
    MultiBot = 2,         ///< Several concurrent bots.
    Automation = 3,       ///< Task engine, farming, world rotation.
    Scripting = 4,        ///< Embedded Lua runtime.
    AdvancedScripting = 5,///< HTTP, file and packet APIs from Lua.
    WorldViewer = 6,      ///< Tile rendering and inspection.
    ItemDatabase = 7,     ///< items.dat loading and filtering.
    WorldExport = 8,      ///< Save worlds to disk.
    PrioritySupport = 9,  ///< Commercial support channel.
    Count = 10,
};

const char* toString(Feature feature) noexcept;

/// Minimum edition required for a feature.
Edition requiredEdition(Feature feature) noexcept;

class FeatureFlags {
public:
    /// Development builds unlock every capability so the engine can be
    /// exercised end to end without a license.
    explicit FeatureFlags(Edition edition = Edition::Development) { setEdition(edition); }

    void setEdition(Edition edition) noexcept;
    [[nodiscard]] Edition edition() const noexcept { return edition_; }

    /// Whether this edition unlocks the feature. An override wins over the
    /// edition, otherwise the development override switch in Settings and the
    /// one tests use would have no effect: `has` is the only thing callers ask.
    [[nodiscard]] bool has(Feature feature) const noexcept {
        if (overridden(feature)) {
            return overrides_[static_cast<size_t>(feature)];
        }
        return edition_ >= requiredEdition(feature);
    }

    /// Overrides a single capability (used by the development override switch
    /// in Settings and by tests).
    void override(Feature feature, bool allowed);
    /// Whether a capability has been overridden at all, as opposed to simply
    /// being allowed or not by the edition.
    [[nodiscard]] bool overridden(Feature feature) const noexcept {
        return hasOverride_[static_cast<size_t>(feature)];
    }

    void setAllOverrides(bool allowed);
    [[nodiscard]] std::string summary() const;

private:
    Edition edition_ = Edition::Development;
    std::array<bool, static_cast<size_t>(Feature::Count)> overrides_{};
    std::array<bool, static_cast<size_t>(Feature::Count)> hasOverride_{};
};

} // namespace zephyr::core
