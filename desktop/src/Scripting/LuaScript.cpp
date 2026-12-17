#include "Scripting/LuaScript.hpp"

#include "Core/Logger.hpp"
#include "Scripting/Bindings/BotAPI.hpp"
#include "Scripting/Bindings/ClassAPI.hpp"
#include "Scripting/Bindings/EventAPI.hpp"
#include "Scripting/Bindings/HttpAPI.hpp"
#include "Scripting/Bindings/InventoryAPI.hpp"
#include "Scripting/Bindings/LuciferCompat.hpp"
#include "Scripting/Bindings/PacketAPI.hpp"
#include "Scripting/Bindings/PlayerAPI.hpp"
#include "Scripting/Bindings/UtilAPI.hpp"
#include "Scripting/Bindings/WorldAPI.hpp"

namespace zephyr::scripting {

namespace {
constexpr const char* kSubsystem = "scripting.script";
}

const char* toString(ScriptState state) noexcept {
    switch (state) {
    case ScriptState::Loaded: return "loaded";
    case ScriptState::Running: return "running";
    case ScriptState::Stopped: return "stopped";
    case ScriptState::Error: return "error";
    }
    return "unknown";
}

LuaScript::LuaScript(std::string name, std::string source, ScriptRuntimeConfig config)
    : config_(std::move(config)) {
    info_.name = std::move(name);
    info_.source = std::move(source);
}

LuaScript::~LuaScript() {
    // Closing the state is as much a visit to it as running a chunk is, so the
    // lock covers it too.
    std::lock_guard<std::recursive_mutex> exec(execLock_);
    resetState();
}

void LuaScript::setRuntimeConfig(const ScriptRuntimeConfig& config) {
    std::lock_guard lock(mutex_);
    std::lock_guard<std::recursive_mutex> exec(execLock_);
    config_ = config;
    if (runtime_ != nullptr) {
        runtime_->setConfig(config);
    }
}

void LuaScript::resetState() {
    if (events_ != nullptr) {
        events_->clearAll();
        events_.reset();
    }
    runtime_.reset();
}

Status LuaScript::validateSource(std::string_view source) {
    std::lock_guard lock(mutex_);
    LuaRuntime checker(config_);
    const auto result = checker.validateSource(source, info_.name);
    if (!result.isOk()) {
        info_.lastError = result.error().toString();
        ++info_.errors;
    }
    return result;
}

Status LuaScript::load(ScriptContext context, std::optional<std::string_view> source) {
    std::lock_guard lock(mutex_);
    // Everything below runs script code or touches the state: hold the
    // execution lock for the whole load, not only around the chunk.
    std::lock_guard<std::recursive_mutex> exec(execLock_);
    resetState();

    runtime_ = std::make_unique<LuaRuntime>(config_);
    if (runtime_->state() == nullptr) {
        info_.state = ScriptState::Error;
        info_.lastError = "cannot create a Lua state";
        return Error(ErrorCode::LUA_RUNTIME_ERROR, info_.lastError);
    }

    context_ = context;
    context_.runtime = runtime_.get();
    context_.events = nullptr;
    context_.scriptName = info_.name;
    events_ = std::make_unique<LuaEventDispatcher>(runtime_->state(), &execLock_);
    context_.events = events_.get();

    storeContext(runtime_->state(), &context_);
    installUtilApi(runtime_->state());
    installBotApi(runtime_->state());
    installWorldApi(runtime_->state());
    installPlayerApi(runtime_->state());
    installInventoryApi(runtime_->state());
    installPacketApi(runtime_->state());
    installHttpApi(runtime_->state());
    installEventApi(runtime_->state());
    installClassApi(runtime_->state());
    // Last, so every alias forwards to a real binding and a name the engine
    // already owns is never replaced.
    installLuciferCompat(runtime_->state());

    // runCooperative starts the chunk inside a coroutine, so sleep() suspends
    // the script instead of blocking the engine thread.
    Result<std::string> result = runtime_->runCooperative(
        std::string(source.value_or(info_.source)), info_.name);
    if (result.hasError()) {
        info_.state = ScriptState::Error;
        info_.lastError = result.error().toString();
        ++info_.errors;
        LUM_ERROR(kSubsystem, "script '%s' failed: %s", info_.name.c_str(), info_.lastError.c_str());
        return result.error();
    }

    info_.state = ScriptState::Running;
    info_.startedAtMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    ++info_.runs;
    info_.lastError.clear();
    running_.store(true);
    // A chunk that returned straight away (an importer, a one-off setup) is
    // finished, not running: the state follows what is actually left to do.
    refreshFinishedState();
    LUM_INFO(kSubsystem, "script '%s' is %s", info_.name.c_str(), toString(info_.state));
    return Status::ok();
}

Status LuaScript::reload(ScriptContext context) { return load(context); }

Status LuaScript::run() {
    LuaRuntime* runtime = runtime_.get();
    if (runtime == nullptr) {
        return Error(ErrorCode::LUA_SCRIPT_NOT_FOUND, "script has no runtime");
    }
    std::unique_lock<std::recursive_mutex> exec(execLock_);
    Result<std::string> result = runtime->runCooperative(info_.source, info_.name);
    if (result.hasError()) {
        exec.unlock();
        std::lock_guard lock(mutex_);
        info_.state = ScriptState::Error;
        info_.lastError = result.error().toString();
        ++info_.errors;
        return result.error();
    }
    refreshFinishedState();
    exec.unlock();
    std::lock_guard lock(mutex_);
    ++info_.runs;
    return Status::ok();
}

void LuaScript::step(uint64_t now) {
    if (!running_.load()) return;
    LuaRuntime* runtime = runtime_.get();
    if (runtime == nullptr) {
        return;
    }
    // Sets the state from what is left to do and reports the finish once. Called
    // on both exits below: a script held alive by a timer alone has nothing to
    // resume, so waiting for a resume would leave it "running" forever.
    const auto settle = [this]() {
        std::lock_guard<std::recursive_mutex> refresh(execLock_);
        const bool wasRunning = info_.state == ScriptState::Running;
        refreshFinishedState();
        if (wasRunning && info_.state == ScriptState::Stopped) {
            LUM_INFO(kSubsystem, "script '%s' finished", info_.name.c_str());
        }
    };
    // after()/every() timers run every frame, independent of sleep(). They are
    // how a script does work between an event and its next yield.
    {
        std::unique_lock<std::recursive_mutex> exec(execLock_);
        Result<std::string> timerResult = runtime->runDueTimers(now);
        exec.unlock();
        if (timerResult.hasError()) {
            std::lock_guard lock(mutex_);
            info_.state = ScriptState::Error;
            info_.lastError = timerResult.error().toString();
            ++info_.errors;
            running_.store(false);
            LUM_ERROR(kSubsystem, "script '%s' timer failed: %s", info_.name.c_str(),
                      info_.lastError.c_str());
            return;
        }
    }
    if (!runtime->readyToResume(now)) {
        settle();
        return;
    }
    std::unique_lock<std::recursive_mutex> exec(execLock_);
    Result<std::string> result = runtime->resumeCooperative(now);
    exec.unlock();
    if (result.hasError()) {
        std::lock_guard lock(mutex_);
        info_.state = ScriptState::Error;
        info_.lastError = result.error().toString();
        ++info_.errors;
        running_.store(false);
        LUM_ERROR(kSubsystem, "script '%s' failed: %s", info_.name.c_str(),
                  info_.lastError.c_str());
        return;
    }
    settle();
}

void LuaScript::refreshFinishedState() {
    std::lock_guard<std::recursive_mutex> exec(execLock_);
    const bool active =
        runtime_ != nullptr &&
        (runtime_->suspended() || (events_ != nullptr && events_->hasAnyHandler()) ||
         runtime_->hasPendingTimers());
    // Written without mutex_, like the lock-free state() reader: one enum byte,
    // and the Lua reads above are what needed the execution lock.
    info_.state = active ? ScriptState::Running : ScriptState::Stopped;
    if (!active) {
        running_.store(false);
    }
}

void LuaScript::stop() {
    std::lock_guard lock(mutex_);
    std::lock_guard<std::recursive_mutex> exec(execLock_);
    if (events_ != nullptr) events_->clearAll();
    if (runtime_ != nullptr) {
        runtime_->abandonCooperative();
        runtime_->clearTimers();
    }
    running_.store(false);
    info_.state = ScriptState::Stopped;
}

void LuaScript::interrupt(std::string reason) {
    std::lock_guard<std::recursive_mutex> exec(execLock_);
    if (runtime_ != nullptr) {
        runtime_->interrupt(std::move(reason));
    }
}

ScriptInfo LuaScript::info() const {
    ScriptInfo copy;
    {
        std::lock_guard lock(mutex_);
        copy = info_;
    }
    std::lock_guard<std::recursive_mutex> exec(execLock_);
    if (events_ != nullptr) {
        copy.listeners = events_->totalListeners();
        copy.eventsDelivered = events_->deliveredCount();
        copy.errors += events_->errorCount();
    }
    return copy;
}

} // namespace zephyr::scripting
