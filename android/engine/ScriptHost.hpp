#pragma once

// The Android Executor's script engine.
//
// This is the same LuaRuntime, the same bindings and the same sandbox switches
// the desktop client runs. The platform forces two differences:
//
//   * the editor owns one active script, not the desktop's registry of many;
//   * a script bound to a bot is stepped by that bot's session worker, on the
//     same thread that calls Bot::tick(). The bot's model (players, world,
//     pacer, connection) is not safe to touch from two threads, and a Lua
//     script is allowed to call any bot verb. So the worker pumps the script
//     between its own ticks instead of a second thread racing it.
//
// A script bound to no bot has no session to be pumped by, so it gets a small
// thread of its own. That path may only reach the sandboxed utility APIs: the
// context has no bot, no bot manager and no HTTP client.
//
// LuaScript itself serialises every entry into its Lua state with execLock_, so
// stop() may be called from the UI thread while a session worker is inside
// step(); it will wait for that call to return.

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "Core/EventBus.hpp"
#include "Scripting/ScriptContext.hpp"

namespace zephyr::bot {
class Bot;
}
namespace zephyr::game {
class ItemDatabase;
}
namespace zephyr::scripting {
class LuaScript;
}

namespace zephyr::android {

struct ScriptFile {
    std::string name;
    uint64_t size = 0;
    uint64_t modifiedMs = 0;
};

class ScriptHost final {
public:
    static ScriptHost& instance();

    /// The event bus, item catalogue and the scripts directory the file API is
    /// confined to. Called once from nativeInitializeEngine.
    void configure(core::EventBus* bus, const game::ItemDatabase* items, std::string scriptsRoot);

    /// Replaces the active script. A bound script is loaded by its session
    /// worker on the next pump (return 0 means "accepted", the load result is
    /// reported through errorCode()/lastError()). An unbound script is loaded
    /// here and stepped by this host's own thread. Returns 0 or a core error
    /// code for an immediate refusal.
    int run(std::string name, std::string source, bot::Bot* bot, uint32_t botId);

    /// Requests a stop. Safe from the UI thread; waits for an in-flight Lua
    /// call to leave the state. The script keeps its final state for the UI.
    void stop();

    /// Called by FullBotSession's worker every loop. A no-op unless the active
    /// script is bound to that exact Bot.
    void pump(bot::Bot* bot, uint64_t nowMs);

    /// Called by FullBotSession when its worker is about to exit. Stops a
    /// script bound to this bot before the Bot can be destroyed.
    void endSession(bot::Bot* bot);

    [[nodiscard]] bool running() const;
    /// ScriptState as its desktop enum value, or -1 when nothing was loaded.
    [[nodiscard]] int state() const;
    [[nodiscard]] int errorCode() const;
    [[nodiscard]] std::string lastError() const;
    [[nodiscard]] std::string scriptName() const;
    /// "runs=1 listeners=2 events=3 errors=0", the counters the PC toolbar shows.
    [[nodiscard]] std::string stats() const;

    // --- script files -------------------------------------------------------
    // A script name becomes a file name inside scriptsRoot, so it is validated
    // before it is joined to a path. This mirrors LuaManager::validateScriptName.
    static bool validName(std::string_view name, std::string& error);
    [[nodiscard]] std::vector<ScriptFile> files() const;
    bool readFile(const std::string& name, std::string& out) const;
    bool writeFile(const std::string& name, std::string_view source, std::string& error) const;
    bool deleteFile(const std::string& name) const;
    [[nodiscard]] std::string scriptsRoot() const;

private:
    ScriptHost();
    ~ScriptHost();
    ScriptHost(const ScriptHost&) = delete;
    ScriptHost& operator=(const ScriptHost&) = delete;

    void startUnboundTicker();
    void tickUnbound();
    void forward(const core::Event& event);
    [[nodiscard]] std::shared_ptr<scripting::LuaScript> current() const;
    [[nodiscard]] std::string filePath(const std::string& name) const;

    mutable std::mutex mutex_;
    std::shared_ptr<scripting::LuaScript> script_;
    scripting::ScriptContext context_{};
    bot::Bot* bound_ = nullptr;
    bool loadPending_ = false;
    std::thread ticker_;
    /// The thread allowed to enter the script's Lua state. A deferred bus
    /// handler must run on the same thread that steps the script, or a bot
    /// callback could touch a Bot another thread is ticking.
    std::thread::id ownerThread_{};
    std::atomic<bool> ticking_{false};
    std::atomic<int> lastErrorCode_{0};
    std::string lastError_;
    std::string scriptName_;
    core::EventBus* bus_ = nullptr;
    const game::ItemDatabase* items_ = nullptr;
    std::string scriptsRoot_;
};
} // namespace zephyr::android
