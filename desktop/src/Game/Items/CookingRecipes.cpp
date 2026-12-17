#include "Game/Items/CookingRecipes.hpp"

#include <algorithm>
#include <limits>
#include <map>

#include "Game/Inventory/Inventory.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "Game/World/World.hpp"

namespace zephyr::game::cooking {
namespace {
constexpr std::string_view kGuide = "https://growtopiawiki.com/w/Guide:Cooking";
constexpr std::string_view kRecipes = "https://growtopiawiki.com/w/Cooking_(update)/Cooking_Recipes";

const Recipe kCatalogue[] = {
    {"Apple Strudel", 83000, kRecipes, {"Apple Strudel"}, {
        {"Apple", 1, 0, Timing::Timed},
        {"Honey", 1, 0, Timing::Anytime},
        {"Dough", 1, 23300, Timing::Timed},
        {"Egg", 1, 23300, Timing::Timed},
        {"Salt", 1, 0, Timing::Seasoning},
        {"Sugar", 2, 0, Timing::Seasoning}
    }},
    {"Arroz Con Pollo", 100000, kRecipes, {"Arroz Con Pollo"}, {
        {"Rice", 1, 0, Timing::Timed},
        {"Onion", 1, 33700, Timing::Timed},
        {"Chicken Meat", 1, 33700, Timing::Timed},
        {"Tomato", 1, 70000, Timing::Timed},
        {"Salt", 1, 0, Timing::Seasoning},
        {"Pepper", 2, 0, Timing::Seasoning}
    }},
    {"BBQ Bacon Burger", 66000, kRecipes, {"BBQ Bacon Burger"}, {
        {"Ground Beef", 1, 0, Timing::Timed},
        {"Dough", 1, 6300, Timing::Timed},
        {"Bacon", 1, 16300, Timing::Timed},
        {"Tomato", 1, 36300, Timing::Timed},
        {"Lettuce", 1, 65000, Timing::Timed},
        {"Salt", 1, 0, Timing::Seasoning},
        {"Pepper", 1, 0, Timing::Seasoning},
        {"Sugar", 1, 0, Timing::Seasoning}
    }},
    {"Berry Crepes", 60000, kRecipes, {"Berry Crepes"}, {
        {"Flour", 1, 0, Timing::Timed},
        {"Egg", 1, 0, Timing::Timed},
        {"Milk", 1, 26700, Timing::Timed},
        {"Blueberry", 1, 40000, Timing::Timed},
        {"Sugar", 2, 0, Timing::Seasoning}
    }},
    {"Chips And Guacamole", 66000, kRecipes, {"Chips And Guacamole"}, {
        {"Habanero Pepper", 1, 0, Timing::Intermediate}, {"Tomato", 1, 0, Timing::Intermediate},
        {"Water Bucket", 1, 0, Timing::Timed},
        {"Corn Meal", 1, 0, Timing::Timed},
        {"Lemon", 1, 65000, Timing::Timed},
        {"Avocado", 1, 65000, Timing::Timed},
        {"Salt", 2, 0, Timing::Seasoning}
    }},
    {"Chocolate Bunny", 60000, kRecipes, {"Chocolate Bunny"}, {
        {"Egg", 1, 0, Timing::Timed},
        {"Baking Chocolate", 1, 10000, Timing::Timed},
        {"Chocolate Sprinkles Block", 1, 44000, Timing::Timed},
        {"Marshmallow", 1, 50000, Timing::Timed},
        {"Sugar", 2, 0, Timing::Seasoning}
    }},
    {"Coconut Tart", 100000, kRecipes, {"Coconut Tart"}, {
        {"Flour", 1, 0, Timing::Timed},
        {"Rice", 1, 0, Timing::Timed},
        {"Coconut Milk", 1, 27000, Timing::Timed},
        {"Baking Chocolate", 1, 50000, Timing::Timed},
        {"Cherry", 1, 90000, Timing::Timed}
    }},
    {"Composer's Cookie", 75000, kRecipes, {"Composer's Cookie"}, {
        {"Flour", 1, 0, Timing::Timed},
        {"Honey", 1, 0, Timing::Anytime},
        {"Beat-root Puree", 1, 0, Timing::Anytime},
        {"Chocolate Sprinkles Block", 1, 58000, Timing::Timed},
        {"Cherry", 1, 65000, Timing::Timed},
        {"Sugar", 2, 0, Timing::Seasoning}
    }},
    {"Deep-Fried Tropical Ice Cream", 83000, kRecipes, {"Deep-Fried Tropical Ice Cream"}, {
        {"Pineapple Slice", 1, 0, Timing::Timed},
        {"Orange Juice", 1, 43000, Timing::Timed},
        {"Milk", 1, 50000, Timing::Timed},
        {"Blueberry", 1, 63000, Timing::Timed},
        {"Crushed Ice", 1, 82000, Timing::Timed},
        {"Sugar", 2, 0, Timing::Seasoning}
    }},
    {"Eggnog", 73000, kRecipes, {"Eggnog"}, {
        {"Coconut Milk", 1, 0, Timing::Timed},
        {"Egg", 1, 13000, Timing::Timed},
        {"Milk", 1, 40000, Timing::Timed},
        {"Ground Nutmeg", 1, 72000, Timing::Timed},
        {"Crushed Ice", 1, 72000, Timing::Timed},
        {"Sugar", 2, 0, Timing::Seasoning}
    }},
    {"Eggs Benedict", 60000, kRecipes, {"Eggs Benedict"}, {
        {"Dough", 1, 0, Timing::Timed},
        {"Egg", 1, 0, Timing::Timed},
        {"Bacon", 1, 10000, Timing::Timed},
        {"Milk", 1, 26000, Timing::Timed},
        {"Salt", 1, 0, Timing::Seasoning}
    }},
    {"Flashback Flan", 60000, kRecipes, {"Flashback Flan"}, {
        {"Egg", 1, 0, Timing::Timed},
        {"Chrono-Luminescent Liquid", 1, 10000, Timing::Timed},
        {"Milk", 1, 26000, Timing::Timed},
        {"Tomato", 1, 29000, Timing::Timed},
        {"Salt", 1, 0, Timing::Seasoning},
        {"Pepper", 1, 0, Timing::Seasoning}
    }},
    {"Gemonade", 40000, kRecipes, {"Gemonade"}, {
        {"Water Bucket", 1, 0, Timing::Timed},
        {"Orange Juice", 1, 0, Timing::Timed},
        {"Lemon", 1, 38000, Timing::Timed},
        {"Sprig of Mint", 1, 38000, Timing::Timed},
        {"Sugar", 3, 0, Timing::Seasoning}
    }},
    {"Gingerbread Cookie", 80000, kRecipes, {"Gingerbread Cookie", "Gingerbread Man"}, {
        {"Gingerbread Dough", 1, 0, Timing::Timed},
        {"Honey", 1, 0, Timing::Anytime},
        {"Egg", 1, 20000, Timing::Timed},
        {"Baking Chocolate", 1, 30000, Timing::Timed},
        {"Chocolate Sprinkles Block", 1, 63000, Timing::Timed},
        {"Sugar", 2, 0, Timing::Seasoning}
    }},
    {"Glutton's Gazpacho", 90000, kRecipes, {"Glutton's Gazpacho"}, {
        {"Primordial Soup", 1, 0, Timing::Timed},
        {"Onion", 1, 23000, Timing::Timed},
        {"Tomato", 1, 60000, Timing::Timed},
        {"Lemon", 1, 89000, Timing::Timed},
        {"Pepper", 1, 0, Timing::Seasoning},
        {"Sugar", 1, 0, Timing::Seasoning}
    }},
    {"Growlectables", 103000, kRecipes, {"Growlectables"}, {
        {"Flour", 1, 0, Timing::Timed},
        {"Caramel", 1, 0, Timing::Timed},
        {"Pineapple Slice", 1, 20000, Timing::Timed},
        {"Blueberry", 1, 83000, Timing::Timed},
        {"Cherry", 1, 93000, Timing::Timed},
        {"Sugar", 3, 0, Timing::Seasoning}
    }},
    {"Heart Cookies", 115000, kGuide, {"Heart Cookies"}, {
        {"Cosmic 5-Spice Star", 1, 0, Timing::Timed},
        {"Dough", 1, 56000, Timing::Timed},
        {"Chocolate Sprinkles Block", 1, 98000, Timing::Timed},
        {"Honey", 1, 0, Timing::Anytime}
    }},
    {"Homemade Fish Taco", 60000, kRecipes, {"Homemade Fish Taco"}, {
        {"Habanero Pepper", 1, 0, Timing::Intermediate}, {"Tomato", 1, 0, Timing::Intermediate},
        {"Dough", 1, 0, Timing::Timed},
        {"Fish Chunk", 1, 26500, Timing::Timed},
        {"Swiss Cheese Block", 1, 49000, Timing::Timed},
        {"Lettuce", 1, 57000, Timing::Timed},
        {"Salt", 1, 0, Timing::Seasoning},
        {"Pepper", 1, 0, Timing::Seasoning}
    }},
    {"Hot Chocolate", 50000, kRecipes, {"Hot Chocolate"}, {
        {"Water Bucket", 1, 0, Timing::Timed},
        {"Baking Chocolate", 1, 0, Timing::Timed},
        {"Honey", 1, 0, Timing::Anytime},
        {"Milk", 1, 16000, Timing::Timed},
        {"Marshmallow", 1, 40000, Timing::Timed},
        {"Sugar", 3, 0, Timing::Seasoning}
    }},
    {"Magnifico Carne Guacamole", 66000, kRecipes, {"Magnifico Carne Guacamole - Bueno", "Magnifico Carne Guacamole - Sabroso", "Magnifico Carne Guacamole - Perfecto"}, {
        {"Ground Beef", 1, 0, Timing::Timed},
        {"Bacon", 1, 16000, Timing::Timed},
        {"Tomato", 1, 36000, Timing::Timed},
        {"Chips And Guacamole", 1, 53000, Timing::Timed},
        {"Lemon", 1, 65000, Timing::Timed},
        {"Salt", 1, 0, Timing::Seasoning},
        {"Pepper", 1, 0, Timing::Seasoning}
    }},
    {"Nutri-goop", 66300, kGuide, {"Nutri-goop"}, {
        {"Corn Meal", 1, 0, Timing::Timed},
        {"Egg", 1, 6300, Timing::Timed},
        {"Sweet Potato Mash", 1, 6300, Timing::Timed},
        {"Gruel", 1, 13000, Timing::Timed},
        {"Milk", 1, 33000, Timing::Timed},
        {"Sugar", 2, 0, Timing::Seasoning}
    }},
    {"Pineapple Pizza Slice", 81500, kGuide, {"Pineapple Pizza Slice"}, {
        {"Pineapple Slice", 1, 0, Timing::Timed},
        {"Dough", 1, 22000, Timing::Timed},
        {"Bacon", 1, 32000, Timing::Timed},
        {"Tomato", 1, 51000, Timing::Timed},
        {"Swiss Cheese Block", 1, 71000, Timing::Timed}
    }},
    {"Pineapple Turnover", 83000, kRecipes, {"Pineapple Turnover"}, {
        {"Pineapple Slice", 1, 0, Timing::Timed},
        {"Dough", 1, 23000, Timing::Timed},
        {"Pineapple Daiquiri", 1, 43000, Timing::Timed},
        {"Cherry", 1, 73000, Timing::Timed},
        {"Sugar", 2, 0, Timing::Seasoning}
    }},
    {"Pumpkin Pie", 81000, kRecipes, {"Pumpkin Pie"}, {
        {"Gingerbread Dough", 1, 0, Timing::Timed},
        {"Egg", 1, 20000, Timing::Timed},
        {"Milk", 1, 46000, Timing::Timed},
        {"Pumpkin Block", 1, 54000, Timing::Timed},
        {"Ground Nutmeg", 1, 80000, Timing::Timed},
        {"Salt", 1, 0, Timing::Seasoning},
        {"Sugar", 1, 0, Timing::Seasoning}
    }},
    {"Skill Spice", 116000, kRecipes, {"Skill Spice"}, {
        {"Cosmic 5-Spice Star", 1, 0, Timing::Timed},
        {"Rice", 1, 16000, Timing::Timed},
        {"Onion", 1, 50000, Timing::Timed},
        {"Milk", 1, 83000, Timing::Timed},
        {"Tomato", 1, 86000, Timing::Timed},
        {"Salt", 1, 0, Timing::Seasoning},
        {"Sugar", 1, 0, Timing::Seasoning},
        {"Pepper", 1, 0, Timing::Seasoning}
    }},
    {"Sweet Potato Tots", 66300, kGuide, {"Sweet Potato Tots"}, {
        {"Flour", 1, 0, Timing::Timed},
        {"Onion", 1, 0, Timing::Timed},
        {"Egg", 1, 6300, Timing::Timed},
        {"Sweet Potato Mash", 1, 6300, Timing::Timed},
        {"Bacon", 1, 16300, Timing::Timed},
        {"Salt", 1, 0, Timing::Seasoning},
        {"Pepper", 2, 0, Timing::Seasoning}
    }},
};
} // namespace

bool isSupportedOven(const Tile& tile, const ItemDatabase& items) {
    // A freshly placed oven may arrive as a foreground change before its full tile extra.
    if ((tile.extraKind != tileExtra::kNone && tile.extraKind != tileExtra::kCookingOven) ||
        tile.foreground == 0) return false;
    const auto* item = items.find(tile.foreground);
    if (item == nullptr) return false;
    return item->name == "Home Oven" || item->name == "Commercial Oven" ||
           item->name == "Taco Truck Oven" || item->name == "Replicator" ||
           item->name == "Master Chef's Oven";
}

std::span<const Recipe> catalogue() { return kCatalogue; }

uint32_t millisecondsAtHeat(uint32_t lowMs, Heat heat) {
    const unsigned divisor = std::clamp(static_cast<unsigned>(heat), 1u, 3u);
    return lowMs / divisor + (lowMs % divisor >= (divisor + 1) / 2 ? 1u : 0u);
}

Stock inspectStock(const Recipe& recipe, const ItemDatabase& items, const Inventory& inventory,
                   bool seasoning) {
    Stock result;
    std::map<uint16_t, uint32_t> required;
    for (const auto& ingredient : recipe.ingredients) {
        if (ingredient.timing == Timing::Seasoning && !seasoning) continue;
        const auto* definition = items.find(ingredient.item);
        const uint16_t id = definition && definition->id > 0 && definition->id <= UINT16_MAX
            ? static_cast<uint16_t>(definition->id) : 0;
        auto& line = result.ingredients.emplace_back(IngredientStock{
            &ingredient, id, id != 0 ? inventory.countOf(id) : 0});
        if (line.id != 0) required[line.id] += ingredient.quantity;
        else result.allItemsResolved = false;
    }
    for (const auto name : recipe.outputs) {
        const auto* item = items.find(name);
        if (item && item->id > 0 && item->id <= UINT16_MAX) {
            result.outputIds.push_back(static_cast<uint16_t>(item->id));
        } else {
            result.allItemsResolved = false;
        }
    }
    for (auto& line : result.ingredients) {
        line.totalRequired = line.id != 0 ? required.at(line.id) : line.ingredient->quantity;
    }
    if (!result.allItemsResolved || required.empty()) return result;
    result.maxCycles = std::numeric_limits<uint32_t>::max();
    for (const auto& [id, quantity] : required) {
        result.maxCycles = std::min(result.maxCycles, inventory.countOf(id) / quantity);
    }
    return result;
}
} // namespace zephyr::game::cooking
