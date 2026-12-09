#include "Scripting/LuaEvents.hpp"
#include "Scripting/LuaRuntime.hpp"
#include "Scripting/ScriptContext.hpp"

#include <atomic>

#include "Core/Logger.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

namespace {
constexpr const char* kSubsystem = "scripting.events";
constexpr const char* kListenersKey = "zephyr.listeners";
}

const char* toString(LuaEvent event) noexcept {
    switch (event) {
    case LuaEvent::Packet: return "packet";
    case LuaEvent::WorldEnter: return "world_enter";
    case LuaEvent::WorldLeave: return "world_leave";
    case LuaEvent::BotConnect: return "bot_connect";
    case LuaEvent::BotDisconnect: return "bot_disconnect";
    case LuaEvent::Console: return "console";
    case LuaEvent::Tick: return "tick";
    case LuaEvent::PlayerJoin: return "player_join";
    case LuaEvent::PlayerLeave: return "player_leave";
    case LuaEvent::Chat: return "chat";
    case LuaEvent::TileChange: return "tile_change";
    case LuaEvent::Dialog: return "dialog";
    case LuaEvent::Count: break;
    }
    return "unknown";
}

namespace {

/// The other half of the name contract: what a script writes when it comes
/// from the PRD or from GTBot-JS. The engine spelling stays the canonical one,
/// so `listeners()` and the docs have exactly one answer per event.
struct EventAlias {
    const char* name;
    LuaEvent event;
};

constexpr EventAlias kEventAliases[] = {
    {"onPacket", LuaEvent::Packet},
    {"onWorldJoin", LuaEvent::WorldEnter},
    {"onWorldLeave", LuaEvent::WorldLeave},
    {"onConnect", LuaEvent::BotConnect},
    {"onDisconnect", LuaEvent::BotDisconnect},
    {"onConsole", LuaEvent::Console},
    {"onPlayerJoin", LuaEvent::PlayerJoin},
    {"onPlayerLeave", LuaEvent::PlayerLeave},
    {"onChat", LuaEvent::Chat},
    {"onTileChange", LuaEvent::TileChange},
    {"onDialog", LuaEvent::Dialog},
    // SylphieJS spellings. `connect`/`disconnect` are its names for the bot
    // connection events; `game_message` is a chat delivered as a game message,
    // which this engine routes to the chat event.
    {"connect", LuaEvent::BotConnect},
    {"disconnect", LuaEvent::BotDisconnect},
    {"game_message", LuaEvent::Chat},
    {"world_join", LuaEvent::WorldEnter},
};

} // namespace

bool parseLuaEvent(std::string_view name, LuaEvent& out) {
    for (size_t i = 0; i < static_cast<size_t>(LuaEvent::Count); ++i) {
        const auto candidate = static_cast<LuaEvent>(i);
        if (name == toString(candidate)) {
            out = candidate;
            return true;
        }
    }
    for (const EventAlias& alias : kEventAliases) {
        if (name == alias.name) {
            out = alias.event;
            return true;
        }
    }
    return false;
}

const char* globalHandlerName(LuaEvent event) noexcept {
    switch (event) {
    case LuaEvent::Packet: return "onPacket";
    case LuaEvent::WorldEnter: return "onWorldJoin";
    case LuaEvent::WorldLeave: return "onWorldLeave";
    case LuaEvent::BotConnect: return "onConnect";
    case LuaEvent::BotDisconnect: return "onDisconnect";
    case LuaEvent::Console: return "onConsole";
    // A handler per frame would have to be cheap to be worth it, and no
    // reference dispatches one: tick stays listen() only.
    case LuaEvent::Tick: return nullptr;
    case LuaEvent::PlayerJoin: return "onPlayerJoin";
    case LuaEvent::PlayerLeave: return "onPlayerLeave";
    case LuaEvent::Chat: return "onChat";
    case LuaEvent::TileChange: return "onTileChange";
    case LuaEvent::Dialog: return "onDialog";
    case LuaEvent::Count: break;
    }
    return nullptr;
}

LuaEventDispatcher::~LuaEventDispatcher() { clearAll(); }

void LuaEventDispatcher::listen(LuaEvent event, lua_State* thread, int stackIndex) {
    if (thread == nullptr) {
        return;
    }
    // The execution lock is always taken before the listener mutex. The error
    // path inside a handler takes the listener mutex while holding this one, so
    // the reverse order here would be an inversion waiting for two threads.
    ExecGuard exec(exec_);
    Entry entry;
    // The callback sits on the thread the binding runs on. Reading it from the
    // main state instead would pick up an unrelated value: a script body is a
    // coroutine, so every binding sees the coroutine's stack.
    lua_pushvalue(thread, stackIndex);
    entry.ref = luaL_ref(thread, LUA_REGISTRYINDEX);

    std::lock_guard lock(mutex_);
    std::vector<Entry>& bucket = listeners_[event];
    bucket.push_back(entry);
}

void LuaEventDispatcher::clear(LuaEvent event) {
    ExecGuard exec(exec_);
    std::vector<Entry> entries;
    {
        std::lock_guard lock(mutex_);
        const auto it = listeners_.find(event);
        if (it == listeners_.end()) {
            return;
        }
        entries = it->second;
        listeners_.erase(it);
    }
    for (const Entry& entry : entries) {
        luaL_unref(lua_, LUA_REGISTRYINDEX, entry.ref);
    }
}

void LuaEventDispatcher::clearAll() {
    ExecGuard exec(exec_);
    std::vector<std::pair<LuaEvent, std::vector<Entry>>> everything;
    {
        std::lock_guard lock(mutex_);
        for (auto& [event, entries] : listeners_) {
            everything.emplace_back(event, entries);
        }
        listeners_.clear();
        native_.clear();
    }
    for (auto& [event, entries] : everything) {
        static_cast<void>(event);
        for (const Entry& entry : entries) {
            luaL_unref(lua_, LUA_REGISTRYINDEX, entry.ref);
        }
    }
}

void LuaEventDispatcher::listenNative(LuaEvent event, NativeListener listener) {
    std::lock_guard lock(mutex_);
    native_[event].push_back(std::move(listener));
}

void LuaEventDispatcher::clearNative(LuaEvent event) {
    std::lock_guard lock(mutex_);
    native_.erase(event);
}

void LuaEventDispatcher::emit(LuaEvent event, const std::map<std::string, std::string>& payload) {
    std::vector<Entry> entries;
    std::vector<NativeListener> natives;
    {
        std::lock_guard lock(mutex_);
        const auto it = listeners_.find(event);
        if (it != listeners_.end()) {
            entries = it->second;
        }
        const auto nativeIt = native_.find(event);
        if (nativeIt != native_.end()) {
            natives = nativeIt->second;
        }
    }

    for (const auto& listener : natives) {
        try {
            listener(payload);
        } catch (const std::exception& error) {
            LUM_ERROR(kSubsystem, "native listener for '%s' threw: %s", toString(event), error.what());
        }
    }

    for (const Entry& entry : entries) {
        callListener(event, entry, payload);
    }

    // The script may have defined this event as a global handler instead of
    // (or as well as) calling listen(): `function onWorldJoin(world)` is how a
    // GTBot-JS script receives it, and it never subscribes to anything.
    callGlobalHandler(event, payload);
}

void LuaEventDispatcher::emit(LuaEvent event, const std::string& key, const std::string& value) {
    std::map<std::string, std::string> payload;
    payload[key] = value;
    emit(event, payload);
}

bool LuaEventDispatcher::hasGlobalHandler(LuaEvent event) {
    if (lua_ == nullptr) {
        return false;
    }
    const char* name = globalHandlerName(event);
    if (name == nullptr) {
        return false;
    }
    ExecGuard exec(exec_);
    lua_getglobal(lua_, name);
    const bool isFunction = lua_isfunction(lua_, -1) != 0;
    lua_pop(lua_, 1);
    return isFunction;
}

bool LuaEventDispatcher::hasAnyHandler() {
    if (totalListeners() > 0) {
        return true;
    }
    // A global handler (`function onChat(...)`) is delivered to a script that
    // never called listen(), so counting listeners alone would call such a
    // script finished and then drop every event the manager sends it.
    for (int i = 0; i < static_cast<int>(LuaEvent::Count); ++i) {
        if (hasGlobalHandler(static_cast<LuaEvent>(i))) {
            return true;
        }
    }
    return false;
}

void LuaEventDispatcher::callListener(LuaEvent event, const Entry& entry,
                                      const std::map<std::string, std::string>& payload) {
    if (lua_ == nullptr) {
        return;
    }
    ExecGuard exec(exec_);
    const int base = lua_gettop(lua_);

    lua_rawgeti(lua_, LUA_REGISTRYINDEX, entry.ref);
    if (!lua_isfunction(lua_, -1)) {
        lua_settop(lua_, base);
        return;
    }

    // The listener takes a single event table; the event name rides along in it
    // as `type`. Pushing it as a second argument would shift the table out from
    // under pcall and make every callback fail to call.
    pushEventTable(event, payload);

    if (const auto* context = fetchContext(lua_); context != nullptr && context->runtime != nullptr) {
        context->runtime->resetInstructionBudget();
    }
    if (lua_pcall(lua_, 1, 0, 0) != LUA_OK) {
        const char* message = lua_tostring(lua_, -1);
        recordHandlerError(event, message);
        lua_pop(lua_, 1);
        // Disable the offending listener so a broken callback cannot spam.
        luaL_unref(lua_, LUA_REGISTRYINDEX, entry.ref);
    }
    lua_settop(lua_, base);
    delivered_.fetch_add(1);
}

void LuaEventDispatcher::callGlobalHandler(LuaEvent event,
                                            const std::map<std::string, std::string>& payload) {
    if (lua_ == nullptr) {
        return;
    }
    const char* name = globalHandlerName(event);
    if (name == nullptr) {
        return;
    }

    ExecGuard exec(exec_);
    const int base = lua_gettop(lua_);
    lua_getglobal(lua_, name);
    if (!lua_isfunction(lua_, -1)) {
        lua_settop(lua_, base);
        return;
    }

    pushEventTable(event, payload);
    int argumentCount = 1;
    if (event == LuaEvent::Chat) {
        // GTBot-JS's handler is onChat(player, message): the text is its own
        // argument rather than a field, so a script copied from a reference
        // reads the same way here as it does there.
        static const std::string kNoText;
        const auto text = payload.find("text");
        const std::string& message = text != payload.end() ? text->second : kNoText;
        lua_pushlstring(lua_, message.data(), message.size());
        argumentCount = 2;
    }

    if (const auto* context = fetchContext(lua_); context != nullptr && context->runtime != nullptr) {
        context->runtime->resetInstructionBudget();
    }
    if (lua_pcall(lua_, argumentCount, 0, 0) != LUA_OK) {
        const char* message = lua_tostring(lua_, -1);
        recordHandlerError(event, message);
        lua_pop(lua_, 1);
        // A global is not owned by the dispatcher, so it cannot be disabled the
        // way a throwing listen() callback is: the script defined it and the
        // script decides when it goes away.
    }
    lua_settop(lua_, base);
    delivered_.fetch_add(1);
}

void LuaEventDispatcher::pushEventTable(
    LuaEvent event, const std::map<std::string, std::string>& payload) {
    lua_newtable(lua_);
    for (const auto& [key, value] : payload) {
        lua_pushlstring(lua_, key.data(), key.size());
        lua_pushlstring(lua_, value.data(), value.size());
        lua_settable(lua_, -3);
    }
    lua_pushstring(lua_, toString(event));
    lua_setfield(lua_, -2, "type");
}

void LuaEventDispatcher::recordHandlerError(LuaEvent event, const char* message) {
    const std::string text = message != nullptr ? message : "unknown error";
    {
        std::lock_guard lock(mutex_);
        lastError_ = text;
    }
    errors_.fetch_add(1);
    LUM_WARN(kSubsystem, "script handler error for '%s': %s", toString(event), text.c_str());
}

size_t LuaEventDispatcher::listenerCount(LuaEvent event) const {
    std::lock_guard lock(mutex_);
    const auto it = listeners_.find(event);
    return it == listeners_.end() ? 0 : it->second.size();
}

size_t LuaEventDispatcher::totalListeners() const {
    std::lock_guard lock(mutex_);
    size_t count = 0;
    for (const auto& [event, entries] : listeners_) {
        static_cast<void>(event);
        count += entries.size();
    }
    return count;
}

size_t LuaEventDispatcher::waitingCount() const {
    if (lua_ == nullptr) {
        return 0;
    }
    ExecGuard exec(exec_);
    lua_getglobal(lua_, "__zephyr_waiting");
    const bool waiting = lua_toboolean(lua_, -1) != 0;
    lua_pop(lua_, 1);
    return waiting ? 1 : 0;
}

} // namespace zephyr::scripting
