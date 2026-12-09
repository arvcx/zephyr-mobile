#pragma once
#include "Bot/DropProtection.hpp"

// Shared, mutex-guarded fleet registry.
//
// The whole point of this type is that bots can see each other. Without it every
// bot is blind: two bots in the same world both walk to the same dropped item
// and both farm the same tile, and the only fix is to hand-partition the world
// in a script. With it, a bot publishes a small view of itself every tick, reads
// the others, and *claims* a target so the fleet divides the work on its own.
//
// One instance is owned by the BotManager and handed to every bot as a
// std::shared_ptr. It is the single many-writer / many-reader structure, so it
// is guarded by a std::shared_mutex and every critical section is tiny: copy a
// value in or out, never run bot logic under the lock (the same rule the World
// tile array follows).

#include <cstdint>
#include <chrono>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace zephyr::game { struct DroppedItem; }
namespace zephyr::bot {

/// A compact, copyable snapshot of one bot: what every other bot can see.
struct FleetBotView {
    uint32_t id = 0;
    std::string name;
    std::string worldName;
    int32_t x = 0;
    int32_t y = 0;
    bool online = false;
    bool inWorld = false;
    uint64_t updatedAtMs = 0;
};

/// What one bot knows about a world it visited, shared as a hint (not the
/// authoritative per-bot world model).
struct FleetWorldShare {
    std::string name;
    int32_t width = 0;
    int32_t height = 0;
    uint64_t lastSeenMs = 0;
    uint32_t lastSeenBy = 0;
};

struct GeigerTotals {
    uint64_t finds = 0;
    std::unordered_map<uint16_t, uint64_t> items;
};

/// Live automation toggles, fleet-wide or scoped to a set of bot ids. A module
/// reads this each tick, so it can be switched on or off without rebuilding
/// anything.
class AutomationConfig {
public:
    void setEnabled(std::string module, bool on);
    [[nodiscard]] bool isEnabled(const std::string& module) const;
    /// Whether `module` should run for `botId`. No scope recorded means
    /// fleet-wide; a recorded (even empty) scope means only those bots.
    [[nodiscard]] bool isEnabledFor(const std::string& module, uint32_t botId) const;

    void setScope(std::string module, std::vector<uint32_t> botIds);
    void clearScope(const std::string& module);

    void setParam(std::string module, std::string key, std::string value);
    [[nodiscard]] std::string param(const std::string& module, const std::string& key,
                                    std::string fallback = {}) const;

private:
    std::unordered_map<std::string, bool> enabled_;
    std::unordered_map<std::string, std::vector<uint32_t>> scope_;
    /// module -> key -> value
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> params_;
};

/// The shared fleet registry. Thread-safe; all methods take the internal lock.
class FleetState {
public:
    // -- per-bot views --------------------------------------------------------
    void upsert(const FleetBotView& view);
    void erase(uint32_t id); ///< also releases every claim owned by `id`
    [[nodiscard]] std::optional<FleetBotView> get(uint32_t id) const;
    [[nodiscard]] std::vector<FleetBotView> snapshot() const;
    [[nodiscard]] std::vector<FleetBotView> inWorld(std::string_view world) const;
    [[nodiscard]] size_t size() const;

    // -- claims: "tile:WORLD:x,y" / "obj:WORLD:uid" -> owning bot id ----------
    /// True when the caller now owns the claim (freshly acquired or already
    /// owner). False when another bot holds it.
    bool claim(const std::string& key, uint32_t botId);
    /// No-op unless `botId` is the owner.
    void release(const std::string& key, uint32_t botId);
    void releaseAll(uint32_t botId);
    [[nodiscard]] std::optional<uint32_t> owner(const std::string& key) const;
    void expectProtectedDrop(std::string world, uint16_t item, int32_t x, int32_t y,
                             std::span<const game::DroppedItem> before);
    [[nodiscard]] bool isProtectedDrop(const std::string& world, const game::DroppedItem& drop);
    void forgetProtectedDrop(const std::string& world, uint32_t uid);

    // -- shared world knowledge ----------------------------------------------
    void upsertWorld(const FleetWorldShare& world);
    [[nodiscard]] std::optional<FleetWorldShare> getWorld(const std::string& name) const;

    // -- automation config ----------------------------------------------------
    [[nodiscard]] AutomationConfig config() const;
    void setConfig(AutomationConfig config);
    void recordGeigerFind(std::span<const std::pair<uint16_t, uint32_t>> items);
    [[nodiscard]] GeigerTotals geigerTotals() const;

private:
    mutable std::shared_mutex mutex_;
    std::unordered_map<uint32_t, FleetBotView> members_;
    std::unordered_map<std::string, uint32_t> claims_;
    DropProtection protectedDrops_;
    std::unordered_map<std::string, FleetWorldShare> worlds_;
    AutomationConfig config_;
    GeigerTotals geigerTotals_;
};

using FleetHandle = std::shared_ptr<FleetState>;

/// Builds a claim key for a tile, so every caller spells it the same way.
[[nodiscard]] std::string tileClaimKey(std::string_view world, int32_t x, int32_t y);
/// Builds a claim key for a dropped object, keyed by its uid.
[[nodiscard]] std::string objectClaimKey(std::string_view world, uint32_t uid);

} // namespace zephyr::bot
