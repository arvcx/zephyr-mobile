#include "Game/Items/FishingItems.hpp"

#include <algorithm>
#include <unordered_map>
#include <utility>

#include "Game/Items/ItemDatabase.hpp"
#include "Game/World/World.hpp"

namespace zephyr::game::fishing {

std::vector<OwnedItem> owned(const ItemDatabase* catalogue, const std::vector<Inventory::Entry>& bag,
                             ItemKind kind) {
    std::vector<OwnedItem> out;
    out.reserve(bag.size());
    // `Inventory::entries()` already aggregates one row per id, but `owned`
    // must still emit one row per id for any caller; a second row would list
    // the same item twice.
    std::unordered_map<std::uint16_t, size_t> indexById;
    for (const Inventory::Entry& entry : bag) {
        if (entry.count == 0 || kindOf(entry.id) != kind) {
            continue;
        }
        const auto existing = indexById.find(entry.id);
        if (existing != indexById.end()) {
            out[existing->second].count += entry.count;
            continue;
        }
        OwnedItem item;
        item.id = entry.id;
        item.count = entry.count;
        const ItemDefinition* definition = catalogue != nullptr ? catalogue->find(entry.id) : nullptr;
        if (definition != nullptr && !definition->name.empty()) {
            item.name = definition->name;
        } else {
            // The bag can name an item the catalogue does not know (a partial
            // built-in file, or a newer item than the file). The verified
            // registry name is still the right label.
            item.name = std::string(nameOf(entry.id));
        }
        indexById.emplace(entry.id, out.size());
        out.push_back(std::move(item));
    }
    std::sort(out.begin(), out.end(), [](const OwnedItem& a, const OwnedItem& b) {
        if (a.name != b.name) {
            return a.name < b.name;
        }
        return a.id < b.id;
    });
    return out;
}

bool isWaterTile(const Tile& tile, const ItemDatabase* catalogue) {
    if (tile.has(tileFlags::kIsWet)) return true;
    if (catalogue == nullptr) return false;
    const auto isWaterLayer = [catalogue](uint16_t id) {
        const auto* item = id == 0 ? nullptr : catalogue->find(id);
        return item != nullptr && item->name == "Water";
    };
    return isWaterLayer(tile.foreground) || isWaterLayer(tile.background);
}

std::optional<std::pair<int32_t, int32_t>> nearestWaterTile(
    const World& world, const ItemDatabase* catalogue, int32_t fromX, int32_t fromY) {
    const auto guard = world.readGuard();
    const int32_t width = world.width();
    const int32_t height = world.height();
    if (width <= 0 || height <= 0) return std::nullopt;
    fromX = std::clamp(fromX, 0, width - 1);
    fromY = std::clamp(fromY, 0, height - 1);
    std::optional<std::pair<int32_t, int32_t>> best;
    int64_t bestDistance = INT64_MAX;
    for (int32_t y = 0; y < height; ++y) {
        for (int32_t x = 0; x < width; ++x) {
            const auto* tile = world.tile(x, y);
            const int64_t dx = x - fromX;
            const int64_t dy = y - fromY;
            const int64_t distance = dx * dx + dy * dy;
            if (tile != nullptr && distance < bestDistance && isWaterTile(*tile, catalogue)) {
                best = {x, y};
                bestDistance = distance;
            }
        }
    }
    return best;
}

} // namespace zephyr::game::fishing
