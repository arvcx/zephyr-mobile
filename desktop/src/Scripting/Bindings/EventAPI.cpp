#include "Scripting/Bindings/EventAPI.hpp"

#include <vector>

#include "Core/Logger.hpp"
#include "Scripting/ScriptContext.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

namespace {

constexpr const char* kSubsystem = "scripting.listen";

/// listen("packet", function(event) ... end)
int listen(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    if (context == nullptr || context->events == nullptr) {
        return luaL_error(lua, "the event dispatcher is unavailable");
    }
    const char* name = luaL_checkstring(lua, 1);
    LuaEvent event = LuaEvent::Tick;
    if (!parseLuaEvent(name, event)) {
        return luaL_error(lua, "unknown event '%s'", name);
    }
    luaL_checktype(lua, 2, LUA_TFUNCTION);
    context->events->listen(event, lua, 2);
    LUM_DEBUG(kSubsystem, "script registered a listener for '%s'", name);
    return 0;
}

/// unlisten(name) drops every listener for an event. With no argument it clears
/// every event, so the SylphieJS `unlistenEvents()` spelling works through it.
int unlisten(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    if (context == nullptr || context->events == nullptr) {
        return 0;
    }
    if (lua_isnoneornil(lua, 1)) {
        context->events->clearAll();
        return 0;
    }
    const char* name = luaL_checkstring(lua, 1);
    LuaEvent event = LuaEvent::Tick;
    if (parseLuaEvent(name, event)) {
        context->events->clear(event);
    }
    return 0;
}

/// listeners() reports how many callbacks are registered per event.
int listeners(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    lua_newtable(lua);
    if (context == nullptr || context->events == nullptr) {
        return 1;
    }
    for (size_t i = 0; i < static_cast<size_t>(LuaEvent::Count); ++i) {
        const auto event = static_cast<LuaEvent>(i);
        lua_pushinteger(lua, static_cast<lua_Integer>(context->events->listenerCount(event)));
        lua_setfield(lua, -2, toString(event));
    }
    return 1;
}

/// addEvent(key, fn) — the Lucifer/SylphieJS spelling of listen(). `key` is an
/// event name string, or an `Event` enum value (which carries the same string).
/// Accepts both call orders the references use: addEvent(name, fn) and, for a
/// script that passes the function first, addEvent(fn, name).
int addEvent(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    if (context == nullptr || context->events == nullptr) {
        return luaL_error(lua, "the event dispatcher is unavailable");
    }
    int nameIndex = 1;
    int fnIndex = 2;
    if (lua_isfunction(lua, 1)) {
        nameIndex = 2;
        fnIndex = 1;
    }
    const char* name = luaL_checkstring(lua, nameIndex);
    LuaEvent event = LuaEvent::Tick;
    if (!parseLuaEvent(name, event)) {
        return luaL_error(lua, "unknown event '%s'", name);
    }
    luaL_checktype(lua, fnIndex, LUA_TFUNCTION);
    context->events->listen(event, lua, fnIndex);
    return 0;
}

/// removeEvent(key) — drops every listener for an event, the SylphieJS name for
/// unlisten(). With no argument it clears every event.
int removeEvent(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    if (context == nullptr || context->events == nullptr) {
        return 0;
    }
    if (lua_isnoneornil(lua, 1)) {
        context->events->clearAll();
        return 0;
    }
    const char* name = luaL_checkstring(lua, 1);
    LuaEvent event = LuaEvent::Tick;
    if (parseLuaEvent(name, event)) {
        context->events->clear(event);
    }
    return 0;
}

/// listenEvents(secs) — a compatibility shim. The references block the script
/// while dispatching listeners; this engine dispatches them every frame from the
/// manager, so there is nothing to block on. It returns the interval in ms, the
/// value a SylphieJS script expects back, so a script that reads it is not
/// surprised.
int listenEvents(lua_State* lua) {
    const lua_Integer seconds = luaL_optinteger(lua, 1, 0);
    lua_pushinteger(lua, seconds * 1000);
    return 1;
}

} // namespace

void installEventApi(lua_State* lua) {
    lua_pushcfunction(lua, listen);
    lua_setglobal(lua, "listen");
    lua_pushcfunction(lua, unlisten);
    lua_setglobal(lua, "unlisten");
    lua_pushcfunction(lua, listeners);
    lua_setglobal(lua, "listeners");
    lua_pushcfunction(lua, addEvent);
    lua_setglobal(lua, "addEvent");
    lua_pushcfunction(lua, removeEvent);
    lua_setglobal(lua, "removeEvent");
    // Mori/GTBot spellings for the handler registry: removeEvents() clears all.
    lua_pushcfunction(lua, removeEvent);
    lua_setglobal(lua, "removeEvents");
    // listenEvents(secs) / unlistenEvents(): the SylphieJS block-and-dispatch
    // window. This engine already dispatches listeners every frame, so
    // listenEvents is a no-op that returns the interval and unlistenEvents
    // clears handlers, which keeps the verbs callable without changing behaviour.
    lua_pushcfunction(lua, listenEvents);
    lua_setglobal(lua, "listenEvents");
    lua_pushcfunction(lua, unlisten);
    lua_setglobal(lua, "unlistenEvents");
}

} // namespace zephyr::scripting
