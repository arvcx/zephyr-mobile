#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace zephyr::game {
class Inventory;
class ItemDatabase;
struct Tile;

namespace cooking {

enum class Heat : uint8_t { Low = 1, Medium, High };
enum class Timing : uint8_t { Timed, Anytime, Seasoning, Intermediate };

struct Ingredient {
    std::string_view item;
    uint32_t quantity;
    uint32_t lowMs;
    Timing timing;
};

struct Recipe {
    std::string_view name;
    uint32_t finishLowMs;
    std::string_view source;
    std::vector<std::string_view> outputs;
    std::vector<Ingredient> ingredients;
};

struct IngredientStock {
    const Ingredient* ingredient;
    uint16_t id;
    uint32_t available;
    uint32_t totalRequired = 0;
};

struct Stock {
    std::vector<IngredientStock> ingredients;
    std::vector<uint16_t> outputIds;
    bool allItemsResolved = true;
    uint32_t maxCycles = 0;
};

[[nodiscard]] bool isSupportedOven(const Tile& tile, const ItemDatabase& items);
[[nodiscard]] std::span<const Recipe> catalogue();
[[nodiscard]] uint32_t millisecondsAtHeat(uint32_t lowMs, Heat heat);
[[nodiscard]] Stock inspectStock(const Recipe& recipe, const ItemDatabase& items,
                                 const Inventory& inventory, bool seasoning);

} // namespace cooking
} // namespace zephyr::game
