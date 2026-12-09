#pragma once

// Lua event dispatcher.
//
//   listen("packet", function(event) ... end)
//   emit("world_enter", { world = "FARM" })
//
// Listeners are stored as registry references, so a script can be reloaded
// without leaking callbacks. Every callback runs through pcall: a throwing
// listener is reported and disabled, never propagated into the engine.

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "Core/Error.hpp"

struct lua_State;

namespace zephyr::scripting {

enum class LuaEvent : uint16_t {
    Packet = 0,
    WorldEnter,
    WorldLeave,
    BotConnect,
    BotDisconnect,
    Console,
    Tick,
    PlayerJoin,
    PlayerLeave,
    Chat,
    TileChange,
    Dialog,
    Count,
};

const char* toString(LuaEvent event) noexcept;
/// Maps a script facing name to an event. Returns false for unknown names.
///
/// Both spellings are accepted: the engine's own (`world_enter`, `chat`) and
/// the GTBot-JS/PRD one (`onWorldJoin`, `onChat`), so a script written against
/// the other contract still subscribes to the right event. `toString` always
/// reports the engine spelling, which is also what `listeners()` returns.
bool parseLuaEvent(std::string_view name, LuaEvent& out);
/// The global function a script may define instead of calling listen():
/// `function onWorldJoin(world)`. Null for events with no such name (tick).
const char* globalHandlerName(LuaEvent event) noexcept;

/// One C++ side listener: receives the raw payload for a script.
using NativeListener = std::function<void(const std::map<std::string, std::string>& payload)>;

class LuaEventDispatcher {
public:
    /// `executionLock` serialises every entry into the Lua state. The bus
    /// delivers events on whatever thread published them (the bot's network
    /// thread, typically) while the manager tick resumes the script on the main
    /// thread, and a lua_State cannot be entered from two threads at once.
    /// Recursive because a listener is allowed to reach back into the engine —
    /// logging from inside one publishes a console event on the same thread.
    /// A dispatcher built without one (a test driving it directly) is left to
    /// its caller, exactly as it was before the lock existed.
    LuaEventDispatcher(::lua_State* lua, std::recursive_mutex* executionLock = nullptr)
        : lua_(lua), exec_(executionLock) {}
    ~LuaEventDispatcher();

    LuaEventDispatcher(const LuaEventDispatcher&) = delete;
    LuaEventDispatcher& operator=(const LuaEventDispatcher&) = delete;

    /// Registers a Lua callback. `thread` is the state the binding is running
    /// on (a script body runs inside a coroutine, not on the main state) and
    /// `stackIndex` is relative to it.
    void listen(LuaEvent event, lua_State* thread, int stackIndex);
    /// Removes every listener of an event.
    void clear(LuaEvent event);
    void clearAll();

    /// Registers a C++ listener that receives the same payload.
    void listenNative(LuaEvent event, NativeListener listener);
    void clearNative(LuaEvent event);

    /// Calls every listener. Errors are logged and the listener is dropped.
    void emit(LuaEvent event, const std::map<std::string, std::string>& payload);
    void emit(LuaEvent event, const std::string& key, const std::string& value);

    /// True when the script defined the global handler for this event
    /// (`function onChat(...)`), so a script that never calls listen() still
    /// receives it.
    bool hasGlobalHandler(LuaEvent event);
    /// True when the script has any reason to be run again: a listener of any
    /// event, or a global handler for one. A chunk that returns with one of
    /// these is waiting, not finished.
    [[nodiscard]] bool hasAnyHandler();

    [[nodiscard]] size_t listenerCount(LuaEvent event) const;
    [[nodiscard]] size_t totalListeners() const;
    [[nodiscard]] uint64_t deliveredCount() const noexcept { return delivered_.load(); }
    [[nodiscard]] uint64_t errorCount() const noexcept { return errors_.load(); }
    [[nodiscard]] const std::string& lastError() const noexcept { return lastError_; }

    /// Callbacks currently suspended inside sleep(); resumed by the manager.
    [[nodiscard]] size_t waitingCount() const;

private:
    struct Entry {
        int ref = 0;
    };

    /// Takes the execution lock for the duration of a call into Lua. A no-op
    /// when the dispatcher was built without one.
    class ExecGuard {
    public:
        explicit ExecGuard(std::recursive_mutex* lock) : lock_(lock) {
            if (lock_ != nullptr) {
                lock_->lock();
            }
        }
        ~ExecGuard() {
            if (lock_ != nullptr) {
                lock_->unlock();
            }
        }
        ExecGuard(const ExecGuard&) = delete;
        ExecGuard& operator=(const ExecGuard&) = delete;

    private:
        std::recursive_mutex* lock_;
    };

    void callListener(LuaEvent event, const Entry& entry,
                      const std::map<std::string, std::string>& payload);
    /// Invokes the script's global `on*` handler, if it defined one.
    void callGlobalHandler(LuaEvent event, const std::map<std::string, std::string>& payload);
    /// Pushes the payload as the event table every handler receives, with the
    /// event name in it as `type`.
    void pushEventTable(LuaEvent event, const std::map<std::string, std::string>& payload);
    /// Records a handler failure. Used by both dispatch paths; never throws.
    void recordHandlerError(LuaEvent event, const char* message);

    ::lua_State* lua_ = nullptr;
    std::recursive_mutex* exec_ = nullptr;
    mutable std::mutex mutex_;
    std::map<LuaEvent, std::vector<Entry>> listeners_;
    std::map<LuaEvent, std::vector<NativeListener>> native_;
    std::atomic<uint64_t> delivered_{0};
    std::atomic<uint64_t> errors_{0};
    std::string lastError_;
};

} // namespace zephyr::scripting
