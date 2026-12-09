#pragma once

// World scanning: what is in the world the bot has already loaded.
//
// A pure aggregation over the model the bot already holds (SendMapData plus the
// tile-change echoes and ItemChangeObject), so it sends nothing and adds no
// traffic. Kept out of the UI so a test can pin the counts against a world
// built by tests/WorldBuilder.

#include <cstdint>
#include <string>
#include <vector>

#include "Game/Items/ItemDatabase.hpp"

namespace zephyr::game {

class World;

/// Gem item id: currency drops that take no bag slot (the same id
/// AutoCollectTask treats specially).
inline constexpr uint16_t kGemItemId = 112;

struct ScanBlock {
    uint16_t id = 0;
    std::string name;
    uint8_t actionType = 0;
    ItemCategory category = ItemCategory::Unknown;
    /// Which layer this row counts. The same id can legitimately sit on both
    /// layers, so it produces one row per layer rather than a merged total.
    bool background = false;
    uint32_t count = 0;
};

struct ScanDrop {
    uint32_t uid = 0;
    uint16_t id = 0;
    std::string name;
    uint8_t count = 0;
    int32_t tileX = 0;
    int32_t tileY = 0;
    /// Chebyshev distance from the bot's tile: the metric the collector and the
    /// range ring use, so "2" here means the same thing it means there.
    int32_t distanceTiles = 0;
    bool isGem = false;
};

struct WorldScanSummary {
    std::string worldName;
    int32_t width = 0;
    int32_t height = 0;
    uint32_t tilesScanned = 0;
    uint32_t nonEmptyForeground = 0;
    uint32_t nonEmptyBackground = 0;
    uint32_t distinctForegroundIds = 0;
    uint32_t distinctBackgroundIds = 0;
    uint32_t locks = 0;
    uint32_t seeds = 0;
    uint32_t droppedStacks = 0;
    uint32_t gemStacks = 0;
    uint32_t playersPresent = 0;
    uint32_t npcsPresent = 0;
    uint64_t droppedAmount = 0;
    uint64_t gemsOnFloor = 0;
};

struct WorldScanResult {
    WorldScanSummary summary;
    /// Per distinct (id, layer): count descending, then id ascending.
    std::vector<ScanBlock> foreground;
    std::vector<ScanBlock> background;
    /// Every dropped stack, nearest first (then uid ascending).
    std::vector<ScanDrop> drops;
};

/// One pass over the loaded world. `playersPresent` comes from the caller
/// because players are not part of World; everything else is read from `world`.
/// `items` may be null — the counts still work and the names come back empty.
WorldScanResult scanWorld(const World& world, const ItemDatabase* items,
                          int32_t botTileX, int32_t botTileY, uint32_t playersPresent);

} // namespace zephyr::game
