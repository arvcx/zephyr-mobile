#include "Scripting/ScriptContext.hpp"

#include <atomic>

#include "Core/Logger.hpp"
#include "Scripting/LuaRuntime.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

namespace {
std::atomic<int> g_objectIds{1};
}

int storeContext(lua_State* lua, ScriptContext* context) {
    lua_pushlightuserdata(lua, context);
    lua_setfield(lua, LUA_REGISTRYINDEX, "zephyr.context");
    return 0;
}

ScriptContext* fetchContext(lua_State* lua) {
    lua_getfield(lua, LUA_REGISTRYINDEX, "zephyr.context");
    auto* context = static_cast<ScriptContext*>(lua_touserdata(lua, -1));
    lua_pop(lua, 1);
    return context;
}

int allocateObjectId(lua_State* lua) { return g_objectIds.fetch_add(1); }

int pushObject(lua_State* lua, const char* typeName, int id) {
    // One user value, always a fresh table. That is where a binding's
    // __newindex puts a field a script sets on the object (bot.bypass_logon =
    // false) and where __index reads it back. With no user value there is no
    // table there to write into, and a script's first assignment to such a field
    // crashed the process.
    void* memory = lua_newuserdatauv(lua, sizeof(int), 1);
    *static_cast<int*>(memory) = id;
    lua_newtable(lua);
    lua_setiuservalue(lua, -2, 1);

    luaL_getmetatable(lua, typeName);
    lua_setmetatable(lua, -2);

    // Mirror the pointer into the registry table so bindings can resolve it.
    lua_pushstring(lua, typeName);
    lua_rawget(lua, LUA_REGISTRYINDEX);
    if (lua_istable(lua, -1)) {
        lua_pushinteger(lua, id);
        lua_pushvalue(lua, -3);
        lua_rawset(lua, -3);
    }
    lua_pop(lua, 1);
    return 1;
}

bool readObject(lua_State* lua, int stackIndex, const char* typeName, int& outId) {
    if (!lua_isuserdata(lua, stackIndex)) {
        return false;
    }
    void* memory = lua_touserdata(lua, stackIndex);
    if (memory == nullptr) {
        return false;
    }
    // Verify the userdata carries the expected metatable.
    if (!lua_getmetatable(lua, stackIndex)) {
        return false;
    }
    luaL_getmetatable(lua, typeName);
    // lua_compare answers 1 when the values are equal (0 when they are not), so
    // the test is `!= 0`. Written the other way round it accepted every userdata
    // whose metatable did *not* match — which made resolveBot read a bot id out
    // of an unrelated object and fall back to "no bot" for the right one, so a
    // bot handed back by addBot/getBots answered every method with "no bot is
    // bound to this script".
    const bool matches = lua_istable(lua, -1) && lua_compare(lua, -1, -2, LUA_OPEQ) != 0;
    lua_pop(lua, 2);
    if (!matches) {
        return false;
    }
    outId = *static_cast<int*>(memory);
    return true;
}

void releaseObject(lua_State* lua, int id) {
    lua_pushstring(lua, "zephyr.objects");
    lua_rawget(lua, LUA_REGISTRYINDEX);
    if (lua_istable(lua, -1)) {
        lua_pushinteger(lua, id);
        lua_pushnil(lua);
        lua_rawset(lua, -3);
    }
    lua_pop(lua, 1);
}

} // namespace zephyr::scripting
