#include "Game/World/WorldScan.hpp"

#include <algorithm>
#include <cstdlib>
#include <unordered_map>
#include <utility>

#include "Game/World/World.hpp"

namespace zephyr::game {

namespace {

struct LayerCount {
    uint32_t count = 0;
};

constexpr uint32_t kBackgroundBit = 1u << 16;

} // namespace

WorldScanResult scanWorld(const World& world, const ItemDatabase* items,
                          int32_t botTileX, int32_t botTileY, uint32_t playersPresent) {
    WorldScanResult result;
    result.summary.worldName = world.name();
    result.summary.width = world.width();
    result.summary.height = world.height();
    result.summary.playersPresent = playersPresent;

    // One key per (id, layer): the same id can legitimately sit on both layers
    // (wallpaper and block ids overlap), so a per-id map would merge two
    // different placements into one row.
    std::unordered_map<uint32_t, LayerCount> counts;
    {
        // One read guard for the whole pass; tile() itself does not lock. The
        // guard is released before the drop/npc snapshots below so no lock is
        // nested under it.
        const auto guard = world.readGuard();
        const std::vector<Tile>& tiles = world.tiles_;
        result.summary.tilesScanned = static_cast<uint32_t>(tiles.size());
        counts.reserve(64);
        for (const Tile& tile : tiles) {
            if (tile.foreground != 0) {
                ++result.summary.nonEmptyForeground;
                ++counts[static_cast<uint32_t>(tile.foreground)].count;
            }
            if (tile.background != 0) {
                ++result.summary.nonEmptyBackground;
                ++counts[kBackgroundBit | tile.background].count;
            }
            if (tile.isLock()) {
                ++result.summary.locks;
            }
            if (tile.isSeed()) {
                ++result.summary.seeds;
            }
        }
    }

    // Names are resolved once per distinct id, after the world guard is gone:
    // ItemDatabase::find() locks its own mutex and returns a pointer into a
    // guarded map, so the fields are copied out immediately.
    const auto describe = [items](ScanBlock& block) {
        if (items == nullptr) {
            return;
        }
        if (const ItemDefinition* definition = items->find(block.id); definition != nullptr) {
            block.name = definition->name;
            block.actionType = definition->actionType;
            block.category = definition->category;
        }
    };

    result.foreground.reserve(counts.size());
    result.background.reserve(counts.size());
    for (const auto& [key, value] : counts) {
        ScanBlock block;
        block.id = static_cast<uint16_t>(key & 0xFFFFu);
        block.background = (key & kBackgroundBit) != 0;
        block.count = value.count;
        describe(block);
        (block.background ? result.background : result.foreground).push_back(std::move(block));
    }

    const auto byCount = [](const ScanBlock& a, const ScanBlock& b) {
        if (a.count != b.count) {
            return a.count > b.count;
        }
        return a.id < b.id;
    };
    std::sort(result.foreground.begin(), result.foreground.end(), byCount);
    std::sort(result.background.begin(), result.background.end(), byCount);
    result.summary.distinctForegroundIds = static_cast<uint32_t>(result.foreground.size());
    result.summary.distinctBackgroundIds = static_cast<uint32_t>(result.background.size());

    const std::vector<DroppedItem> drops = world.droppedItems();
    result.drops.reserve(drops.size());
    for (const DroppedItem& drop : drops) {
        ScanDrop entry;
        entry.uid = drop.uid;
        entry.id = drop.itemId;
        entry.count = drop.count;
        entry.tileX = drop.tileX();
        entry.tileY = drop.tileY();
        entry.distanceTiles =
            std::max(std::abs(entry.tileX - botTileX), std::abs(entry.tileY - botTileY));
        entry.isGem = drop.itemId == kGemItemId;
        if (items != nullptr) {
            if (const ItemDefinition* definition = items->find(drop.itemId); definition != nullptr) {
                entry.name = definition->name;
            }
        }
        ++result.summary.droppedStacks;
        result.summary.droppedAmount += drop.count;
        if (entry.isGem) {
            ++result.summary.gemStacks;
            result.summary.gemsOnFloor += drop.count;
        }
        result.drops.push_back(std::move(entry));
    }
    std::sort(result.drops.begin(), result.drops.end(),
              [](const ScanDrop& a, const ScanDrop& b) {
                  if (a.distanceTiles != b.distanceTiles) {
                      return a.distanceTiles < b.distanceTiles;
                  }
                  return a.uid < b.uid;
              });

    result.summary.npcsPresent = static_cast<uint32_t>(world.npcs().size());
    return result;
}

} // namespace zephyr::game
