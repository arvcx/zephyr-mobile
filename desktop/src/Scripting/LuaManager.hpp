#pragma once

// Script manager.
//
// Owns the script registry, bridges engine events into Lua listeners and drives
// the per script tick (which is also how sleep() wakes a suspended script).

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Bot/BotManager.hpp"
#include "Core/Config.hpp"
#include "Core/Error.hpp"
#include "Core/EventBus.hpp"
#include "Core/Storage.hpp"
#include "Core/TaskManager.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "Network/HttpClient.hpp"
#include "Scripting/LuaEvents.hpp"
#include "Scripting/LuaScript.hpp"

namespace zephyr::scripting {

struct ScriptRuntimeConfig;

class LuaManager {
public:
    LuaManager(core::EventBus* bus, core::Config* config, core::TaskManager* tasks,
               net::HttpClient* http, bot::BotManager* bots, core::Storage* storage);
    ~LuaManager();

    LuaManager(const LuaManager&) = delete;
    LuaManager& operator=(const LuaManager&) = delete;

    /// The item catalogue `getInfo`/`getInfos` read. Passed in rather than taken
    /// from BotManager, which keeps it private: scripting is not a bot concern,
    /// and a harness with no bots still wants item lookup.
    void setItemDatabase(const game::ItemDatabase* items) noexcept { items_ = items; }

    /// Registers a script from source text.
    ///
    /// `description` and `sourcePath` are separate because they used to be one
    /// parameter: loadScript passed the file path as the description, so
    /// `info().path` was empty for every script read from disk. Both hot reload
    /// and reloadScript look at `info().path`, so both were silently re-running
    /// the in-memory source and never picking up an edit.
    Result<LuaScriptPtr> registerScript(std::string name, std::string source,
                                        std::string description = {},
                                        std::string sourcePath = {});
    /// Loads a script from the storage scripts directory.
    Result<LuaScriptPtr> loadScript(const std::string& fileName);
    /// Reloads the registered script from disk.
    Status reloadScript(const std::string& name);
    /// Enables or disables reloading a running script when its file changes on
    /// disk (PRD2 F-44). Off by default: silently restarting a script a user is
    /// watching is surprising, and a broken edit should stop the script rather
    /// than restart it in a loop.
    void setHotReload(bool enabled) { hotReload_ = enabled; }
    [[nodiscard]] bool hotReload() const { return hotReload_; }
    /// How many times a running script has been reloaded from disk.
    [[nodiscard]] uint64_t hotReloads() const { return hotReloads_.load(); }
    core::Status removeScript(const std::string& name);
    core::Status duplicateScript(const std::string& name, const std::string& newName);

    /// PRD E-5: is `name` usable as a script file name?
    ///
    /// A script name is joined to scripts/ and used as a path, so it has to be a
    /// plain file stem. Public because the UI has to disable its Create button
    /// and explain *why* (PRD E-13/G-9), and re-deriving the rules in the panel
    /// would be how they drift apart. Every entry point calls this too, so a
    /// script, a command or a Lua binding cannot get past it.
    [[nodiscard]] static core::Status validateScriptName(std::string_view name);
    Status saveScript(const std::string& name, const std::string& source);

    /// Runs (or restarts) a script, optionally bound to a bot.
    Status run(const std::string& name, uint32_t botId = 0,
               std::optional<std::string_view> source = std::nullopt);
    Status stop(const std::string& name);
    Status stopAll();
    Status interrupt(const std::string& name, std::string reason);

    /// Binds a running script to a bot without restarting it.
    Status bindBot(const std::string& name, uint32_t botId);

    [[nodiscard]] LuaScript* find(const std::string& name);
    [[nodiscard]] std::vector<LuaScript*> all();
    [[nodiscard]] std::vector<ScriptInfo> infos() const;
    [[nodiscard]] size_t count() const;
    [[nodiscard]] size_t runningCount();
    [[nodiscard]] core::JsonValue toJson() const;

    /// Reads the runtime configuration out of the application config.
    void applyConfig(const core::Config& config);
    [[nodiscard]] ScriptRuntimeConfig runtimeConfig();

    /// Advances every script one step: resumes sleeps, fires the tick event and
    /// enforces the wall clock budget. Called from the UI frame.
    void tick(uint64_t nowMs);

    /// Scripts and their files, mirrored from the storage tree.
    Status scanScriptsDirectory();
    [[nodiscard]] const std::string& scriptsDirectory() const noexcept { return scriptsDir_; }
    /// Overrides where scripts are read and written. The default is
    /// `<exeDir>/scripts` (portable layout); a caller that owns a different root
    /// — a test, or a build that pins the folder — sets it here.
    void setScriptsDirectory(std::string directory) { scriptsDir_ = std::move(directory); }

    /// Subscribes this manager to the engine event bus.
    void attachToBus();

    /// Translates a bus event into the payload a script sees. Returns false when
    /// the event is not one scripts handle, or when its dynamic type does not
    /// match the tag: the bot payloads are the typed structs from
    /// Bot/BotEvents.hpp and do not share a layout with the same-tagged structs
    /// in Core/EventBus.hpp, so they are reached by dynamic_cast and never
    /// reinterpreted. Split out of forwardEvent so it is testable without a
    /// running script.
    static bool buildPayload(const core::Event& event, LuaEvent& targetOut,
                             std::map<std::string, std::string>& payload, uint32_t& botIdOut);

private:
    void forwardEvent(const core::Event& event);
    [[nodiscard]] ScriptContext buildContext(LuaScript& script);
    void emitToScript(LuaScript& script, LuaEvent event,
                      const std::map<std::string, std::string>& payload);

    core::EventBus* bus_ = nullptr;
    core::Config* config_ = nullptr;
    core::TaskManager* tasks_ = nullptr;
    net::HttpClient* http_ = nullptr;
    bot::BotManager* bots_ = nullptr;
    const game::ItemDatabase* items_ = nullptr;
    std::string scriptsDir_;

    mutable std::mutex mutex_;
    std::map<std::string, LuaScriptPtr> scripts_;
    std::vector<core::EventBus::Subscription> subscriptions_;
    ScriptRuntimeConfig runtimeConfig_{};
    std::atomic<uint64_t> ticks_{0};
    std::atomic<uint64_t> hotReloads_{0};
    bool hotReload_ = false;
    size_t nextScript_ = 0;
    /// Source file mtime per script, so a change is noticed exactly once.
    std::map<std::string, uint64_t> scriptMtimes_;
    /// Reloads running scripts whose file changed. Called from tick().
    void checkHotReload();
};

} // namespace zephyr::scripting
