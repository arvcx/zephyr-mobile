#pragma once

// A loaded Lua script.

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "Core/Error.hpp"
#include "Scripting/LuaEvents.hpp"
#include "Scripting/LuaRuntime.hpp"
#include "Scripting/ScriptContext.hpp"

namespace zephyr::scripting {

enum class ScriptState : uint8_t {
    Loaded = 0,
    Running,
    Stopped,
    Error,
};

const char* toString(ScriptState state) noexcept;

struct ScriptInfo {
    std::string name;
    std::string path;
    std::string source;
    std::string description;
    std::string arguments;
    ScriptState state = ScriptState::Loaded;
    std::string lastError;
    uint64_t startedAtMs = 0;
    uint64_t runs = 0;
    uint64_t listeners = 0;
    uint64_t eventsDelivered = 0;
    uint64_t errors = 0;
};

class LuaScript {
public:
    LuaScript(std::string name, std::string source, ScriptRuntimeConfig config);
    ~LuaScript();

    LuaScript(const LuaScript&) = delete;
    LuaScript& operator=(const LuaScript&) = delete;

    /// Creates the state, installs the bindings and evaluates the chunk.
    Status load(ScriptContext context, std::optional<std::string_view> source = std::nullopt);
    Status validateSource(std::string_view source);
    /// Reloads from the stored source.
    Status reload(ScriptContext context);
    /// Evaluates the chunk again on the existing state.
    Status run();
    void stop();

    /// Resumes a script that is suspended inside sleep() once its delay has
    /// passed. Called from the manager tick; a no-op for running scripts.
    void step(uint64_t nowMs);

    [[nodiscard]] ScriptInfo info() const;
    [[nodiscard]] const std::string& name() const noexcept { return info_.name; }
    [[nodiscard]] ScriptState state() const noexcept { return info_.state; }
    [[nodiscard]] LuaRuntime* runtime() const noexcept { return runtime_.get(); }
    [[nodiscard]] LuaEventDispatcher* events() const noexcept { return events_.get(); }
    [[nodiscard]] ScriptContext* context() noexcept { return &context_; }
    [[nodiscard]] const ScriptContext* context() const noexcept { return &context_; }
    [[nodiscard]] uint32_t botId() const noexcept { return context_.botId; }
    void setBotId(uint32_t botId) noexcept { context_.botId = botId; }

    void setSource(std::string source) { info_.source = std::move(source); }
    void setDescription(std::string description) { info_.description = std::move(description); }
    /// The file this script was loaded from, or empty for one created from a
    /// buffer in the editor. Hot reload and `reloadScript` both need this, and
    /// an unset path is why neither used to work.
    void setPath(std::string path) { info_.path = std::move(path); }
    void setArguments(std::string arguments) { info_.arguments = std::move(arguments); }
    void setRuntimeConfig(const ScriptRuntimeConfig& config);

    /// Interrupts a running script (used by Stop and by the timeout watchdog).
    void interrupt(std::string reason);

private:
    void resetState();

    /// Sets the state from what the script left behind: Running while it is
    /// suspended in sleep(), has an event handler, or has a live timer; Stopped
    /// once its chunk has returned and it has none of those. Call it with the
    /// execution lock held (it reads the Lua state).
    void refreshFinishedState();

    ScriptInfo info_;
    /// Serialises entry into this script's Lua state. The bus delivers events
    /// on whatever thread published them while the manager tick resumes the
    /// script on the main thread, and a lua_State cannot be entered by both.
    /// Declared before the runtime and the dispatcher so it outlives them: the
    /// lock has to still be alive while the state is closed.
    mutable std::recursive_mutex execLock_;
    std::unique_ptr<LuaRuntime> runtime_;
    std::unique_ptr<LuaEventDispatcher> events_;
    ScriptContext context_{};
    ScriptRuntimeConfig config_;
    std::atomic<bool> running_{false};
    mutable std::mutex mutex_;
};

using LuaScriptPtr = std::shared_ptr<LuaScript>;

} // namespace zephyr::scripting
