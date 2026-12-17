#include "Scripting/Bindings/PlayerAPI.hpp"

#include "Bot/Bot.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "Scripting/ScriptContext.hpp"
#include "Scripting/LuaArguments.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

namespace {

constexpr const char* kMetatable = "zephyr.Player";

bot::Bot* playerBot(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    return context == nullptr ? nullptr : context->bot;
}

const game::ItemDatabase* itemDatabase(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    if (context == nullptr || context->bot == nullptr) {
        return nullptr;
    }
    return context->bot->items();
}

void pushPlayer(lua_State* lua, const game::Player& player) {
    lua_newtable(lua);
    lua_pushinteger(lua, player.netId);
    lua_setfield(lua, -2, "id");
    // SylphieJS spells the same field `netid`; expose both so a copied script
    // reads either.
    lua_pushinteger(lua, player.netId);
    lua_setfield(lua, -2, "netid");
    lua_pushlstring(lua, player.name.data(), player.name.size());
    lua_setfield(lua, -2, "name");
    // Alt name and country: present on the wire for some players; the player
    // model may not carry them, so a stable empty string is emitted rather than
    // a missing key.
    lua_pushstring(lua, "");
    lua_setfield(lua, -2, "altName");
    lua_pushlstring(lua, player.country.data(), player.country.size());
    lua_setfield(lua, -2, "country");
    lua_pushinteger(lua, player.userId);
    lua_setfield(lua, -2, "userid");
    lua_pushinteger(lua, player.x);
    lua_setfield(lua, -2, "x");
    lua_pushinteger(lua, player.y);
    lua_setfield(lua, -2, "y");
    // posx/posy are the floored tile coords; the model stores tiles already, so
    // they equal x/y. Exposed because a copied script reads them.
    lua_pushinteger(lua, player.x);
    lua_setfield(lua, -2, "posx");
    lua_pushinteger(lua, player.y);
    lua_setfield(lua, -2, "posy");
    lua_pushinteger(lua, player.direction);
    lua_setfield(lua, -2, "direction");
    lua_pushstring(lua, toString(player.state));
    lua_setfield(lua, -2, "state");
    lua_pushboolean(lua, player.isLocal ? 1 : 0);
    lua_setfield(lua, -2, "local");
    lua_pushboolean(lua, player.isLocal ? 1 : 0);
    lua_setfield(lua, -2, "isLocalPlayer");
}

int getLocal(lua_State* lua) {
    bot::Bot* bot = playerBot(lua);
    const auto player = bot != nullptr ? bot->players().playerSnapshot(bot->localPlayerNetId()) : std::nullopt;
    if (!player) {
        lua_pushnil(lua);
        return 1;
    }
    pushPlayer(lua, *player);
    return 1;
}

int getPlayer(lua_State* lua) {
    bot::Bot* bot = playerBot(lua);
    if (bot == nullptr) {
        lua_pushnil(lua);
        return 1;
    }
    // Lucifer takes either a net id or a name here; the engine exposes both
    // lookups, so a numeric key uses the id and a string uses the name.
    std::optional<game::Player> player;
    if (lua_isnumber(lua, 1)) {
        player = bot->players().playerSnapshot(checkedInteger<int32_t>(lua, 1));
    } else if (lua_isstring(lua, 1)) {
        player = bot->players().playerSnapshot(lua_tostring(lua, 1));
    }
    if (!player) {
        lua_pushnil(lua);
        return 1;
    }
    pushPlayer(lua, *player);
    return 1;
}

int getPlayers(lua_State* lua) {
    bot::Bot* bot = playerBot(lua);
    lua_newtable(lua);
    if (bot == nullptr) {
        return 1;
    }
    int32_t index = 1;
    for (const game::Player& player : bot->players().playerSnapshots()) {
        pushPlayer(lua, player);
        lua_rawseti(lua, -2, index++);
    }
    return 1;
}

int getPlayerCount(lua_State* lua) {
    bot::Bot* bot = playerBot(lua);
    lua_pushinteger(lua, bot == nullptr ? 0 : static_cast<lua_Integer>(bot->players().size()));
    return 1;
}

/// findPlayerByName(name) – a convenience the UI-facing scripts use often.
int findPlayer(lua_State* lua) {
    bot::Bot* bot = playerBot(lua);
    const char* name = luaL_checkstring(lua, 1);
    const auto player = bot != nullptr ? bot->players().playerSnapshot(name) : std::nullopt;
    if (!player) {
        lua_pushnil(lua);
        return 1;
    }
    pushPlayer(lua, *player);
    return 1;
}

int itemName(lua_State* lua) {
    const game::ItemDatabase* items = itemDatabase(lua);
    const auto itemId = checkedInteger<uint16_t>(lua, 1);
    const std::string name = items != nullptr ? items->nameOf(itemId) : ("item#" + std::to_string(itemId));
    lua_pushlstring(lua, name.data(), name.size());
    return 1;
}

} // namespace

void installPlayerApi(lua_State* lua) {
    luaL_newmetatable(lua, kMetatable);
    lua_pushstring(lua, "player");
    lua_setfield(lua, -2, "__type");
    lua_pop(lua, 1);
    luaL_getmetatable(lua, kMetatable);
    lua_setfield(lua, LUA_REGISTRYINDEX, kMetatable);

    lua_pushcfunction(lua, getLocal);
    lua_setglobal(lua, "getLocal");
    lua_pushcfunction(lua, getPlayer);
    lua_setglobal(lua, "getPlayer");
    lua_pushcfunction(lua, getPlayers);
    lua_setglobal(lua, "getPlayers");
    lua_pushcfunction(lua, getPlayerCount);
    lua_setglobal(lua, "getPlayerCount");
    lua_pushcfunction(lua, findPlayer);
    lua_setglobal(lua, "findPlayer");
    lua_pushcfunction(lua, itemName);
    lua_setglobal(lua, "itemName");
}

} // namespace zephyr::scripting
