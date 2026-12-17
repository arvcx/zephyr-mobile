#include "Scripting/Bindings/WorldAPI.hpp"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "Bot/Bot.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "Game/Players/Player.hpp"
#include "Scripting/ScriptContext.hpp"
#include "Scripting/LuaArguments.hpp"
#include <optional>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

using bot::PathNode;
using bot::PathRequest;
using bot::PathResult;
using bot::Pathfinder;
using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

namespace {

constexpr const char* kMetatable = "zephyr.World";

bot::Bot* worldBot(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    return context == nullptr ? nullptr : context->bot;
}

const game::ItemDatabase* itemDatabase(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    return bot == nullptr ? nullptr : bot->items();
}

/// The item name for an id, or "item#<id>" when the database is missing.
std::string itemName(lua_State* lua, uint16_t itemId) {
    const game::ItemDatabase* items = itemDatabase(lua);
    return items != nullptr ? items->nameOf(itemId) : ("item#" + std::to_string(itemId));
}

/// Pushes a tile as a Lucifer-shaped table: item ids, coordinates, flags, and
/// the methods hasExtra/getExtra/canHarvest/hasFlag/getParent. Tile methods are
/// plain functions on the table (there is no tile userdata), so a script calls
/// them the same way it calls the Lucifer ones.
void pushTile(lua_State* lua, const game::Tile& tile) {
    lua_newtable(lua);
    lua_pushinteger(lua, tile.background);
    lua_setfield(lua, -2, "bg");
    lua_pushinteger(lua, tile.background);
    lua_setfield(lua, -2, "background");
    lua_pushinteger(lua, tile.foreground);
    lua_setfield(lua, -2, "fg");
    lua_pushinteger(lua, tile.foreground);
    lua_setfield(lua, -2, "foreground");
    lua_pushinteger(lua, tile.seedAge);
    lua_setfield(lua, -2, "seed_age");
    lua_pushinteger(lua, tile.extraKind);
    lua_setfield(lua, -2, "object");
    lua_pushinteger(lua, tile.flags);
    lua_setfield(lua, -2, "flags");
    lua_pushinteger(lua, tile.parent);
    lua_setfield(lua, -2, "parent");
    const std::string fgName = itemName(lua, tile.foreground);
    lua_pushlstring(lua, fgName.data(), fgName.size());
    lua_setfield(lua, -2, "foreground_name");

    // Methods. Each takes the tile table as `self` (arg 1), so a colon call
    // works and a dot call with the table passed explicitly also works.
    lua_pushcfunction(lua, [](lua_State* inner) -> int {
        lua_getfield(inner, 1, "object");
        lua_pushboolean(inner, lua_tointeger(inner, -1) != 0 ? 1 : 0);
        return 1;
    });
    lua_setfield(lua, -2, "hasExtra");

    lua_pushcfunction(lua, [](lua_State* inner) -> int {
        lua_getfield(inner, 1, "object");
        const lua_Integer kind = lua_tointeger(inner, -1);
        if (kind == 0) {
            lua_pushnil(inner);
            return 1;
        }
        lua_newtable(inner);
        lua_pushinteger(inner, kind);
        lua_setfield(inner, -2, "kind");
        return 1;
    });
    lua_setfield(lua, -2, "getExtra");

    lua_pushcfunction(lua, [](lua_State* inner) -> int {
        // canHarvest: a tile is harvestable when its foreground is a seed and
        // it carries seed extra data. The engine has no ready flag, so the
        // presence of seed extra is the honest answer.
        lua_getfield(inner, 1, "object");
        const lua_Integer kind = lua_tointeger(inner, -1);
        lua_pushboolean(inner, kind == 4 ? 1 : 0);
        return 1;
    });
    lua_setfield(lua, -2, "canHarvest");

    lua_pushinteger(lua, tile.foreground);
    lua_pushinteger(lua, tile.seedAge);
    lua_pushboolean(lua, tile.isSeed() ? 1 : 0);
    lua_pushboolean(lua, tile.isSeedling() ? 1 : 0);
    lua_pushcclosure(lua, [](lua_State* inner) -> int {
        // Match GrowthClock::cropReady: a clear seedling flag is sufficient;
        // a still-growing seed needs its known growTime and decoded age. Capture
        // the real tile snapshot so Lua edits cannot manufacture a ripe crop.
        const lua_Integer foreground = lua_tointeger(inner, lua_upvalueindex(1));
        const lua_Integer age = lua_tointeger(inner, lua_upvalueindex(2));
        const bool hasSeedExtra = lua_toboolean(inner, lua_upvalueindex(3)) != 0;
        const bool seedling = lua_toboolean(inner, lua_upvalueindex(4)) != 0;
        const game::ItemDatabase* items = itemDatabase(inner);
        const game::ItemDefinition* item =
            foreground > 0 && foreground <= 0xFFFF && items != nullptr
                ? items->find(static_cast<uint32_t>(foreground))
                : nullptr;
        lua_pushboolean(inner, hasSeedExtra && item != nullptr && item->isSeedItem() &&
                                    (!seedling ||
                                     (item->growTime > 0 && age >= 0 &&
                                      static_cast<uint64_t>(age) >= item->growTime)));
        return 1;
    }, 4);
    lua_setfield(lua, -2, "isReadyToHarvest");

    lua_pushcfunction(lua, [](lua_State* inner) -> int {
        lua_getfield(inner, 1, "flags");
        const lua_Integer flags = lua_tointeger(inner, -1);
        const lua_Integer wanted = lua_tointeger(inner, 2);
        lua_pushboolean(inner, (flags & wanted) != 0 ? 1 : 0);
        return 1;
    });
    lua_setfield(lua, -2, "hasFlag");

    lua_pushcfunction(lua, [](lua_State* inner) -> int {
        // getParent: the engine stores the parent as a tile index, not a tile,
        // so the raw index is returned; a script that needs the tile looks it
        // up itself.
        lua_getfield(inner, 1, "parent");
        return 1;
    });
    lua_setfield(lua, -2, "getParent");
}

/// Pushes a dropped item (Lucifer NetObject): id, count, flags, oid and pixel
/// x/y.
void pushDroppedObject(lua_State* lua, const game::DroppedItem& drop) {
    lua_newtable(lua);
    lua_pushinteger(lua, drop.itemId);
    lua_setfield(lua, -2, "id");
    lua_pushinteger(lua, drop.count);
    lua_setfield(lua, -2, "count");
    lua_pushinteger(lua, drop.flags);
    lua_setfield(lua, -2, "flags");
    lua_pushinteger(lua, drop.uid);
    lua_setfield(lua, -2, "oid");
    lua_pushnumber(lua, drop.x);
    lua_setfield(lua, -2, "x");
    lua_pushnumber(lua, drop.y);
    lua_setfield(lua, -2, "y");
}

/// Pushes an NPC in the Lucifer shape.
void pushNpc(lua_State* lua, const game::Npc& npc) {
    lua_newtable(lua);
    lua_pushinteger(lua, npc.type);
    lua_setfield(lua, -2, "type");
    lua_pushinteger(lua, npc.id);
    lua_setfield(lua, -2, "id");
    lua_pushnumber(lua, npc.x);
    lua_setfield(lua, -2, "x");
    lua_pushnumber(lua, npc.y);
    lua_setfield(lua, -2, "y");
    lua_pushnumber(lua, npc.destX);
    lua_setfield(lua, -2, "destx");
    lua_pushnumber(lua, npc.destY);
    lua_setfield(lua, -2, "desty");
    lua_pushnumber(lua, npc.variant);
    lua_setfield(lua, -2, "var");
    lua_pushnumber(lua, npc.unk1);
    lua_setfield(lua, -2, "unk");
}

/// Pushes a player exactly as the PlayerAPI does, so the two agree.
void pushPlayer(lua_State* lua, const game::Player& player) {
    lua_newtable(lua);
    lua_pushinteger(lua, player.netId);
    lua_setfield(lua, -2, "id");
    lua_pushinteger(lua, player.netId);
    lua_setfield(lua, -2, "netid");
    lua_pushlstring(lua, player.name.data(), player.name.size());
    lua_setfield(lua, -2, "name");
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
    lua_pushinteger(lua, player.x);
    lua_setfield(lua, -2, "posx");
    lua_pushinteger(lua, player.y);
    lua_setfield(lua, -2, "posy");
    lua_pushinteger(lua, player.direction);
    lua_setfield(lua, -2, "direction");
    lua_pushboolean(lua, player.isLocal ? 1 : 0);
    lua_setfield(lua, -2, "isLocalPlayer");
}

/// The world is a live view on the bound bot: it is handed out as a userdata so
/// identity comparisons stay stable, and its methods read the current world.
int getWorld(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    if (bot == nullptr || !bot->hasWorld()) {
        lua_pushnil(lua);
        return 1;
    }
    lua_getglobal(lua, "__zephyr_world");
    if (lua_isuserdata(lua, -1)) {
        return 1;
    }
    lua_pop(lua, 1);
    pushObject(lua, kMetatable, 1);
    lua_pushvalue(lua, -1);
    lua_setglobal(lua, "__zephyr_world");
    return 1;
}

int getTile(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    const auto x = checkedInteger<int32_t>(lua, 1);
    const auto y = checkedInteger<int32_t>(lua, 2);
    if (bot == nullptr || !bot->hasWorld()) {
        lua_pushnil(lua);
        return 1;
    }
    std::optional<game::Tile> snapshot;
    {
        const auto& world = bot->world().world();
        const auto guard = world.readGuard();
        if (const auto* tile = world.tile(x, y)) snapshot = *tile;
    }
    if (!snapshot) {
        lua_pushnil(lua);
        return 1;
    }
    // Lua allocation/error paths run after releasing the owning world's lock.
    pushTile(lua, *snapshot);
    lua_pushinteger(lua, x);
    lua_setfield(lua, -2, "x");
    lua_pushinteger(lua, y);
    lua_setfield(lua, -2, "y");
    return 1;
}

struct TileSnapshot {
    int32_t x, y;
    game::Tile tile;
};

std::vector<TileSnapshot> snapshotTiles(const game::World& world, bool includeEmpty) {
    std::vector<TileSnapshot> snapshots;
    const auto guard = world.readGuard();
    if (includeEmpty) snapshots.reserve(world.tileCount());
    for (int32_t y = 0; y < world.height(); ++y) {
        for (int32_t x = 0; x < world.width(); ++x) {
            const auto& tile = world.tileAt(x, y);
            if (includeEmpty || tile.foreground != 0 || tile.hasExtra())
                snapshots.push_back({x, y, tile});
        }
    }
    return snapshots;
}

int getTileSnapshots(lua_State* lua, bool includeEmpty) {
    bot::Bot* bot = worldBot(lua);
    const auto snapshots = bot != nullptr ? snapshotTiles(bot->world().world(), includeEmpty)
                                          : std::vector<TileSnapshot>{};
    lua_newtable(lua);
    int32_t index = 1;
    for (const auto& snapshot : snapshots) {
        pushTile(lua, snapshot.tile);
        lua_pushinteger(lua, snapshot.x);
        lua_setfield(lua, -2, "x");
        lua_pushinteger(lua, snapshot.y);
        lua_setfield(lua, -2, "y");
        lua_rawseti(lua, -2, index++);
    }
    return 1;
}

int getTiles(lua_State* lua) { return getTileSnapshots(lua, false); }

// Every tile, including air: snapshot under the lock, format after unlocking.
int getTilesSafe(lua_State* lua) { return getTileSnapshots(lua, true); }

int getObjects(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    lua_newtable(lua);
    if (bot == nullptr || !bot->hasWorld()) {
        return 1;
    }
    int32_t index = 1;
    for (const game::DroppedItem& drop : bot->world().world().droppedItems()) {
        pushDroppedObject(lua, drop);
        lua_rawseti(lua, -2, index++);
    }
    return 1;
}

/// world:getObject(oid) — one dropped item by uid.
int getObject(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    const auto uid = checkedInteger<uint32_t>(lua, 1);
    if (bot == nullptr || !bot->hasWorld()) {
        lua_pushnil(lua);
        return 1;
    }
    for (const game::DroppedItem& drop : bot->world().world().droppedItems()) {
        if (drop.uid == uid) {
            pushDroppedObject(lua, drop);
            return 1;
        }
    }
    lua_pushnil(lua);
    return 1;
}

int getPlayers(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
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

int getNpcs(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    lua_newtable(lua);
    if (bot == nullptr || !bot->hasWorld()) {
        return 1;
    }
    int32_t index = 1;
    for (const game::Npc& npc : bot->world().world().npcs()) {
        pushNpc(lua, npc);
        lua_rawseti(lua, -2, index++);
    }
    return 1;
}

/// getNPC(id) — one NPC by its world id.
int getNpc(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    const auto id = checkedInteger<int>(lua, 1);
    if (bot == nullptr || !bot->hasWorld()) {
        lua_pushnil(lua);
        return 1;
    }
    for (const game::Npc& npc : bot->world().world().npcs()) {
        if (npc.id == id) {
            pushNpc(lua, npc);
            return 1;
        }
    }
    lua_pushnil(lua);
    return 1;
}

int worldName(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    lua_pushstring(lua, bot == nullptr ? "" : bot->world().name().c_str());
    return 1;
}

int worldWidth(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    lua_pushinteger(lua, bot == nullptr ? 0 : bot->world().width());
    return 1;
}

int worldHeight(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    lua_pushinteger(lua, bot == nullptr ? 0 : bot->world().height());
    return 1;
}

int worldVersion(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    lua_pushinteger(lua, bot == nullptr ? 0 : bot->world().world().version());
    return 1;
}

int worldTileCount(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    lua_pushinteger(lua, bot == nullptr ? 0 : static_cast<lua_Integer>(bot->world().world().tileCount()));
    return 1;
}

/// world:isPublic() — the README says `public` is a field; the wire carries the
/// isOpenToPublic tile flag rather than a world flag, so this reports whether
/// the world lock tile is open, which is the honest mapping.
int worldIsPublic(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    bool isPublic=false;
    if(bot!=nullptr && bot->hasWorld()) {
        const auto& world=bot->world().world();
        const auto guard=world.readGuard();
        const auto lockIndex=world.worldLockIndex();
        int32_t x=0,y=0;
        if(lockIndex>=0 && world.fromIndex(lockIndex,x,y)) {
            const auto* tile=world.tile(x,y);
            isPublic=tile && tile->isOpenToPublic();
        }
    }
    lua_pushboolean(lua,isPublic);
    return 1;
}

int isWalkable(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    const auto x = checkedInteger<int32_t>(lua, 1);
    const auto y = checkedInteger<int32_t>(lua, 2);
    lua_pushboolean(lua, bot != nullptr && bot->world().isWalkable(x, y) ? 1 : 0);
    return 1;
}

int findItem(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    const auto itemId = checkedInteger<uint16_t>(lua, 1);
    if (bot == nullptr || !bot->hasWorld()) {
        lua_pushnil(lua);
        return 1;
    }
    const auto player = bot->players().playerSnapshot(bot->localPlayerNetId());
    const auto fromX = player.has_value() ? player->x : 0;
    const auto fromY = player.has_value() ? player->y : 0;
    int32_t x = 0;
    int32_t y = 0;
    if (!bot->world().world().findHarvestable(itemId, fromX, fromY, x, y)) {
        lua_pushnil(lua);
        return 1;
    }
    lua_newtable(lua);
    lua_pushinteger(lua, x);
    lua_setfield(lua, -2, "x");
    lua_pushinteger(lua, y);
    lua_setfield(lua, -2, "y");
    return 1;
}

int findPath(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    if (bot == nullptr || !bot->hasWorld()) {
        lua_pushnil(lua);
        lua_pushstring(lua, "no world loaded");
        return 2;
    }
    const auto player = bot->players().playerSnapshot(bot->localPlayerNetId());
    if (!player) {
        lua_pushnil(lua);
        lua_pushstring(lua, "no local player");
        return 2;
    }
    PathRequest request;
    request.startX = player->x;
    request.startY = player->y;
    request.goalX = checkedInteger<int32_t>(lua, 1);
    request.goalY = checkedInteger<int32_t>(lua, 2);

    Result<PathResult> path = Pathfinder::find(bot->world().world(), request);
    if (path.hasError()) {
        lua_pushnil(lua);
        lua_pushstring(lua, path.error().toString().c_str());
        return 2;
    }

    lua_newtable(lua);
    int32_t index = 1;
    for (const PathNode& node : path.value().nodes) {
        lua_newtable(lua);
        lua_pushinteger(lua, node.x);
        lua_setfield(lua, -2, "x");
        lua_pushinteger(lua, node.y);
        lua_setfield(lua, -2, "y");
        lua_rawseti(lua, -2, index++);
    }
    return 1;
}

/// world:isValidPosition(x, y) — inside the world bounds.
int worldIsValidPosition(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    const auto x = checkedInteger<int32_t>(lua, 1);
    const auto y = checkedInteger<int32_t>(lua, 2);
    lua_pushboolean(lua, bot != nullptr && bot->hasWorld() &&
                             bot->world().world().inBounds(x, y)
                         ? 1
                         : 0);
    return 1;
}

/// world:hasAccess(x, y) — the tile is walkable for the bot.
int worldHasAccess(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    const auto x = checkedInteger<int32_t>(lua, 1);
    const auto y = checkedInteger<int32_t>(lua, 2);
    lua_pushboolean(lua, bot != nullptr && bot->hasWorld() && bot->world().isWalkable(x, y) ? 1 : 0);
    return 1;
}

/// world:hasAdventure(itemId) — the engine does not model adventure items, so
/// this always reports false rather than guessing.
int worldHasAdventure(lua_State* lua) {
    static_cast<void>(lua);
    lua_pushboolean(lua, 0);
    return 1;
}

/// world:getAdventures() — empty table; adventure items are not modelled.
int worldGetAdventures(lua_State* lua) {
    lua_newtable(lua);
    return 1;
}

/// world:getTileParent(tile) — the tile a tile is attached to. The engine stores
/// the parent as a tile index, so this resolves it back to a tile when it can.
int worldGetTileParent(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    if (bot == nullptr || !bot->hasWorld() || lua_type(lua, 2) != LUA_TTABLE) {
        lua_pushnil(lua);
        return 1;
    }
    lua_getfield(lua, 2, "parent");
    int converted=0;
    const auto parentIndex=lua_tointegerx(lua,-1,&converted);
    lua_pop(lua,1);
    if(!converted || parentIndex<0 || parentIndex>std::numeric_limits<int32_t>::max()) {
        lua_pushnil(lua);return 1;
    }
    int32_t x=0,y=0;
    std::optional<game::Tile> snapshot;
    {
        const auto& world=bot->world().world();
        const auto guard=world.readGuard();
        if(world.fromIndex(static_cast<int32_t>(parentIndex),x,y)) {
            if(const auto* tile=world.tile(x,y)) snapshot=*tile;
        }
    }
    if(!snapshot) {lua_pushnil(lua);return 1;}
    pushTile(lua,*snapshot);
    lua_pushinteger(lua, x);
    lua_setfield(lua, -2, "x");
    lua_pushinteger(lua, y);
    lua_setfield(lua, -2, "y");
    return 1;
}

/// world:getLocal() — the local player table, or nil.
int worldGetLocal(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    const auto player = bot != nullptr ? bot->players().playerSnapshot(bot->localPlayerNetId()) : std::nullopt;
    if (!player) {
        lua_pushnil(lua);
        return 1;
    }
    pushPlayer(lua, *player);
    return 1;
}

/// world:getPlayer(key) / world:getPlayers() — players by net id or name.
int worldGetPlayer(lua_State* lua) {
    bot::Bot* bot = worldBot(lua);
    if (bot == nullptr) {
        lua_pushnil(lua);
        return 1;
    }
    std::optional<game::Player> player;
    if (lua_isnumber(lua, 2)) {
        player = bot->players().playerSnapshot(checkedInteger<int32_t>(lua, 2));
    } else if (lua_isstring(lua, 2)) {
        player = bot->players().playerSnapshot(std::string_view(lua_tostring(lua, 2)));
    }
    if (!player) {
        lua_pushnil(lua);
        return 1;
    }
    pushPlayer(lua, *player);
    return 1;
}

/// The method forms strip the self argument and reuse the global bodies.
int methodRemove1Then(lua_State* lua, int (*fn)(lua_State*)) {
    lua_remove(lua, 1);
    return fn(lua);
}

int worldGetTileMethod(lua_State* lua) { return methodRemove1Then(lua, getTile); }
int worldGetTilesMethod(lua_State* lua) { return methodRemove1Then(lua, getTiles); }
int worldGetTilesSafeMethod(lua_State* lua) { return methodRemove1Then(lua, getTilesSafe); }
int worldGetObjectsMethod(lua_State* lua) { return methodRemove1Then(lua, getObjects); }
int worldGetPlayersMethod(lua_State* lua) { return methodRemove1Then(lua, getPlayers); }
int worldGetNpcsMethod(lua_State* lua) { return methodRemove1Then(lua, getNpcs); }

const luaL_Reg kWorldMethods[] = {
    {"name", worldName},
    {"width", worldWidth},
    {"height", worldHeight},
    {"version", worldVersion},
    {"tileCount", worldTileCount},
    {"isValidPosition", worldIsValidPosition},
    {"isValidTile", [](lua_State* lua) { return methodRemove1Then(lua, worldIsValidPosition); }},
    {"hasAccess", worldHasAccess},
    {"hasAdventure", worldHasAdventure},
    {"getAdventures", worldGetAdventures},
    {"getLocal", worldGetLocal},
    {"getTile", worldGetTileMethod},
    {"getTiles", worldGetTilesMethod},
    {"getTilesSafe", worldGetTilesSafeMethod},
    {"getObject", [](lua_State* l) { return methodRemove1Then(l, getObject); }},
    {"getObjects", worldGetObjectsMethod},
    {"getPlayers", worldGetPlayersMethod},
    {"getPlayer", worldGetPlayer},
    {"getNPC", [](lua_State* l) { return methodRemove1Then(l, getNpc); }},
    {"getNPCs", worldGetNpcsMethod},
    {"getTileParent", worldGetTileParent},
    {nullptr, nullptr},
};

/// Property read for `world.name`, `world.x`, `world.tile_count`, `world.public`
/// and the live collections, falling through to the method table.
/// Pushes the value of a world property and returns true when `key` is one.
///
/// The property wins over a method of the same name, exactly as it does on the
/// bot object: the methods table carries "name", "width", "height" and
/// "version" as well, and looking there first handed every property read a
/// *function value* -- `world.name` was a function, not the world's name.
bool pushWorldProperty(lua_State* lua, const game::World& world, const std::string& key) {
    if (key == "name") {
        lua_pushstring(lua, world.name().c_str());
    } else if (key == "x" || key == "width") {
        lua_pushinteger(lua, world.width());
    } else if (key == "y" || key == "height") {
        lua_pushinteger(lua, world.height());
    } else if (key == "tile_count") {
        lua_pushinteger(lua, static_cast<lua_Integer>(world.tileCount()));
    } else if (key == "version") {
        lua_pushinteger(lua, world.version());
    } else {
        return false;
    }
    return true;
}

int worldIndex(lua_State* lua) {
    if (lua_type(lua, 2) != LUA_TSTRING) {
        lua_pushnil(lua);
        return 1;
    }
    const std::string key = lua_tostring(lua, 2);

    bot::Bot* bot = worldBot(lua);
    if (bot != nullptr && bot->hasWorld() &&
        pushWorldProperty(lua, bot->world().world(), key)) {
        return 1;
    }

    lua_getmetatable(lua, 1);
    lua_getfield(lua, -1, "methods");
    if (lua_istable(lua, -1)) {
        lua_getfield(lua, -1, key.c_str());
        if (lua_isfunction(lua, -1)) {
            return 1;
        }
    }
    lua_pop(lua, 3);

    bot::Bot* owner = worldBot(lua);
    if (owner == nullptr || !owner->hasWorld()) {
        lua_pushnil(lua);
        return 1;
    }
    if (key == "objects") {
        return getObjects(lua);
    } else if (key == "players") {
        return getPlayers(lua);
    } else if (key == "npcs") {
        return getNpcs(lua);
    } else if (key == "tiles") {
        return getTilesSafe(lua);
    } else if (key == "public") {
        lua_pushvalue(lua, 1);
        return worldIsPublic(lua);
    } else {
        lua_pushnil(lua);
    }
    return 1;
}

} // namespace

void installWorldApi(lua_State* lua) {
    luaL_newmetatable(lua, kMetatable);
    lua_newtable(lua);
    luaL_setfuncs(lua, kWorldMethods, 0);
    lua_setfield(lua, -2, "methods");
    lua_pushcfunction(lua, worldIndex);
    lua_setfield(lua, -2, "__index");
    lua_pushstring(lua, "world");
    lua_setfield(lua, -2, "__type");
    lua_pop(lua, 1);
    luaL_getmetatable(lua, kMetatable);
    lua_setfield(lua, LUA_REGISTRYINDEX, kMetatable);

    lua_pushcfunction(lua, getWorld);
    lua_setglobal(lua, "getWorld");
    lua_pushcfunction(lua, getTile);
    lua_setglobal(lua, "getTile");
    lua_pushcfunction(lua, getTiles);
    lua_setglobal(lua, "getTiles");
    lua_pushcfunction(lua, getTilesSafe);
    lua_setglobal(lua, "getTilesSafe");
    lua_pushcfunction(lua, getObjects);
    lua_setglobal(lua, "getObjects");
    lua_pushcfunction(lua, getObject);
    lua_setglobal(lua, "getObject");
    lua_pushcfunction(lua, getPlayers);
    lua_setglobal(lua, "getPlayers");
    lua_pushcfunction(lua, getNpcs);
    lua_setglobal(lua, "getNPCs");
    lua_pushcfunction(lua, getNpc);
    lua_setglobal(lua, "getNPC");
    lua_pushcfunction(lua, isWalkable);
    lua_setglobal(lua, "isWalkable");
    lua_pushcfunction(lua, findItem);
    lua_setglobal(lua, "findItem");
    lua_pushcfunction(lua, findPath);
    lua_setglobal(lua, "findPath");
}

} // namespace zephyr::scripting
