#include "Scripting/Bindings/PacketAPI.hpp"

#include "Bot/Bot.hpp"
#include "Protocol/GameUpdatePacket.hpp"
#include "Protocol/PacketTypes.hpp"
#include "Protocol/VariantList.hpp"
#include "Scripting/ScriptContext.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;
using bot::ConnectionStats;

namespace {

bot::Bot* packetBot(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    return context == nullptr ? nullptr : context->bot;
}

void pushError(lua_State* lua, const core::Error& error) {
    lua_pushboolean(lua, 0);
    lua_pushstring(lua, error.toString().c_str());
}

/// sendPacket(netId, { key = value, ... })
int sendPacket(lua_State* lua) {
    bot::Bot* bot = packetBot(lua);
    if (bot == nullptr) {
        pushError(lua, Error(ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script"));
        return 2;
    }
    const auto netId = static_cast<protocol::NetId>(luaL_checkinteger(lua, 1));
    if (netId == 0) {
        pushError(lua, Error(ErrorCode::INVALID_ARGUMENT, "net id must be 1..65535"));
        return 2;
    }

    protocol::VariantList payload;
    if (lua_istable(lua, 2)) {
        lua_pushnil(lua);
        while (lua_next(lua, 2) != 0) {
            // key at -2, value at -1
            if (lua_type(lua, -2) == LUA_TSTRING) {
                const char* key = lua_tostring(lua, -2);
                if (lua_isnumber(lua, -1)) {
                    payload.set(key, static_cast<int32_t>(lua_tointeger(lua, -1)));
                } else if (lua_isboolean(lua, -1)) {
                    payload.set(key, static_cast<int32_t>(lua_toboolean(lua, -1) ? 1 : 0));
                } else {
                    size_t length = 0;
                    const char* text = luaL_tolstring(lua, -1, &length);
                    payload.set(key, std::string(text, length));
                    lua_pop(lua, 1);
                }
            }
            lua_pop(lua, 1);
        }
    }

    const core::Status status = bot->connection().send(netId, payload);
    if (!status.isOk()) {
        pushError(lua, status.error());
        return 2;
    }
    lua_pushboolean(lua, 1);
    return 1;
}

/// The item id a bare punch sends: the wrench, which the server reads as
/// "swing whatever is in the slot", not a block to place.
constexpr int32_t kPunchItemId = 18;

/// sendAction(kind, x, y, itemId) with kind in punch/place/walk/drop.
int sendAction(lua_State* lua) {
    bot::Bot* bot = packetBot(lua);
    if (bot == nullptr) {
        pushError(lua, Error(ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script"));
        return 2;
    }
    const char* kind = luaL_checkstring(lua, 1);
    const auto x = static_cast<int32_t>(luaL_checkinteger(lua, 2));
    const auto y = static_cast<int32_t>(luaL_checkinteger(lua, 3));
    const auto itemId = static_cast<int32_t>(luaL_optinteger(lua, 4, 0));

    const std::string kindName(kind);
    // A drop is a text action; punch and place are tile changes and need the
    // two packet sequence. Walking is a plain position update. Only punch and
    // place share a code path, so everything else is rejected rather than
    // guessed at.
    if (kindName == "drop") {
        const core::Status status = bot->drop(static_cast<uint16_t>(itemId));
        if (!status.isOk()) {
            pushError(lua, status.error());
            return 2;
        }
        lua_pushboolean(lua, 1);
        return 1;
    }
    if (kindName == "walk") {
        const core::Status status = bot->walkTo(x, y);
        if (!status.isOk()) {
            pushError(lua, status.error());
            return 2;
        }
        lua_pushboolean(lua, 1);
        return 1;
    }

    const bool punch = kindName == "punch";
    if (!punch && kindName != "place") {
        pushError(lua, Error(ErrorCode::INVALID_ARGUMENT, "unknown action kind"));
        return 2;
    }

    const game::Player* player = bot->players().local();
    if (player == nullptr) {
        pushError(lua, Error(ErrorCode::PLAYER_NOT_FOUND, "bot has no local player"));
        return 2;
    }
    const core::Status status = bot->sendTileAction(
        player->x, player->y, x, y, itemId != 0 ? itemId : kPunchItemId, punch);
    if (!status.isOk()) {
        pushError(lua, status.error());
        return 2;
    }
    lua_pushboolean(lua, 1);
    return 1;
}

int packetStats(lua_State* lua) {
    bot::Bot* bot = packetBot(lua);
    if (bot == nullptr) {
        lua_pushinteger(lua, 0);
        lua_pushinteger(lua, 0);
        return 2;
    }
    const ConnectionStats stats = bot->connection().stats();
    lua_pushinteger(lua, static_cast<lua_Integer>(stats.packetsSent));
    lua_pushinteger(lua, static_cast<lua_Integer>(stats.packetsReceived));
    return 2;
}

int packetNames(lua_State* lua) {
    lua_newtable(lua);
    struct Entry {
        protocol::NetId id;
        const char* name;
    };
    static const Entry kEntries[] = {
        {protocol::netid::ServerHello, "server_hello"},
        {protocol::netid::Text, "text"},
        {protocol::netid::GameMessage, "game_message"},
        {protocol::netid::GameUpdatePacket, "game_update"},
        {protocol::netid::Track, "track"},
        {protocol::netid::ClientLogRequest, "client_log_request"},
    };
    int32_t index = 1;
    for (const Entry& entry : kEntries) {
        lua_newtable(lua);
        lua_pushinteger(lua, entry.id);
        lua_setfield(lua, -2, "id");
        lua_pushstring(lua, entry.name);
        lua_setfield(lua, -2, "name");
        lua_rawseti(lua, -2, index++);
    }
    return 1;
}

} // namespace

void installPacketApi(lua_State* lua) {
    lua_pushcfunction(lua, sendPacket);
    lua_setglobal(lua, "sendPacket");
    lua_pushcfunction(lua, sendAction);
    lua_setglobal(lua, "sendAction");
    lua_pushcfunction(lua, packetStats);
    lua_setglobal(lua, "packetStats");
    lua_pushcfunction(lua, packetNames);
    lua_setglobal(lua, "packetNames");
}

} // namespace zephyr::scripting
