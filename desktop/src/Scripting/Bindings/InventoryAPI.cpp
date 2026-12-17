#include "Scripting/Bindings/InventoryAPI.hpp"

#include "Bot/Bot.hpp"
#include "Game/Inventory/Inventory.hpp"
#include "Scripting/ScriptContext.hpp"
#include "Scripting/LuaArguments.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

namespace {

constexpr const char* kMetatable = "zephyr.Inventory";

bot::Bot* inventoryBot(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    return context == nullptr ? nullptr : context->bot;
}

int getInventory(lua_State* lua) {
    bot::Bot* bot = inventoryBot(lua);
    if (bot == nullptr) {
        lua_pushnil(lua);
        return 1;
    }
    lua_getglobal(lua, "__zephyr_inventory");
    if (lua_isuserdata(lua, -1)) {
        return 1;
    }
    lua_pop(lua, 1);
    pushObject(lua, kMetatable, 1);
    lua_pushvalue(lua, -1);
    lua_setglobal(lua, "__zephyr_inventory");
    return 1;
}

int getItem(lua_State* lua) {
    bot::Bot* bot = inventoryBot(lua);
    const auto itemId = checkedInteger<uint16_t>(lua, 1);
    if (bot == nullptr) {
        lua_pushnil(lua);
        return 1;
    }
    const game::ItemDefinition* definition =
        bot->items() != nullptr ? bot->items()->find(itemId) : nullptr;
    const size_t slot = bot->inventory().firstSlotOf(itemId);
    if (definition == nullptr && slot == game::kEmptySlot) {
        lua_pushnil(lua);
        return 1;
    }

    lua_newtable(lua);
    lua_pushinteger(lua, itemId);
    lua_setfield(lua, -2, "id");
    const std::string name =
        definition != nullptr ? definition->name : ("item#" + std::to_string(itemId));
    lua_pushlstring(lua, name.data(), name.size());
    lua_setfield(lua, -2, "name");
    lua_pushinteger(lua, definition != nullptr ? static_cast<lua_Integer>(definition->category) : 0);
    lua_setfield(lua, -2, "category");
    lua_pushinteger(lua, slot == game::kEmptySlot ? -1 : static_cast<lua_Integer>(slot));
    lua_setfield(lua, -2, "slot");
    lua_pushinteger(lua, static_cast<lua_Integer>(bot->inventory().countOf(itemId)));
    lua_setfield(lua, -2, "count");
    return 1;
}

int getItemCount(lua_State* lua) {
    bot::Bot* bot = inventoryBot(lua);
    const auto itemId = checkedInteger<uint16_t>(lua, 1);
    lua_pushinteger(lua, bot == nullptr ? 0 : static_cast<lua_Integer>(bot->inventory().countOf(itemId)));
    return 1;
}

int getItems(lua_State* lua) {
    bot::Bot* bot = inventoryBot(lua);
    lua_newtable(lua);
    if (bot == nullptr) {
        return 1;
    }
    int32_t index = 1;
    for (size_t slot = 0; slot < game::kTotalSlots; ++slot) {
        const uint16_t itemId = bot->inventory().itemAt(slot);
        if (itemId == game::kEmptySlot) {
            continue;
        }
        lua_newtable(lua);
        lua_pushinteger(lua, static_cast<lua_Integer>(slot));
        lua_setfield(lua, -2, "slot");
        lua_pushinteger(lua, itemId);
        lua_setfield(lua, -2, "id");
        const std::string name =
            bot->items() != nullptr ? bot->items()->nameOf(itemId) : std::string();
        lua_pushlstring(lua, name.data(), name.size());
        lua_setfield(lua, -2, "name");
        lua_rawseti(lua, -2, index++);
    }
    return 1;
}

int inventoryUsed(lua_State* lua) {
    bot::Bot* bot = inventoryBot(lua);
    lua_pushinteger(lua, bot == nullptr ? 0 : static_cast<lua_Integer>(bot->inventory().usedSlots()));
    return 1;
}

int inventoryFree(lua_State* lua) {
    bot::Bot* bot = inventoryBot(lua);
    lua_pushinteger(lua, bot == nullptr ? 0 : static_cast<lua_Integer>(bot->inventory().freeSlots()));
    return 1;
}

int selectItem(lua_State* lua) {
    bot::Bot* bot = inventoryBot(lua);
    if (bot == nullptr) {
        lua_pushboolean(lua, 0);
        return 1;
    }
    bot->inventory().setSelectedItem(checkedInteger<uint16_t>(lua, 1));
    return 0;
}

int searchItems(lua_State* lua) {
    bot::Bot* bot = inventoryBot(lua);
    lua_newtable(lua);
    if (bot == nullptr || bot->items() == nullptr) {
        return 1;
    }
    const char* query = luaL_checkstring(lua, 1);
    const auto ids = bot->items()->search(query, game::ItemCategory::Unknown, 64);
    int32_t index = 1;
    for (const uint32_t id : ids) {
        lua_pushinteger(lua, static_cast<lua_Integer>(id));
        lua_rawseti(lua, -2, index++);
    }
    return 1;
}

/// Pushes one ItemDefinition as the table SylphieJS `getInfo` returns. Fields
/// not carried by this engine's model (max_stack, drop_chance) are omitted
/// rather than invented.
void pushItemInfo(lua_State* lua, const game::ItemDefinition& item) {
    lua_newtable(lua);
    lua_pushinteger(lua, static_cast<lua_Integer>(item.id));
    lua_setfield(lua, -2, "id");
    lua_pushlstring(lua, item.name.data(), item.name.size());
    lua_setfield(lua, -2, "name");
    lua_pushlstring(lua, item.textureFile.data(), item.textureFile.size());
    lua_setfield(lua, -2, "texture");
    lua_pushinteger(lua, item.textureX);
    lua_setfield(lua, -2, "texture_x");
    lua_pushinteger(lua, item.textureY);
    lua_setfield(lua, -2, "texture_y");
    lua_pushinteger(lua, item.rarity);
    lua_setfield(lua, -2, "rarity");
    lua_pushinteger(lua, item.actionType);
    lua_setfield(lua, -2, "action_type");
    lua_pushinteger(lua, item.collisionType);
    lua_setfield(lua, -2, "collision_type");
    lua_pushinteger(lua, item.clothingType);
    lua_setfield(lua, -2, "clothing_type");
    lua_pushinteger(lua, static_cast<lua_Integer>(item.category));
    lua_setfield(lua, -2, "item_category");
    lua_pushinteger(lua, item.growTime);
    lua_setfield(lua, -2, "grow_time");
    lua_pushinteger(lua, item.blockHealth);
    lua_setfield(lua, -2, "block_health");
    lua_pushinteger(lua, item.dropChanceOrHitReset);
    lua_setfield(lua, -2, "drop_chance");
    // Seed colour, from the base colour, in the {r,g,b,a} shape SylphieJS uses.
    lua_newtable(lua);
    lua_pushinteger(lua, item.baseColor.r);
    lua_setfield(lua, -2, "r");
    lua_pushinteger(lua, item.baseColor.g);
    lua_setfield(lua, -2, "g");
    lua_pushinteger(lua, item.baseColor.b);
    lua_setfield(lua, -2, "b");
    lua_pushinteger(lua, item.baseColor.a);
    lua_setfield(lua, -2, "a");
    lua_setfield(lua, -2, "seed_color");
}

/// getInfo(idOrName) — an item record by numeric id or by name, or nil.
///
/// The catalogue is reachable two ways: through the script's bot, and (when
/// there is no bot, which is the case for a utility script or a test harness)
/// through the context's own item database. The second path exists because a
/// Lucifer-style script calls `getInfo` for the catalogue itself, not for
/// anything about the bot it happens to be attached to.
int getInfo(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    bot::Bot* bot = inventoryBot(lua);
    const game::ItemDatabase* items =
        bot != nullptr && bot->items() != nullptr
            ? bot->items()
            : (context != nullptr ? context->items : nullptr);
    if (items == nullptr) {
        lua_pushnil(lua);
        return 1;
    }
    const game::ItemDefinition* item = nullptr;
    if (lua_isnumber(lua, 1)) {
        item = items->find(checkedInteger<uint32_t>(lua, 1));
    } else if (lua_isstring(lua, 1)) {
        // A numeric string is an id, not a name: `getInfo("242")` and
        // `getInfo(242)` have to agree, or a script that reads an id out of a
        // config file gets nil.
        const char* text = lua_tostring(lua, 1);
        char* end = nullptr;
        const unsigned long numeric = std::strtoul(text, &end, 10);
        if (end != nullptr && *end == '\0' && numeric != 0) {
            item = items->find(static_cast<uint32_t>(numeric));
        } else {
            item = items->find(std::string_view(text));
        }
    }
    if (item == nullptr) {
        lua_pushnil(lua);
        return 1;
    }
    pushItemInfo(lua, *item);
    return 1;
}

/// getInfos() — every known item record.
int getInfos(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    bot::Bot* bot = inventoryBot(lua);
    const game::ItemDatabase* items =
        bot != nullptr && bot->items() != nullptr
            ? bot->items()
            : (context != nullptr ? context->items : nullptr);
    lua_newtable(lua);
    if (items == nullptr) {
        return 1;
    }
    int32_t index = 1;
    for (const game::ItemDefinition& item : items->all()) {
        pushItemInfo(lua, item);
        lua_rawseti(lua, -2, index++);
    }
    return 1;
}

const luaL_Reg kInventoryMethods[] = {
    {"used", inventoryUsed},
    {"free", inventoryFree},
    {"getItem", [](lua_State* l) { lua_remove(l, 1); return getItem(l); }},
    {"getItems", [](lua_State* l) { lua_remove(l, 1); return getItems(l); }},
    {"getItemCount", [](lua_State* l) { lua_remove(l, 1); return getItemCount(l); }},
    {"findItem", [](lua_State* l) { lua_remove(l, 1); return getItemCount(l); }},
    {"canCollect", [](lua_State* l) { lua_remove(l, 1); return getItemCount(l); }},
    {nullptr, nullptr},
};

/// Property read for `inventory.itemcount`, `slotcount`, `version` and `items`.
/// Anything not a property falls through to the method table, so `:getItem()`
/// and `.itemcount` both work on the same object.
int inventoryIndex(lua_State* lua) {
    if (lua_type(lua, 2) != LUA_TSTRING) {
        lua_pushnil(lua);
        return 1;
    }
    const std::string key = lua_tostring(lua, 2);
    lua_getmetatable(lua, 1);
    lua_getfield(lua, -1, "methods");
    if (lua_istable(lua, -1)) {
        lua_getfield(lua, -1, key.c_str());
        if (lua_isfunction(lua, -1)) {
            return 1;
        }
    }
    lua_pop(lua, 3);

    bot::Bot* bot = inventoryBot(lua);
    if (bot == nullptr) {
        lua_pushnil(lua);
        return 1;
    }
    if (key == "itemcount") {
        lua_pushinteger(lua, static_cast<lua_Integer>(bot->inventory().usedSlots()));
    } else if (key == "slotcount") {
        lua_pushinteger(lua, static_cast<lua_Integer>(game::kTotalSlots));
    } else if (key == "version") {
        lua_pushinteger(lua, 0);
    } else if (key == "items") {
        return getItems(lua);
    } else {
        lua_pushnil(lua);
    }
    return 1;
}

} // namespace

void installInventoryApi(lua_State* lua) {
    luaL_newmetatable(lua, kMetatable);
    lua_newtable(lua);
    luaL_setfuncs(lua, kInventoryMethods, 0);
    lua_setfield(lua, -2, "methods");
    lua_pushcfunction(lua, inventoryIndex);
    lua_setfield(lua, -2, "__index");
    lua_pushstring(lua, "inventory");
    lua_setfield(lua, -2, "__type");
    lua_pop(lua, 1);
    luaL_getmetatable(lua, kMetatable);
    lua_setfield(lua, LUA_REGISTRYINDEX, kMetatable);

    lua_pushcfunction(lua, getInventory);
    lua_setglobal(lua, "getInventory");
    lua_pushcfunction(lua, getItem);
    lua_setglobal(lua, "getItem");
    lua_pushcfunction(lua, getItemCount);
    lua_setglobal(lua, "getItemCount");
    lua_pushcfunction(lua, getItems);
    lua_setglobal(lua, "getItems");
    lua_pushcfunction(lua, selectItem);
    lua_setglobal(lua, "selectItem");
    lua_pushcfunction(lua, searchItems);
    lua_setglobal(lua, "searchItems");
    lua_pushcfunction(lua, getInfo);
    lua_setglobal(lua, "getInfo");
    lua_pushcfunction(lua, getInfos);
    lua_setglobal(lua, "getInfos");
}

} // namespace zephyr::scripting
