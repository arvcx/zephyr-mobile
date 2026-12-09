#pragma once

// The fishing rod and bait catalogue.
//
// A fishing item is identified by its exact item id, never by a category: every
// rod is wearable in the hand slot and almost every bait is an ordinary
// consumable, so those two fields cannot tell a rod from a pickaxe or a bait
// from any other consumable. Filtering the bag by `actionType`/`clothingType`
// is what used to put Pickaxe and Fist in the rod dropdown.
//
// The ids below were read out of the retail `items.dat` (version 27, 16 580
// items) by decoding each record's name with the game's own XOR key. Item ids
// are assigned by the server and do not move between client versions, and
// `ItemDatabase::loadBuiltIn` carries the same ids so a profile without the
// retail file can still name a rod. Seeds are deliberately absent: a seed is
// planted, never worn or thrown.
//
// One registry, two callers: the Auto Fishing pickers and `AutoFishTask`. The
// task uses it to refuse a bait that is not bait, which keeps a stale
// `bots.json` from throwing a Pickaxe at the water.

#include <cstdint>
#include <optional>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

#include "Game/Inventory/Inventory.hpp"

namespace zephyr::game {

class ItemDatabase;
class World;
struct Tile;

namespace fishing {

enum class ItemKind : std::uint8_t {
    None = 0,
    Rod,
    Bait,
};

struct Item {
    std::uint16_t id = 0;
    std::string_view name;
    ItemKind kind = ItemKind::None;
};

/// Verified against items.dat v27 (retail, 2026-11-27).
inline constexpr Item kItems[] = {
    // Rods.
    {2912, "Fishing Rod", ItemKind::Rod},
    {3008, "E-Z Rod", ItemKind::Rod},
    {3010, "Licorice Rod", ItemKind::Rod},
    {3040, "Goldenrod", ItemKind::Rod},
    {3100, "Cursed Fishing Rod", ItemKind::Rod},
    {5740, "Magical Rainbow Fishing Rod", ItemKind::Rod},
    {6254, "Reliable Anomarod", ItemKind::Rod},
    {6256, "Pristine Anomarod", ItemKind::Rod},
    {6258, "Exquisite Anomarod", ItemKind::Rod},
    {6932, "Elegant Anomarod", ItemKind::Rod},
    {10262, "Thanksgiving Dinner Fishing Rod", ItemKind::Rod},
    // Baits.
    {2914, "Wiggly Worm", ItemKind::Bait},
    {3012, "Shiny Flashy Thing", ItemKind::Bait},
    {3014, "Salmon Eggs", ItemKind::Bait},
    {3016, "Fishing Fly", ItemKind::Bait},
    {3018, "Shrimp Lure", ItemKind::Bait},
    {3020, "Whizmo Gizmo", ItemKind::Bait},
    {3098, "Otherworldly Bait", ItemKind::Bait},
    {3218, "Candy Cane Bait", ItemKind::Bait},
    {3432, "Catch-of-the-Day Bait", ItemKind::Bait},
    {4246, "Minor Otherworldly Bait", ItemKind::Bait},
    {4248, "Lesser Otherworldly Bait", ItemKind::Bait},
    {5526, "Uranium Glowing Lure", ItemKind::Bait},
    {5528, "Mega-Pellet Bait", ItemKind::Bait},
};

[[nodiscard]] constexpr ItemKind kindOf(std::uint32_t itemId) noexcept {
    for (const Item& item : kItems) {
        if (item.id == itemId) {
            return item.kind;
        }
    }
    return ItemKind::None;
}

[[nodiscard]] constexpr bool isRod(std::uint32_t itemId) noexcept {
    return kindOf(itemId) == ItemKind::Rod;
}

[[nodiscard]] constexpr bool isBait(std::uint32_t itemId) noexcept {
    return kindOf(itemId) == ItemKind::Bait;
}

[[nodiscard]] constexpr std::string_view nameOf(std::uint32_t itemId) noexcept {
    for (const Item& item : kItems) {
        if (item.id == itemId) {
            return item.name;
        }
    }
    return {};
}

/// One owned fishing item, filtered and named.
struct OwnedItem {
    std::uint16_t id = 0;
    std::uint32_t count = 0;
    std::string name;
};

/// Filters `bag` (the shape `Inventory::entries()` returns: one row per
/// distinct id with the total across every slot) down to owned `kind` items.
///
/// Rows that are not on the verified list, or whose total is zero, are
/// dropped; the rest are sorted by display name so the dropdown does not
/// reorder itself when an unrelated slot changes. `catalogue` only supplies
/// the display name; the registry decides membership, so a missing or
/// built-in catalogue still shows real items.
[[nodiscard]] std::vector<OwnedItem> owned(const ItemDatabase* catalogue,
                                           const std::vector<Inventory::Entry>& bag,
                                           ItemKind kind);

/// Water can be a tile flag even when both tile layers are empty.
[[nodiscard]] bool isWaterTile(const Tile& tile, const ItemDatabase* catalogue);
[[nodiscard]] std::optional<std::pair<int32_t, int32_t>> nearestWaterTile(
    const World& world, const ItemDatabase* catalogue, int32_t fromX, int32_t fromY);

} // namespace fishing
} // namespace zephyr::game
