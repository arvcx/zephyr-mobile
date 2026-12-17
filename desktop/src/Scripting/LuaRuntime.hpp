#pragma once

// Embedded Lua runtime.
//
// One lua_State per script keeps error isolation tight: a script that throws
// cannot corrupt another script or the engine. The environment is pruned to the
// libraries Zephyr explicitly re-exposes (see installSandbox), and a debug
// hook enforces an instruction budget so a runaway loop cannot hang a thread.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.hpp"

struct lua_State;

namespace zephyr::scripting {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

struct ScriptRuntimeConfig {
    uint64_t instructionBudget = 2000000;   ///< 0 disables the hook
    size_t memoryLimitKb = 64 * 1024;      ///< 0 disables the allocator limit
    bool allowFileIo = true;
    bool allowHttp = true;
    bool allowOsInfo = true;
    std::string scriptRoot;                ///< path boundary for the file API
};

class LuaRuntime {
public:
    Status validateSource(std::string_view source, const std::string& name);
    explicit LuaRuntime(ScriptRuntimeConfig config = {});
    ~LuaRuntime();

    LuaRuntime(const LuaRuntime&) = delete;
    LuaRuntime& operator=(const LuaRuntime&) = delete;

    [[nodiscard]] lua_State* state() const noexcept { return state_; }
    [[nodiscard]] const ScriptRuntimeConfig& config() const noexcept { return config_; }
    void setConfig(const ScriptRuntimeConfig& config);

    /// Loads and executes a chunk. Returns the error text on failure.
    Result<std::string> run(std::string_view source, std::string_view chunkName = "chunk");

    /// Loads a chunk and starts it inside a coroutine, so sleep() hands control
    /// back to the engine instead of blocking a thread. The chunk stays
    /// suspended until resumeCooperative() is called with a late enough clock.
    Result<std::string> runCooperative(std::string_view source,
                                       std::string_view chunkName = "chunk");

    /// True while the cooperative chunk is suspended inside sleep().
    [[nodiscard]] bool suspended() const noexcept { return suspended_; }
    /// True when any after()/every() timer is still live. A timer is work the
    /// script has queued, so it keeps the script running after its chunk returns.
    /// Touches the Lua registry: hold the execution lock when calling it.
    [[nodiscard]] bool hasPendingTimers() const;

    /// The clock value at which the suspended chunk asked to be resumed.
    [[nodiscard]] uint64_t wakeAtMs() const noexcept { return wakeAtMs_; }
    /// True when a suspended chunk is due to continue at `nowMs`.
    [[nodiscard]] bool readyToResume(uint64_t nowMs) const noexcept {
        return suspended_ && nowMs >= wakeAtMs_;
    }
    /// Resumes a suspended chunk. A no-op when nothing is suspended.
    Result<std::string> resumeCooperative(uint64_t nowMs);
    /// Throws away a suspended chunk, used by stop, reload and teardown.
    void abandonCooperative();
    void clearTimers();
    void resetInstructionBudget();
    [[nodiscard]] uint64_t countInstructions(::lua_State* target, uint64_t count);
    [[nodiscard]] bool shouldYieldSlice(::lua_State* target);
    /// The thread the cooperative chunk runs in, so sleep() can tell whether it
    /// is allowed to yield.
    [[nodiscard]] lua_State* cooperativeThread() const noexcept { return cooperative_; }

    /// Calls a global function with `argumentCount` arguments already pushed.
    Result<std::string> call(std::string_view functionName, int argumentCount);

    /// Runs any after()/every() timers whose deadline has passed at `nowMs`,
    /// calling each stored function. Called once per frame from LuaScript::step,
    /// on the script's own thread. Returns the first callback error, if any.
    Result<std::string> runDueTimers(uint64_t nowMs);

    /// Triggers the instruction budget error, aborting the running chunk.
    void interrupt(std::string reason);
    [[nodiscard]] bool interrupted() const noexcept { return interrupted_.load(); }
    void clearInterrupt() noexcept {
        interrupted_.store(false);
        applyHook(state_);
        applyHook(cooperative_);
    }

    /// Pushes a value from JSON-ish C++ structures (used by the bindings).
    void pushString(std::string_view value);
    void pushInteger(int64_t value);
    void pushBoolean(bool value);
    void pushNil();
    /// Pushes a string -> string map as a table.
    void pushStringMap(const std::vector<std::pair<std::string, std::string>>& entries);

    [[nodiscard]] std::string toString(int stackIndex) const;
    [[nodiscard]] int64_t toInteger(int stackIndex, int64_t fallback = 0) const;
    [[nodiscard]] bool toBoolean(int stackIndex, bool fallback = false) const;

    /// The last error text produced by a protected call.
    [[nodiscard]] const std::string& lastError() const noexcept { return lastError_; }

    [[nodiscard]] std::string traceback() const;

    /// Registry table holding C++ object pointers keyed by userdata.
    [[nodiscard]] int registryIndex() const;

private:
    void installSandbox();
    void installStdlib();
    /// The instruction hook is per thread, so every coroutine needs its own.
    void applyHook(lua_State* target);
    void beginCooperativeSlice();
    /// Mirrors the suspension state into __zephyr_waiting for the dispatcher.
    void publishWaitingFlag();
    /// Drops the cooperative thread and clears the suspension bookkeeping.
    void releaseCooperative();

    lua_State* state_ = nullptr;
    struct MemoryBudget { size_t used = 0; size_t limit = 0; };
    // Lua's allocator uses separate live-byte accounting and a fixed configured cap.
    MemoryBudget memoryBudget_;
    static void* reallocate(void* userdata, void* pointer, size_t oldSize, size_t newSize);
    lua_State* cooperative_ = nullptr;
    bool suspended_ = false;
    bool yieldedForSlice_ = false;
    uint64_t cooperativeInstructions_ = 0;
    std::chrono::steady_clock::time_point sliceDeadline_{};
    uint64_t wakeAtMs_ = 0;
    ScriptRuntimeConfig config_;
    std::string lastError_;
    std::string interruptReason_;
    std::atomic<bool> interrupted_{false};
    std::mutex mutex_;
};

} // namespace zephyr::scripting
