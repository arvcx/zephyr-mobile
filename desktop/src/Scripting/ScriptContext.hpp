#pragma once

// Shared state handed to the Lua bindings.
//
// The context is stored in the Lua registry so every C function can reach it
// without a global: one script, one context, one bot (or none).

#include <cstdint>
#include <string>

#include "Core/Error.hpp"
#include "Core/EventBus.hpp"
#include "Core/TaskManager.hpp"
#include "Network/HttpClient.hpp"

struct lua_State;

namespace zephyr::bot {
class Bot;
class BotManager;
}

namespace zephyr::game {
class ItemDatabase;
}

namespace zephyr::scripting {

class LuaRuntime;
class LuaEventDispatcher;

struct ScriptContext {
    LuaRuntime* runtime = nullptr;
    bot::Bot* bot = nullptr;
    /// The bot manager, so a script can create a bot (the token-login addBot).
    /// Null when scripting runs without one, in which case addBot reports rather
    /// than crashing.
    bot::BotManager* bots = nullptr;
    core::EventBus* bus = nullptr;
    core::TaskManager* tasks = nullptr;
    net::HttpClient* http = nullptr;
    /// The item catalogue, so `getInfo(id)` and `getInfo("Dirt")` can answer.
    /// Null when scripting runs without one (a bare test harness), in which case
    /// both report nil rather than crashing.
    const game::ItemDatabase* items = nullptr;
    LuaEventDispatcher* events = nullptr;
    std::string scriptName;
    std::string scriptRoot;
    /// The sandbox switches the configuration file owns (`scripts.allow_file_io`
    /// and `scripts.allow_http`). They are read into the context because the
    /// bindings are what enforce them, and a switch the runtime never asks
    /// about is a switch that does nothing.
    bool allowFileIo = true;
    bool allowHttp = true;
    uint32_t botId = 0;
};

/// Stores the context in the registry. Returns the registry key.
int storeContext(::lua_State* lua, ScriptContext* context);
ScriptContext* fetchContext(::lua_State* lua);

/// Binding installers. Each is idempotent and safe to call on a fresh state.
void installUtilApi(::lua_State* lua);
void installBotApi(::lua_State* lua);
void installWorldApi(::lua_State* lua);
void installPlayerApi(::lua_State* lua);
void installInventoryApi(::lua_State* lua);
void installPacketApi(::lua_State* lua);
void installHttpApi(::lua_State* lua);
void installEventApi(::lua_State* lua);

/// Registers an object pointer under `id` and returns a userdata handle.
int pushObject(::lua_State* lua, const char* typeName, int id);
bool readObject(::lua_State* lua, int stackIndex, const char* typeName, int& outId);

/// Allocates a new object id (stable per runtime).
int allocateObjectId(::lua_State* lua);
void releaseObject(::lua_State* lua, int id);

} // namespace zephyr::scripting
