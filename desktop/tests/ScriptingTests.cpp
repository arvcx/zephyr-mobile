// Scripting layer: Lua runtime, cooperative sleep, event dispatch, commands.

#include "Commands/CommandRegistry.hpp"
#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/BotEvents.hpp"
#include "Bot/BotManager.hpp"
#include "Core/AppContext.hpp"
#include "Game/Net/GrowtopiaLogin.hpp"
#include "Core/Config.hpp"
#include "Core/EventBus.hpp"
#include "Core/Json.hpp"
#include "Core/Logger.hpp"
#include "Core/Storage.hpp"
#include "Game/World/World.hpp"
#include "Scripting/LuaManager.hpp"
#include "Scripting/LuaRuntime.hpp"
#include "Scripting/LuaScript.hpp"
#include "TestHarness.hpp"
#include "WorldBuilder.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

extern "C" {
#include <lua.h>
}

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#ifndef _WIN32
#include <unistd.h>
#else
#include <process.h>
#define getpid _getpid
#endif

using namespace zephyr;
using namespace zephyr::scripting;
using zephyr::testing::WorldBuilder;

namespace {

uint64_t steadyNowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

class TempDir {
public:
    explicit TempDir(const std::string& name) {
        path_ = std::filesystem::temp_directory_path() /
                ("zephyr-scripting-" + name + '-' + std::to_string(::getpid()));
        std::filesystem::remove_all(path_);
        std::filesystem::create_directories(path_);
    }

    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    [[nodiscard]] std::string path() const { return path_.string(); }

private:
    std::filesystem::path path_;
};

} // namespace

LUM_TEST(LuaRuntime, runsChunksAndReportsErrors) {
    LuaRuntime runtime;
    LUM_CHECK(runtime.state() != nullptr);

    LUM_CHECK(!runtime.run("return 1 + 1", "ok").hasError());
    LUM_CHECK(runtime.lastError().empty());

    const Result<std::string> syntax = runtime.run("this is not lua", "broken");
    LUM_CHECK(syntax.hasError());
    LUM_CHECK(syntax.error().code() == core::ErrorCode::LUA_SYNTAX_ERROR);
    LUM_CHECK(!runtime.lastError().empty());

    const Result<std::string> runtimeError = runtime.run("error('boom')", "throws");
    LUM_CHECK(runtimeError.hasError());
    LUM_CHECK(runtimeError.error().code() == core::ErrorCode::LUA_RUNTIME_ERROR);
    LUM_CHECK(runtime.lastError().find("boom") != std::string::npos);

    // A failed chunk must not poison the state.
    LUM_CHECK(!runtime.run("x = 5", "after").hasError());
}

LUM_TEST(LuaRuntime, tagsPrintAndLogWithTheCurrentBotBinding) {
    bot::BotManager bots(nullptr, nullptr, nullptr);
    const auto first = bots.create(bot::BotConfig{.name = "first"});
    const auto second = bots.create(bot::BotConfig{.name = "second"});
    LUM_CHECK(first.hasValue() && second.hasValue());
    if (!first.hasValue() || !second.hasValue()) return;

    auto& logger = core::Logger::instance();
    auto records = std::make_shared<std::vector<core::LogRecord>>();
    logger.addSink(std::make_shared<core::CallbackLogSink>([records](const core::LogRecord& record) {
        if (record.subsystem == "script" && record.message.starts_with("log-attribution: ")) {
            records->push_back(record);
        }
    }));

    LuaRuntime runtime;
    ScriptContext context;
    context.scriptName = "log-attribution";
    context.bots = &bots;
    context.botId = first.value();
    storeContext(runtime.state(), &context);
    installUtilApi(runtime.state());
    LUM_CHECK(!runtime.run("print('first', 123, true)", "bound-print").hasError());
    context.botId = second.value();
    LUM_CHECK(!runtime.run("log('warn', 'second message')", "rebound-log").hasError());
    context.botId = 0;
    LUM_CHECK(!runtime.run("print(42)", "unbound-print").hasError());
    logger.flush();
    logger.removeSink("ui");

    LUM_CHECK_EQ(records->size(), size_t{3});
    if (records->size() != 3) return;
    LUM_CHECK_EQ((*records)[0].botId, first.value());
    LUM_CHECK_EQ((*records)[0].botName, "first");
    LUM_CHECK_EQ((*records)[0].message, "log-attribution: first\t123\ttrue");
    LUM_CHECK_EQ((*records)[1].botId, second.value());
    LUM_CHECK_EQ((*records)[1].botName, "second");
    LUM_CHECK((*records)[1].level == core::LogLevel::Warn);
    LUM_CHECK_EQ((*records)[1].message, "log-attribution: second message");
    LUM_CHECK_EQ((*records)[2].botId, 0u);
    LUM_CHECK((*records)[2].botName.empty());
    LUM_CHECK_EQ((*records)[2].message, "log-attribution: 42");
}

LUM_TEST(LuaRuntime, suggestsCloseGlobalNamesOnlyForNilGlobalErrors) {
    LuaRuntime runtime;

    const Result<std::string> typo = runtime.run("pritn('hello')", "typo");
    LUM_CHECK(typo.hasError());
    LUM_CHECK(runtime.lastError().find("Did you mean print?") != std::string::npos);

    const Result<std::string> unrelated = runtime.run("error('boom')", "unrelated");
    LUM_CHECK(unrelated.hasError());
    LUM_CHECK(runtime.lastError().find("boom") != std::string::npos);
    LUM_CHECK(runtime.lastError().find("Did you mean") == std::string::npos);
}

LUM_TEST(LuaRuntime, callsGlobalFunctions) {
    LuaRuntime runtime;
    // call() discards results, so the function stashes its answer in a global.
    LUM_CHECK(!runtime.run("function add(a, b) sum = a + b end", "defs").hasError());

    runtime.pushInteger(20);
    runtime.pushInteger(22);
    const Result<std::string> called = runtime.call("add", 2);
    LUM_CHECK(!called.hasError());
    lua_getglobal(runtime.state(), "sum");
    LUM_CHECK_EQ(runtime.toInteger(-1), int64_t{42});
    lua_pop(runtime.state(), 1);

    const Result<std::string> missing = runtime.call("nope", 0);
    LUM_CHECK(missing.hasError());
    LUM_CHECK(missing.error().code() == core::ErrorCode::LUA_MODULE_ERROR);
}

LUM_TEST(LuaRuntime, sandboxRemovesDangerousGlobals) {
    LuaRuntime runtime;
    LUM_CHECK(!runtime.run(R"(
        removed = io or os or package or loadstring or dofile or setmetatable
        kept = type(string) == "table" and type(table) == "table" and type(math) == "table"
    )", "sandbox").hasError());

    lua_State* lua = runtime.state();
    lua_getglobal(lua, "removed");
    LUM_CHECK(lua_isnil(lua, -1));
    lua_getglobal(lua, "kept");
    LUM_CHECK(lua_toboolean(lua, -1) != 0);
    lua_pop(lua, 2);

    // A script cannot reach the loader either.
    LUM_CHECK(runtime.run("load('return 1')", "load attempt").hasError());
}

LUM_TEST(LuaRuntime, enforcesInstructionBudget) {
    ScriptRuntimeConfig config;
    config.instructionBudget = 50000;
    LuaRuntime runtime(config);

    const auto start = std::chrono::steady_clock::now();
    const Result<std::string> result = runtime.run("while true do end", "spin");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    LUM_CHECK(result.hasError());
    LUM_CHECK(runtime.lastError().find("instruction budget") != std::string::npos);
    // The budget is formatted, not left as a %llu placeholder.
    LUM_CHECK(runtime.lastError().find("(50000)") != std::string::npos);
    LUM_CHECK(runtime.lastError().find('%') == std::string::npos);
    // A runaway loop is cut off promptly rather than at the end of time.
    LUM_CHECK(elapsed < 2000);

    // A budget of zero disables the hook.
    ScriptRuntimeConfig unlimited;
    unlimited.instructionBudget = 0;
    LuaRuntime permissive(unlimited);
    LUM_CHECK(!permissive.run("local t = 0 for i = 1, 200000 do t = t + i end done = t", "loop")
                   .hasError());
    lua_getglobal(permissive.state(), "done");
    LUM_CHECK_EQ(permissive.toInteger(-1), int64_t{20000100000});
    lua_pop(permissive.state(), 1);

    // A cooperative script gets the same budget: the hook is per thread.
    ScriptRuntimeConfig cooperative;
    cooperative.instructionBudget = 50000;
    LuaRuntime sleeper(cooperative);
    LUM_CHECK(!sleeper.runCooperative(
        "function sleep(ms) coroutine.yield(ms) end\nsleep(1)\nwhile true do end", "sleeper")
                  .hasError());
    LUM_CHECK(sleeper.suspended());
    const Result<std::string> resumed = sleeper.resumeCooperative(sleeper.wakeAtMs());
    LUM_CHECK(resumed.hasError());
    LUM_CHECK(sleeper.lastError().find("instruction budget") != std::string::npos);
}

LUM_TEST(LuaRuntime, cooperativeChunkYieldsAndResumes) {
    LuaRuntime runtime;
    // A bare runtime has no bindings, so the test supplies the same primitive
    // the sleep() binding is built on.
    const Result<std::string> started = runtime.runCooperative(R"(
        function sleep(ms) coroutine.yield(ms) end
        before = true
        sleep(40)
        after = true
    )",
                                                               "sleeper");
    LUM_CHECK(!started.hasError());
    LUM_CHECK(runtime.suspended());
    LUM_CHECK(runtime.cooperativeThread() != runtime.state());
    LUM_CHECK(runtime.wakeAtMs() >= steadyNowMs() + 30);

    // Too early: the script must stay suspended.
    LUM_CHECK(!runtime.readyToResume(runtime.wakeAtMs() - 1));
    LUM_CHECK(runtime.readyToResume(runtime.wakeAtMs()));

    const Result<std::string> resumed = runtime.resumeCooperative(runtime.wakeAtMs());
    LUM_CHECK(!resumed.hasError());
    LUM_CHECK(!runtime.suspended());
    LUM_CHECK(runtime.cooperativeThread() == nullptr);

    lua_State* lua = runtime.state();
    lua_getglobal(lua, "before");
    LUM_CHECK(lua_toboolean(lua, -1) != 0);
    lua_getglobal(lua, "after");
    LUM_CHECK(lua_toboolean(lua, -1) != 0);
    lua_pop(lua, 2);

    // Nothing left to resume.
    LUM_CHECK(!runtime.readyToResume(runtime.wakeAtMs() + 1000));
    LUM_CHECK(runtime.resumeCooperative(steadyNowMs()).hasError());
}

LUM_TEST(LuaRuntime, cooperativeChunkPropagatesErrors) {
    LuaRuntime runtime;
    LUM_CHECK(!runtime.runCooperative(
        "function sleep(ms) coroutine.yield(ms) end\nsleep(10)\nerror('late failure')", "late")
                  .hasError());
    LUM_CHECK(runtime.suspended());

    const Result<std::string> resumed = runtime.resumeCooperative(runtime.wakeAtMs());
    LUM_CHECK(resumed.hasError());
    LUM_CHECK(resumed.error().code() == core::ErrorCode::LUA_RUNTIME_ERROR);
    LUM_CHECK(runtime.lastError().find("late failure") != std::string::npos);
    LUM_CHECK(!runtime.suspended());
}

LUM_TEST(LuaScript, sleepResumesThroughStep) {
    LuaScript script("stepper", "sleep(5)\nfinished = true", ScriptRuntimeConfig{});
    ScriptContext context;
    context.scriptName = "stepper";
    LUM_CHECK(script.load(context).isOk());
    LUM_CHECK(script.state() == ScriptState::Running);

    LuaRuntime* runtime = script.runtime();
    LUM_CHECK(runtime != nullptr);
    LUM_CHECK(runtime->suspended());

    // A step before the deadline changes nothing.
    script.step(runtime->wakeAtMs() - 1);
    LUM_CHECK(runtime->suspended());

    script.step(runtime->wakeAtMs());
    LUM_CHECK(!runtime->suspended());
    // The body ran to its end and nothing holds the script alive -- no sleep, no
    // handler, no timer -- so it is Stopped, not Running. That is the rule
    // `refreshFinishedState()` exists to apply: a script that ran once must not
    // sit there with a Stop button.
    LUM_CHECK(script.state() == ScriptState::Stopped);
    LUM_CHECK_EQ(script.info().runs, uint64_t{1});

    // stop() has to be safe on a script that already finished its body.
    script.stop();
    LUM_CHECK(script.state() == ScriptState::Stopped);
}

LUM_TEST(LuaScript, stopDiscardsSuspendedCoroutine) {
    LuaScript script("sleeper", "sleep(60000)", ScriptRuntimeConfig{});
    ScriptContext context;
    LUM_CHECK(script.load(context).isOk());
    LUM_CHECK(script.runtime()->suspended());

    script.stop();
    LUM_CHECK(script.state() == ScriptState::Stopped);
    LUM_CHECK(script.runtime()->cooperativeThread() == nullptr);

    // Stepping a stopped script must not resurrect it.
    script.step(steadyNowMs() + 1000);
    LUM_CHECK(script.state() == ScriptState::Stopped);
}

LUM_TEST(LuaScript, sleepInsideListenerIsSkipped) {
    // A listener runs on the main state where a yield is impossible: sleep
    // must degrade to a no-op instead of raising.
    LuaScript script("listener", R"(
        ticks = 0
        listen("tick", function(event)
            sleep(5)
            ticks = ticks + 1
        end)
    )",
                     ScriptRuntimeConfig{});
    ScriptContext context;
    LUM_CHECK(script.load(context).isOk());
    LUM_CHECK(script.state() == ScriptState::Running);
    LUM_CHECK_EQ(script.events()->listenerCount(LuaEvent::Tick), size_t{1});

    LUM_CHECK_EQ(script.events()->waitingCount(), size_t{0});
    LUM_CHECK_EQ(script.events()->errorCount(), uint64_t{0});

    script.events()->emit(LuaEvent::Tick, "now", "1");
    lua_getglobal(script.runtime()->state(), "ticks");
    LUM_CHECK_EQ(lua_tointeger(script.runtime()->state(), -1), int64_t{1});
    lua_pop(script.runtime()->state(), 1);
    LUM_CHECK_EQ(script.events()->errorCount(), uint64_t{0});
}

LUM_TEST(LuaEvents, parseAndDispatch) {
    LuaEvent event = LuaEvent::Packet;
    LUM_CHECK(parseLuaEvent("world_enter", event));
    LUM_CHECK(event == LuaEvent::WorldEnter);
    LUM_CHECK(parseLuaEvent("bot_disconnect", event));
    LUM_CHECK(event == LuaEvent::BotDisconnect);
    LUM_CHECK(!parseLuaEvent("nonsense", event));

    LUM_CHECK_EQ(std::string(toString(LuaEvent::Console)), std::string("console"));

    // A console listener receives the payload table as its only argument, with
    // the event name inside it as `type`.
    LuaScript script("console-listener", R"(
        seen = {}
        listen("console", function(event)
            seen[#seen + 1] = event.type .. ':' .. event.text
        end)
    )",
                     ScriptRuntimeConfig{});
    ScriptContext context;
    LUM_CHECK(script.load(context).isOk());
    LUM_CHECK_EQ(script.events()->listenerCount(LuaEvent::Console), size_t{1});

    script.events()->emit(LuaEvent::Console, "text", "hello");
    LUM_CHECK_EQ(script.events()->errorCount(), uint64_t{0});

    lua_State* lua = script.runtime()->state();
    lua_getglobal(lua, "seen");
    LUM_CHECK(lua_istable(lua, -1));
    LUM_CHECK_EQ(lua_rawlen(lua, -1), lua_Integer{1});
    lua_rawgeti(lua, -1, 1);
    LUM_CHECK_EQ(script.runtime()->toString(-1), std::string("console:hello"));
    lua_pop(lua, 2);   // the string and the seen table

    // unlisten() drops the callback again.
    LUM_CHECK(!script.runtime()->run("unlisten('console')").hasError());
    LUM_CHECK_EQ(script.events()->listenerCount(LuaEvent::Console), size_t{0});
}

/// The SylphieJS-compatible surface: the names a copied script uses exist and
/// behave, without a bound bot. Each is checked by evaluating it in the sandbox.
LUM_TEST(LuaRuntime, SylphieJSCompatibleApiExists) {
    const char* source = R"(
        assert(Platform.macos == "macos")
        assert(Event.game_message == "game_message")
        assert(BotStatus.online == "online")
        assert(Proxy.socks5 == "socks5")
        assert(removeColor("`4hello`w world") == "hello world")

        -- globals that must exist
        assert(type(addEvent) == "function")
        assert(type(removeEvent) == "function")
        assert(type(runThread) == "function")
        assert(type(getInfo) == "function")
        assert(type(getInfos) == "function")
        assert(type(getProxyManager) == "function")
        assert(type(getWorld) == "function")
        assert(type(getTile) == "function")

        local pm = getProxyManager()
        assert(type(pm) == "table" and type(pm.mode) == "string")

        -- Newly imported verbs (Mori / nxrth / SylphieJS / multibot).
        assert(type(after) == "function")
        assert(type(every) == "function")
        assert(type(stopTimer) == "function")
        assert(type(clearConsole) == "function")
        assert(type(listenEvents) == "function")
        assert(type(unlistenEvents) == "function")
        assert(type(removeEvents) == "function")
        assert(listenEvents(5) == 5000)

        -- A timer registers and returns a handle.
        local handle = after(10, function() end)
        assert(type(handle) == "number")
        stopTimer(handle)

        called = false
        runThread(function() called = true end)
        assert(called == true)
    )";
    LuaScript script("SylphieJS-compat", source, ScriptRuntimeConfig{});
    ScriptContext context;
    const core::Status loaded = script.load(context);
    LUM_CHECK(loaded.isOk());
    if (!loaded.isOk()) {
        LUM_CHECK_MSG(false, loaded.error().toString().c_str());
    }
}

LUM_TEST(LuaRuntime, luciferCompatibleApiExists) {
    const char* source = R"(
        -- globals Lucifer scripts expect
        assert(type(getBot) == "function")
        assert(type(getBots) == "function")
        assert(type(getWorld) == "function")
        assert(type(getTile) == "function")
        assert(type(getTiles) == "function")
        assert(type(getTilesSafe) == "function")
        assert(type(getObject) == "function")
        assert(type(getObjects) == "function")
        assert(type(getPlayers) == "function")
        assert(type(getNPC) == "function")
        assert(type(getNPCs) == "function")
        assert(type(getPlayer) == "function")
        assert(type(getInventory) == "function")

        -- with no bot bound, the bot/world lookups answer nil, not an error
        assert(getBot() == nil)
        assert(getWorld() == nil)
        assert(getInventory() == nil)
        local bots = getBots()
        assert(type(bots) == "table" and #bots == 0)

        -- protocol classes exist and build
        local v = Vector2.new(3, 4)
        assert(v.x == 3 and v.y == 4)
        local v3 = Vector3.new(1, 2, 3)
        assert(v3.x == 1 and v3.y == 2 and v3.z == 3)

        local va = variant.new()
        va:set(5)
        assert(va:getInt() == 5)
        assert(va:getType() == "int32")
        va:set("hi")
        assert(va:getString() == "hi")

        local vl = variantlist.new()
        vl:append("a")
        assert(type(vl:get(0)) ~= "nil")

        local pkt = GameUpdatePacket.new()
        assert(pkt.type == 0 and pkt.item == 0 and pkt.netid == 0)

        local rt = RTVAR.new()
        rt:append("action", "dialog_return", false)
        assert(rt:size() == 1)
        assert(rt:get("action") == "dialog_return")
        assert(rt:contains("action") == true)

        local rt2 = RTVAR.new("action|dialog_return\nx|36")
        assert(rt2:get("action") == "dialog_return")
        assert(rt2:getInt("x") == 36)
    )";
    LuaScript script("lucifer-compat", source, ScriptRuntimeConfig{});
    ScriptContext context;
    const core::Status loaded = script.load(context);
    if (!loaded.isOk()) {
        LUM_CHECK_MSG(false, loaded.error().toString().c_str());
    }
    LUM_CHECK(loaded.isOk());
}

LUM_TEST(Examples, allApiRunsWithoutABot) {
    // examples/lua/all-api.lua is the reference tour of the whole API. It is
    // loaded and run here with no bound bot: every branch that needs a bot is
    // inside a nil guard, so the body reaching its end without a Lua error is
    // the check that no global or method it calls is missing.
    const std::filesystem::path path =
        std::filesystem::path(ZEPHYR_SOURCE_DIR) / "examples" / "lua" / "all-api.lua";
    LUM_CHECK(std::filesystem::is_regular_file(path));
    std::ifstream file(path);
    const std::string source((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
    LUM_CHECK(!source.empty());

    LuaScript script("all-api", source, ScriptRuntimeConfig{});
    ScriptContext context;
    const core::Status loaded = script.load(context);
    if (!loaded.isOk()) {
        LUM_CHECK_MSG(false, loaded.error().toString().c_str());
    }
    LUM_CHECK(loaded.isOk());
}

LUM_TEST(Examples, newApiDemoLoadsAndStopsWithoutABot) {
    // The demo waits for a bot, so with no bound bot its first guard returns
    // before anything else runs. Loading it proves the chunk parses and that
    // every global it names at the top level exists; the API calls inside the
    // bot branch are covered by BotApi.statusSpeaksTheDocumentedVocabulary…
    const std::filesystem::path path =
        std::filesystem::path(ZEPHYR_SOURCE_DIR) / "examples" / "lua" / "new-api-demo.lua";
    LUM_CHECK(std::filesystem::is_regular_file(path));
    std::ifstream file(path);
    const std::string source((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
    LUM_CHECK(!source.empty());

    LuaScript script("new-api-demo", source, ScriptRuntimeConfig{});
    ScriptContext context;
    const core::Status loaded = script.load(context);
    if (!loaded.isOk()) {
        LUM_CHECK_MSG(false, loaded.error().toString().c_str());
    }
    LUM_CHECK(loaded.isOk());
}

LUM_TEST(LuaManager, afterTimerFiresThroughTick) {
    // after() is exercised through the production path: a manager tick runs the
    // due timers (LuaRuntime::runDueTimers) and resumes the chunk.
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    const Result<LuaScriptPtr> script = manager.registerScript(
        "timer", R"(
            fired = 0
            after(0, function() fired = fired + 1 end)
            sleep(10000)
        )");
    LUM_CHECK(!script.hasError());
    LUM_CHECK(manager.run("timer").isOk());
    // The clock is monotonic ms; one tick runs the 0ms timer.
    manager.tick(steadyNowMs() + 1000);
    LuaRuntime* runtime = script.value()->runtime();
    lua_State* lua = runtime->state();
    lua_getglobal(lua, "fired");
    const int fired = static_cast<int>(lua_tointeger(lua, -1));
    lua_pop(lua, 1);
    LUM_CHECK_MSG(fired >= 1, "timer did not fire through the manager tick");
}

LUM_TEST(LuaManager, registersAndManagesScripts) {
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);

    const Result<LuaScriptPtr> first = manager.registerScript("alpha", "return 1", "first");
    LUM_CHECK(!first.hasError());
    LUM_CHECK(manager.registerScript("alpha", "return 1").hasError());   // duplicate
    LUM_CHECK(manager.registerScript("", "return 1").hasError());        // empty name

    LUM_CHECK_EQ(manager.count(), size_t{1});
    LUM_CHECK(manager.find("alpha") != nullptr);
    LUM_CHECK(manager.find("missing") == nullptr);

    LUM_CHECK(manager.saveScript("alpha", "return 2").isOk());
    LUM_CHECK_EQ(manager.find("alpha")->info().source, std::string("return 2"));

    LUM_CHECK(manager.duplicateScript("alpha", "beta").isOk());
    LUM_CHECK_EQ(manager.count(), size_t{2});
    LUM_CHECK(manager.duplicateScript("alpha", "beta").isOk() == false);
    LUM_CHECK(manager.duplicateScript("missing", "gamma").isOk() == false);

    LUM_CHECK(manager.removeScript("beta").isOk());
    LUM_CHECK(manager.removeScript("beta").isOk() == false);
    LUM_CHECK_EQ(manager.count(), size_t{1});

    const std::vector<ScriptInfo> infos = manager.infos();
    LUM_CHECK_EQ(infos.size(), size_t{1});
    LUM_CHECK_EQ(infos.front().name, std::string("alpha"));
    LUM_CHECK(manager.toJson()["scripts"].size() == 1);
}

LUM_TEST(LuaManager, runStopAndTick) {
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    LUM_CHECK(!manager.registerScript("ticker", R"(
        ticks = 0
        listen("tick", function()
            ticks = ticks + 1
        end)
    )").hasError());
    LUM_CHECK(!manager.registerScript("broken", "this is not lua").hasError());
    LUM_CHECK(!manager.registerScript("thrower", "error('nope')").hasError());

    LUM_CHECK(manager.run("missing").isOk() == false);
    LUM_CHECK(manager.run("broken").isOk() == false);
    LUM_CHECK(manager.find("broken")->state() == ScriptState::Error);
    LUM_CHECK(!manager.find("broken")->info().lastError.empty());

    LUM_CHECK(manager.run("thrower").isOk() == false);
    LUM_CHECK(manager.find("thrower")->state() == ScriptState::Error);

    LUM_CHECK(manager.run("ticker").isOk());
    LUM_CHECK_EQ(manager.runningCount(), size_t{1});
    LUM_CHECK(manager.find("ticker")->state() == ScriptState::Running);

    manager.tick(1000);
    manager.tick(2000);
    lua_State* lua = manager.find("ticker")->runtime()->state();
    lua_getglobal(lua, "ticks");
    LUM_CHECK_EQ(lua_tointeger(lua, -1), int64_t{2});
    lua_pop(lua, 1);

    LUM_CHECK(manager.stop("ticker").isOk());
    // Stopping twice is reported, not silently accepted.
    const Status again = manager.stop("ticker");
    LUM_CHECK(!again.isOk());
    LUM_CHECK(again.error().code() == core::ErrorCode::LUA_SCRIPT_NOT_RUNNING);
    LUM_CHECK(manager.stop("missing").isOk() == false);
    LUM_CHECK_EQ(manager.runningCount(), size_t{0});
}

LUM_TEST(LuaManager, runsEditorBufferAndCancelsWaitsAndTimersOnStop) {
    bot::BotManager bots(nullptr, nullptr, nullptr);
    bot::BotConfig config;
    config.name = "offline-fixture";
    const auto created = bots.create(config);
    LUM_CHECK(created.hasValue());
    if (!created.hasValue()) return;

    LuaManager manager(nullptr, nullptr, nullptr, nullptr, &bots, nullptr);
    const std::string saved = "error('saved file should not run')";
    const auto script = manager.registerScript("draft", saved);
    LUM_CHECK(script.hasValue());
    if (!script.hasValue()) return;
    const auto status = manager.run("draft", created.value(), R"(
        local bot = getBot()
        local snapshot = bot:snapshot()
        assert(snapshot.id > 0 and not snapshot.inventory_ready)
        local ready, message = bot:waitForInventory(0)
        assert(not ready and message:find("inventory did not arrive"))
        after(1000, function() error("cancelled timer ran") end)
        bot:waitForWorld("TEST")
        error("cancelled wait resumed")
    )");
    LUM_CHECK(status.isOk());
    LUM_CHECK_EQ(script.value()->info().source, saved);
    LUM_CHECK(script.value()->runtime()->suspended());
    LUM_CHECK(script.value()->runtime()->hasPendingTimers());
    LUM_CHECK(manager.stop("draft").isOk());
    LUM_CHECK(!script.value()->runtime()->suspended());
    LUM_CHECK(!script.value()->runtime()->hasPendingTimers());
    LUM_CHECK(script.value()->state() == ScriptState::Stopped);
}

LUM_TEST(LuaManager, worldWaitResumesAndBusyScriptDoesNotStarveOtherScripts) {
    bot::BotManager bots(nullptr, nullptr, nullptr);
    bot::BotConfig config;
    config.name = "world-fixture";
    const auto created = bots.create(config);
    LUM_CHECK(created.hasValue());
    if (!created.hasValue()) return;
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, &bots, nullptr);
    LUM_CHECK(manager.registerScript("busy", "while true do end").hasValue());
    const auto watcher = manager.registerScript("watcher", R"(
        local bot = getBot()
        assert(bot:waitForWorld("test", 2000))
        arrived = bot:snapshot().world
    )");
    LUM_CHECK(watcher.hasValue());
    if (!watcher.hasValue()) return;
    static_cast<void>(manager.run("busy"));
    LUM_CHECK(manager.run("watcher", created.value()).isOk());
    WorldBuilder builder;
    builder.begin("TEST", 1, 1, 1);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    LUM_CHECK(bots.find(created.value())->loadWorldData(builder.finish()).isOk());
    for (int i = 0; i < 50 && watcher.value()->state() == ScriptState::Running; ++i) {
        manager.tick(i);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    lua_State* lua = watcher.value()->runtime()->state();
    lua_getglobal(lua, "arrived");
    const char* world = lua_tostring(lua, -1);
    LUM_CHECK(world != nullptr && std::string_view(world) == "TEST");
    lua_pop(lua, 1);
    LUM_CHECK(watcher.value()->state() == ScriptState::Stopped);
}

LUM_TEST(LuaManager, sleepIsResumedByTheManagerTick) {
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    LUM_CHECK(!manager.registerScript("sleeper", "sleep(5)\nfinished = true").hasError());
    LUM_CHECK(manager.run("sleeper").isOk());

    LuaScript* script = manager.find("sleeper");
    LUM_CHECK(script->runtime()->suspended());
    LUM_CHECK_EQ(script->events()->waitingCount(), size_t{1});

    // A tick before the deadline keeps the script suspended.
    manager.tick(0);
    LUM_CHECK(script->runtime()->suspended());

    // The manager uses its own clock, so waiting for the deadline is enough.
    const uint64_t deadline = script->runtime()->wakeAtMs();
    while (steadyNowMs() <= deadline && script->runtime()->suspended()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    manager.tick(0);
    LUM_CHECK(!script->runtime()->suspended());

    lua_getglobal(script->runtime()->state(), "finished");
    LUM_CHECK(lua_toboolean(script->runtime()->state(), -1) != 0);
    lua_pop(script->runtime()->state(), 1);

    // stopAll must not hang on a script that is still suspended.
    LUM_CHECK(!manager.registerScript("forever", "sleep(60000)").hasError());
    LUM_CHECK(manager.run("forever").isOk());
    LUM_CHECK(manager.stopAll().isOk());
    LUM_CHECK_EQ(manager.runningCount(), size_t{0});
    LUM_CHECK(!manager.find("forever")->runtime()->suspended());
}

LUM_TEST(LuaManager, throwingListenerIsDisabledNotFatal) {
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    LUM_CHECK(!manager.registerScript("bad-listener", R"(
        listen("tick", function()
            error("listener blew up")
        end)
    )").hasError());
    LUM_CHECK(manager.run("bad-listener").isOk());

    manager.tick(1);
    LuaEventDispatcher* events = manager.find("bad-listener")->events();
    LUM_CHECK(events->errorCount() > 0);
    LUM_CHECK(!events->lastError().empty());
    // The engine keeps ticking after a listener fails.
    LUM_CHECK(manager.find("bad-listener")->state() == ScriptState::Running);
    manager.tick(2);
}

LUM_TEST(LuaManager, scanAndLoadScriptsFromDisk) {
    TempDir dir("scripts");
    const std::string scriptsDir = dir.path() + "/scripts";
    std::filesystem::create_directories(scriptsDir);
    {
        std::ofstream file(scriptsDir + "/on-disk.lua", std::ios::binary);
        file << "return 42";
    }

    core::Storage storage(dir.path());
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, nullptr, &storage);
    // The default scripts directory is beside the executable; a caller that owns
    // a root (this test) pins it explicitly.
    manager.setScriptsDirectory(scriptsDir);
    LUM_CHECK_EQ(std::filesystem::path(manager.scriptsDirectory()).generic_string(),
                 std::filesystem::path(scriptsDir).generic_string());

    LUM_CHECK(manager.scanScriptsDirectory().isOk());
    LUM_CHECK(manager.count() >= 1);
    LUM_CHECK(manager.find("on-disk.lua") != nullptr);

    const Result<LuaScriptPtr> missing = manager.loadScript("does-not-exist.lua");
    LUM_CHECK(missing.hasError());
    LUM_CHECK(missing.error().code() == core::ErrorCode::LUA_SCRIPT_NOT_FOUND);
}

LUM_TEST(HotReload, isOffUntilItIsAskedFor) {
    // Silently restarting a script a user is watching is surprising, so it is
    // opt-in rather than the default.
    TempDir dir("hotreload");
    const std::string scriptsDir = dir.path() + "/scripts";
    std::filesystem::create_directories(scriptsDir);
    const std::string path = scriptsDir + "/watched.lua";
    {
        std::ofstream file(path, std::ios::binary);
        file << "local n = 0\nn = n + 1\nreturn n";
    }

    core::Storage storage(dir.path());
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, nullptr, &storage);
    manager.setScriptsDirectory(scriptsDir);
    LUM_CHECK(manager.scanScriptsDirectory().isOk());
    LUM_CHECK_EQ(manager.hotReload(), false);
    LUM_CHECK(manager.run("watched.lua").isOk());

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << "return 'edited'";

    manager.tick(1000);
    LUM_CHECK_EQ(manager.hotReloads(), uint64_t{0});
}

LUM_TEST(HotReload, reloadsARunningScriptWhenItsFileChanges) {
    TempDir dir("hotreload-changed");
    const std::string scriptsDir = dir.path() + "/scripts";
    std::filesystem::create_directories(scriptsDir);
    const std::string path = scriptsDir + "/watched.lua";
    {
        std::ofstream file(path, std::ios::binary);
        // Stays running: a script that returns immediately is not Running, and
        // only a running script is a candidate for hot reload.
        file << "local n = 0\nwhile true do\n  n = n + 1\n  sleep(50)\nend";
    }

    core::Storage storage(dir.path());
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, nullptr, &storage);
    manager.setScriptsDirectory(scriptsDir);
    LUM_CHECK(manager.scanScriptsDirectory().isOk());
    manager.setHotReload(true);
    LUM_CHECK(manager.run("watched.lua").isOk());

    // The first tick records where the file was; it is not an edit yet.
    manager.tick(1000);
    LUM_CHECK_EQ(manager.hotReloads(), uint64_t{0});

    // Second resolution, so a change has to be a real change of second rather
    // than a write inside the same one.
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << "local m = 0\nwhile true do\n  m = m + 1\n  sleep(50)\nend";
    }

    manager.tick(2000);
    LUM_CHECK_EQ(manager.hotReloads(), uint64_t{1});

    // Once, not every tick: an unchanged file is not an edit.
    manager.tick(3000);
    manager.tick(4000);
    LUM_CHECK_EQ(manager.hotReloads(), uint64_t{1});
}

LUM_TEST(HotReload, syntaxErrorKeepsTheCurrentRuntime) {
    TempDir dir("hotreload-invalid");
    const auto path = std::filesystem::path(dir.path()) / "watch.lua";
    { std::ofstream file(path); file << "sleep(60000)"; }
    core::Storage storage(dir.path());
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, nullptr, &storage);
    manager.setScriptsDirectory(dir.path());
    LUM_CHECK(manager.loadScript("watch.lua").hasValue());
    LUM_CHECK(manager.run("watch.lua").isOk());
    auto* script = manager.find("watch.lua");
    if (script == nullptr) return;
    auto* const active = script->runtime();
    manager.setHotReload(true);
    manager.tick(1000);
    const auto oldWrite = std::filesystem::last_write_time(path);
    { std::ofstream file(path); file << "local ="; }
    std::filesystem::last_write_time(path, oldWrite + std::chrono::seconds(2));
    manager.tick(2000);
    LUM_CHECK(script->runtime() == active);
    LUM_CHECK(script->state() == ScriptState::Running);
    LUM_CHECK(!script->info().lastError.empty());
    LUM_CHECK_EQ(manager.hotReloads(), uint64_t{0});
}

LUM_TEST(HotReload, aScriptThatAlreadyFinishedIsNotRestarted) {
    // A one-shot script ends immediately. Reloading it would leave it in a
    // permanently re-running loop with nothing on screen to explain why.
    TempDir dir("hotreload-finished");
    const std::string scriptsDir = dir.path() + "/scripts";
    std::filesystem::create_directories(scriptsDir);
    const std::string path = scriptsDir + "/once.lua";
    {
        std::ofstream file(path, std::ios::binary);
        file << "return 1";
    }

    core::Storage storage(dir.path());
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, nullptr, &storage);
    manager.setScriptsDirectory(scriptsDir);
    LUM_CHECK(manager.scanScriptsDirectory().isOk());
    manager.setHotReload(true);
    LUM_CHECK(manager.run("once.lua").isOk());
    // A tick or two so it has a chance to finish.
    manager.tick(1000);
    manager.tick(1200);

    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << "return 2";
    }
    manager.tick(3000);
    LUM_CHECK_EQ(manager.hotReloads(), uint64_t{0});
}

LUM_TEST(Examples, everyShippedScriptParses) {
    // The point of the examples directory is that someone can copy one and edit
    // it. A script with a typo in it teaches them nothing except that the
    // examples are broken, and nothing would otherwise notice.
    const std::filesystem::path dir = std::filesystem::path(ZEPHYR_SOURCE_DIR) / "examples" / "lua";
    LUM_CHECK(std::filesystem::is_directory(dir));
    size_t checked = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.path().extension() != ".lua") {
            continue;
        }
        ++checked;
        std::ifstream file(entry.path());
        const std::string source((std::istreambuf_iterator<char>(file)),
                                 std::istreambuf_iterator<char>());
        LUM_CHECK(!source.empty());
        // Compiled, not run: a syntax error is what a user hits first, and
        // running needs a bound bot and a world, neither of which exists here.
        // Loading the buffer is exactly the syntax check and nothing more.
        scripting::LuaRuntime runtime(scripting::ScriptRuntimeConfig{});
        lua_State* state = runtime.state();
        LUM_CHECK(state != nullptr);
        const std::string name = entry.path().filename().string();
        const int status = luaL_loadbuffer(state, source.data(), source.size(), name.c_str());
        if (status != LUA_OK) {
            const char* message = lua_tostring(state, -1);
            LUM_CHECK_MSG(false, name + ": " + (message != nullptr ? message : "load failed"));
        }
        lua_pop(state, 1);
    }
    LUM_CHECK(checked >= 3);
}

LUM_TEST(HotReload, aScriptLoadedFromDiskRemembersWhereItCameFrom) {
    // The regression this feature was built on top of: loadScript used to pass
    // the file path as the script's *description*, so info().path stayed empty.
    // reloadScript and hot reload both read info().path, which is why neither
    // ever picked up an edit.
    TempDir dir("script-path");
    const std::string scriptsDir = dir.path() + "/scripts";
    std::filesystem::create_directories(scriptsDir);
    const std::string path = scriptsDir + "/tracked.lua";
    {
        std::ofstream file(path, std::ios::binary);
        file << "return 1";
    }

    core::Storage storage(dir.path());
    LuaManager manager(nullptr, nullptr, nullptr, nullptr, nullptr, &storage);
    manager.setScriptsDirectory(scriptsDir);
    LUM_CHECK(manager.scanScriptsDirectory().isOk());
    LuaScript* script = manager.find("tracked.lua");
    LUM_CHECK(script != nullptr);
    LUM_CHECK_EQ(std::filesystem::path(script->info().path).generic_string(),
                 std::filesystem::path(path).generic_string());
    // And the path is not the description: a user reading the script list was
    // being shown a filesystem path as if it were the script's blurb.
    LUM_CHECK(script->info().description != path);
}

LUM_TEST(CommandRegistry, registersAndSearches) {
    TempDir dir("commands");
    core::AppContext context(dir.path());
    commands::CommandRegistry registry(&context);
    registry.registerBuiltins();

    LUM_CHECK(registry.has("help"));
    LUM_CHECK(registry.has("version"));
    LUM_CHECK(!registry.has("definitely-not-a-command"));
    LUM_CHECK(registry.names().size() > 5);

    const std::vector<std::string> matches = registry.search("scr");
    LUM_CHECK(!matches.empty());
    for (const std::string& name : matches) {
        LUM_CHECK(registry.has(name));
    }
    LUM_CHECK(registry.search("zzzz").empty());
}

LUM_TEST(CommandRegistry, executesAndReportsFailures) {
    TempDir dir("execute");
    core::AppContext context(dir.path());
    commands::CommandRegistry registry(&context);
    registry.registerBuiltins();

    const commands::CommandResult version = registry.execute("version");
    LUM_CHECK(version.ok);
    LUM_CHECK(!version.output.empty());

    // Leading colons and extra whitespace are tolerated.
    LUM_CHECK(registry.execute("  :version  ").ok);

    const commands::CommandResult help = registry.execute("help version");
    LUM_CHECK(help.ok);
    LUM_CHECK(help.output.find("version") != std::string::npos);

    const commands::CommandResult unknown = registry.execute("frobnicate");
    LUM_CHECK(!unknown.ok);
    LUM_CHECK_EQ(unknown.error.code(), core::ErrorCode::INVALID_ARGUMENT);
    LUM_CHECK(!unknown.output.empty());

    // An empty line is a no-op, not an error.
    LUM_CHECK(registry.execute("").ok);

    const commands::CommandResult missingArg = registry.execute("help definitely-not-a-command");
    LUM_CHECK(!missingArg.ok);
}

LUM_TEST(CommandRegistry, customCommandReceivesArguments) {
    TempDir dir("custom");
    core::AppContext context(dir.path());
    commands::CommandRegistry registry(&context);

    std::string captured;
    registry.registerCommand({"echo", "echo <text>", "returns its argument", "test",
                              [&captured](core::AppContext&, const std::vector<std::string>& args) {
                                  std::string joined;
                                  for (const std::string& arg : args) {
                                      if (!joined.empty()) {
                                          joined += ' ';
                                      }
                                      joined += arg;
                                  }
                                  captured = joined;
                                  return commands::CommandResult::success(joined);
                              }});

    const commands::CommandResult result = registry.execute("echo hello brave world");
    LUM_CHECK(result.ok);
    LUM_CHECK_EQ(result.output, std::string("hello brave world"));
    LUM_CHECK_EQ(captured, std::string("hello brave world"));

    registry.registerCommand({"broken", "broken", "no handler", "test", nullptr});
    const commands::CommandResult noHandler = registry.execute("broken");
    LUM_CHECK(!noHandler.ok);
    LUM_CHECK_EQ(noHandler.error.code(), core::ErrorCode::NOT_IMPLEMENTED);
}

// ---------------------------------------------------------------------------
// The PRD's event set (PRD2 F-42)
// ---------------------------------------------------------------------------

namespace {

/// Reads `table.field` out of the script's state as a string, so a handler can
/// be checked by what it wrote rather than by a C++ side counter.
std::string tableField(LuaScript& script, const char* table, const char* field) {
    lua_State* lua = script.runtime()->state();
    lua_getglobal(lua, table);
    std::string value;
    if (lua_istable(lua, -1)) {
        lua_getfield(lua, -1, field);
        if (lua_isstring(lua, -1)) {
            value.assign(lua_tostring(lua, -1));
        }
        lua_pop(lua, 1);
    }
    lua_pop(lua, 1);
    return value;
}

} // namespace

LUM_TEST(LuaEvents, prdNamesResolveToTheEngineEvents) {
    struct Case {
        const char* name;
        LuaEvent expected;
    };
    constexpr Case kCases[] = {
        {"onWorldJoin", LuaEvent::WorldEnter},   {"onWorldLeave", LuaEvent::WorldLeave},
        {"onPlayerJoin", LuaEvent::PlayerJoin},  {"onPlayerLeave", LuaEvent::PlayerLeave},
        {"onChat", LuaEvent::Chat},              {"onTileChange", LuaEvent::TileChange},
        {"onPacket", LuaEvent::Packet},          {"onConnect", LuaEvent::BotConnect},
        {"onConsole", LuaEvent::Console},        {"onDisconnect", LuaEvent::BotDisconnect},
    };

    LuaEvent event = LuaEvent::Tick;
    for (const Case& item : kCases) {
        LUM_CHECK_MSG(parseLuaEvent(item.name, event), item.name);
        LUM_CHECK_MSG(event == item.expected, item.name);
        // Both spellings land on the same event, so a script may use either.
        LUM_CHECK(parseLuaEvent(toString(item.expected), event));
        LUM_CHECK_MSG(event == item.expected, item.name);
    }

    // The engine spelling is what toString() reports, which is also what
    // listeners() enumerates: one canonical name per event.
    LUM_CHECK_EQ(std::string(toString(LuaEvent::Chat)), std::string("chat"));
    LUM_CHECK_EQ(std::string(toString(LuaEvent::TileChange)), std::string("tile_change"));
    LUM_CHECK_EQ(std::string(globalHandlerName(LuaEvent::WorldEnter)), std::string("onWorldJoin"));
    LUM_CHECK_EQ(std::string(globalHandlerName(LuaEvent::Chat)), std::string("onChat"));
    LUM_CHECK_EQ(std::string(globalHandlerName(LuaEvent::TileChange)), std::string("onTileChange"));
    // tick has no reference handler and must not grow one by accident.
    LUM_CHECK(globalHandlerName(LuaEvent::Tick) == nullptr);
    // `onLogin` has no event behind it yet, so it stays a loud error rather
    // than a subscription that silently never fires.
    LUM_CHECK(!parseLuaEvent("onLogin", event));
    LUM_CHECK(!parseLuaEvent("nonsense", event));
}

LUM_TEST(LuaEvents, globalHandlersGetTheGtBotJsShapes) {
    LuaScript script("handlers", R"(
        calls = {}
        function onWorldJoin(world)
            calls.world = world.name .. " " .. world.width .. "x" .. world.height
        end
        function onPlayerJoin(player)
            calls.join = player.name .. "@" .. player.x .. "," .. player.y
        end
        function onPlayerLeave(player)
            calls.leave = player.name .. "#" .. player.netId
        end
        function onChat(player, message)
            calls.chat = player.name .. ":" .. message
        end
        function onTileChange(tile)
            calls.tile = tile.x .. "," .. tile.y .. "=" .. tile.foreground
        end
        function onDisconnect()
            calls.disconnect = "yes"
        end
        function onConsole()
            error("handler blew up")
        end
    )",
                     ScriptRuntimeConfig{});
    ScriptContext context;
    LUM_CHECK(script.load(context).isOk());

    LuaEventDispatcher* events = script.events();
    // The script never calls listen(): the globals are the whole subscription,
    // which is how a GTBot-JS script is written.
    LUM_CHECK_EQ(events->totalListeners(), size_t{0});
    LUM_CHECK(events->hasGlobalHandler(LuaEvent::WorldEnter));
    LUM_CHECK(events->hasGlobalHandler(LuaEvent::Chat));
    LUM_CHECK(events->hasGlobalHandler(LuaEvent::Console));
    LUM_CHECK(!events->hasGlobalHandler(LuaEvent::Tick));
    LUM_CHECK(!events->hasGlobalHandler(LuaEvent::Packet));

    events->emit(LuaEvent::WorldEnter,
                 {{"name", "FARM"}, {"width", "100"}, {"height", "50"}});
    events->emit(LuaEvent::PlayerJoin,
                 {{"name", "Dana"}, {"netId", "9"}, {"x", "10"}, {"y", "20"}});
    events->emit(LuaEvent::PlayerLeave, {{"name", "Dana"}, {"netId", "9"}});
    events->emit(LuaEvent::Chat, {{"name", "Dana"}, {"text", "hello there"}});
    events->emit(LuaEvent::TileChange,
                 {{"x", "4"}, {"y", "5"}, {"foreground", "12"}, {"background", "4"}});
    events->emit(LuaEvent::BotDisconnect, {});

    LUM_CHECK_MSG(events->errorCount() == 0, events->lastError());
    LUM_CHECK_EQ(tableField(script, "calls", "world"), std::string("FARM 100x50"));
    LUM_CHECK_EQ(tableField(script, "calls", "join"), std::string("Dana@10,20"));
    LUM_CHECK_EQ(tableField(script, "calls", "leave"), std::string("Dana#9"));
    // onChat's message is its own argument, not a field of the table.
    LUM_CHECK_EQ(tableField(script, "calls", "chat"), std::string("Dana:hello there"));
    LUM_CHECK_EQ(tableField(script, "calls", "tile"), std::string("4,5=12"));
    LUM_CHECK_EQ(tableField(script, "calls", "disconnect"), std::string("yes"));

    // A global that throws is reported but not disabled, unlike a listen()
    // callback: the script defined it, so the script decides when it goes.
    events->emit(LuaEvent::Console, {{"text", "one"}});
    LUM_CHECK_EQ(events->errorCount(), uint64_t{1});
    events->emit(LuaEvent::Console, {{"text", "two"}});
    LUM_CHECK_EQ(events->errorCount(), uint64_t{2});
    LUM_CHECK(events->lastError().find("handler blew up") != std::string::npos);
    // A listener added on top of the handler runs as well.
    LUM_CHECK(!script.runtime()->run(
                     R"(listen("console", function(event) got = event.text end))")
                   .hasError());
    events->emit(LuaEvent::Console, {{"text", "three"}});
    LUM_CHECK_EQ(events->errorCount(), uint64_t{3});
    lua_State* lua = script.runtime()->state();
    lua_getglobal(lua, "got");
    LUM_CHECK_EQ(script.runtime()->toString(-1), std::string("three"));
    lua_pop(lua, 1);
}

LUM_TEST(LuaManager, buildsPayloadsForThePrdEvents) {
    std::map<std::string, std::string> payload;
    LuaEvent target = LuaEvent::Tick;
    uint32_t botId = 0;

    const bot::BotPlayerEvent join(core::EventType::PlayerJoined, 3, 9, "Dana", 10, 20);
    LUM_CHECK(LuaManager::buildPayload(join, target, payload, botId));
    LUM_CHECK(target == LuaEvent::PlayerJoin);
    LUM_CHECK_EQ(payload.at("name"), std::string("Dana"));
    LUM_CHECK_EQ(payload.at("netId"), std::string("9"));
    LUM_CHECK_EQ(payload.at("x"), std::string("10"));
    LUM_CHECK_EQ(payload.at("y"), std::string("20"));
    LUM_CHECK_EQ(botId, uint32_t{3});

    payload.clear();
    const bot::BotPlayerEvent left(core::EventType::PlayerLeft, 3, 9, "Dana");
    LUM_CHECK(LuaManager::buildPayload(left, target, payload, botId));
    LUM_CHECK(target == LuaEvent::PlayerLeave);
    LUM_CHECK(payload.find("x") == payload.end());   // a leave carries no position

    payload.clear();
    const bot::BotChatEvent chat(3, "Dana", "hello");
    LUM_CHECK(LuaManager::buildPayload(chat, target, payload, botId));
    LUM_CHECK(target == LuaEvent::Chat);
    LUM_CHECK_EQ(payload.at("name"), std::string("Dana"));
    LUM_CHECK_EQ(payload.at("text"), std::string("hello"));

    payload.clear();
    const bot::BotTileEvent tile(3, 4, 5, 12, 4);
    LUM_CHECK(LuaManager::buildPayload(tile, target, payload, botId));
    LUM_CHECK(target == LuaEvent::TileChange);
    LUM_CHECK_EQ(payload.at("x"), std::string("4"));
    LUM_CHECK_EQ(payload.at("y"), std::string("5"));
    LUM_CHECK_EQ(payload.at("foreground"), std::string("12"));
    LUM_CHECK_EQ(payload.at("background"), std::string("4"));

    // The tag and the struct have to agree: a chat payload wearing a world tag
    // is skipped rather than reinterpreted.
    const bot::BotWorldEvent lying(core::EventType::ChatReceived, 1, "FARM", 100, 50);
    payload.clear();
    LUM_CHECK(!LuaManager::buildPayload(lying, target, payload, botId));
}

LUM_TEST(LuaManager, forwardsThePrdEventsToAScriptThatOnlyDefinesHandlers) {
    core::EventBus bus;
    LuaManager manager(&bus, nullptr, nullptr, nullptr, nullptr, nullptr);
    LUM_CHECK(!manager
                   .registerScript("watchers", R"(
        seen = {}
        function onWorldJoin(world) seen.world = world.name end
        function onPlayerJoin(player) seen.join = player.name .. "@" .. player.x end
        function onChat(player, message) seen.chat = player.name .. ":" .. message end
        function onTileChange(tile) seen.tile = tile.x .. "," .. tile.foreground end
    )")
                   .hasError());
    LUM_CHECK(manager.run("watchers").isOk());
    manager.attachToBus();

    // attachToBus() subscribes *deferred*, so that Lua never runs on a bot's
    // thread (see the comment there). Events therefore go in through
    // publishDeferred() and arrive when the frame thread drains, which in the
    // app is Application::tick.
    bus.publishDeferred(
        std::make_shared<bot::BotWorldEvent>(core::EventType::WorldEntered, 1, "FARM", 100, 50));
    bus.publishDeferred(std::make_shared<bot::BotPlayerEvent>(core::EventType::PlayerJoined, 1, 9,
                                                             "Dana", 10, 20));
    bus.publishDeferred(std::make_shared<bot::BotChatEvent>(1, "Dana", "hello"));
    bus.publishDeferred(std::make_shared<bot::BotTileEvent>(1, 4, 5, 12, 4));
    bus.drain();

    LuaScript* script = manager.find("watchers");
    LUM_CHECK(script != nullptr);
    LUM_CHECK_MSG(script->events()->errorCount() == 0, script->events()->lastError());
    LUM_CHECK_EQ(tableField(*script, "seen", "world"), std::string("FARM"));
    LUM_CHECK_EQ(tableField(*script, "seen", "join"), std::string("Dana@10"));
    LUM_CHECK_EQ(tableField(*script, "seen", "chat"), std::string("Dana:hello"));
    LUM_CHECK_EQ(tableField(*script, "seen", "tile"), std::string("4,12"));
    LUM_CHECK_EQ(script->events()->errorCount(), uint64_t{0});
}

// ---------------------------------------------------------------------------
// FleetState + provider token records (No.1 and No.3 of the Nxrth port)
// ---------------------------------------------------------------------------

#include "Bot/FleetState.hpp"
#include "Bot/ProviderToken.hpp"
#include "Bot/SaveDat.hpp"

LUM_TEST(ProviderToken, parsesKeyedAndPositionalRecords) {
    // Keyed provider record with wk:NONE0, the shape a seller ships.
    const std::string keyed =
        "token:abc123|rid:000000000000000018DD01C91ED13830|mac:02:64:B9:9F:89:D6|"
        "wk:NONE0|platformID:1|name:neja|vid:V1";
    zephyr::bot::BotCredentials creds;
    LUM_CHECK(zephyr::bot::looksLikeProviderToken(keyed));
    LUM_CHECK(zephyr::bot::parseProviderToken(keyed, creds));
    LUM_CHECK(creds.isProvider());
    LUM_CHECK_EQ(creds.provider.token, std::string("abc123"));
    LUM_CHECK_EQ(creds.provider.rid, std::string("000000000000000018DD01C91ED13830"));
    LUM_CHECK_EQ(creds.provider.mac, std::string("02:64:B9:9F:89:D6"));
    LUM_CHECK_EQ(creds.provider.wk, std::string("NONE0"));
    LUM_CHECK_EQ(creds.provider.platform, std::string("1"));
    LUM_CHECK_EQ(creds.provider.name, std::string("neja"));

    // Positional four-field.
    zephyr::bot::BotCredentials positional;
    const std::string four =
        "tok|000000000000000018DD01C91ED13830|02:64:B9:9F:89:D6|"
        "0123456789abcdef0123456789abcdef";
    // Three pipes are also the standard ltoken|rid|mac|wk bundle. Keep the
    // generic login classifier on the ordinary ltoken path; explicit provider
    // imports can still use parseProviderToken directly.
    LUM_CHECK(!zephyr::bot::looksLikeProviderToken(four));
    LUM_CHECK(zephyr::bot::parseProviderToken(four, positional));
    LUM_CHECK_EQ(positional.provider.token, std::string("tok"));
    // Empty, not "1": a record with no platform field means "the caller's
    // default applies", and that default is the mobile triple. Pinning "1" here
    // would make every imported phone claim the desktop client, which is what
    // draws Authentication_error|28 instead of a logon.
    LUM_CHECK(positional.provider.platform.empty());

    // A bare ltoken is not a provider record, and a short rid is rejected.
    zephyr::bot::BotCredentials bare;
    LUM_CHECK(!zephyr::bot::looksLikeProviderToken("just-a-plain-ltoken-string"));
    LUM_CHECK(!zephyr::bot::parseProviderToken(
        "token:x|rid:short|mac:m|wk:NONE0", bare));

    // The official export with a signed number in the platform slot and the
    // platform *name* after it, which is what a seller's list actually ships
    // (2026-10-25). Reading the number as a platform put
    // `platformID|-1961471292` on the socket; leaving it empty falls back to
    // the mobile triple, which is the identity the export came from.
    zephyr::bot::BotCredentials shifted;
    const std::string exportLine =
        "@neja_i0j8hvkkdx34ril1e9kya|" + std::string(300, 'A') +
        "|02:64:B9:9F:89:D6|000000000000000018DD01C91ED13830|-1961471292|macos";
    LUM_CHECK(zephyr::bot::parseProviderToken(exportLine, shifted));
    // The trailing platform name is the panda suffix and maps to its id.
    LUM_CHECK_EQ(shifted.provider.platform, std::string("2"));
    LUM_CHECK(shifted.provider.vid.empty());
    LUM_CHECK_EQ(shifted.provider.rid, std::string("000000000000000018DD01C91ED13830"));
    LUM_CHECK_EQ(shifted.provider.wk, std::string("NONE0"));

    // A real platform id in that slot is still honoured.
    zephyr::bot::BotCredentials pinned;
    LUM_CHECK(zephyr::bot::parseProviderToken(
        "code|" + std::string(300, 'A') + "|02:64:B9:9F:89:D6|" +
            "000000000000000018DD01C91ED13830|3,1,1",
        pinned));
    LUM_CHECK_EQ(pinned.provider.platform, std::string("3,1,1"));
}

LUM_TEST(ProviderToken, sellerPlatformAttemptsTryRecordFirstThenKnownClaims) {
    // Hunter (empty platform): 2,1,1 macOS claim first, exactly as before.
    auto hunter = zephyr::bot::sellerPlatformAttempts("");
    LUM_CHECK(!hunter.empty());
    LUM_CHECK_EQ(hunter.front(), std::string("2,1,1"));
    LUM_CHECK_EQ(hunter.size(), static_cast<size_t>(7));
    // Kaep compact (0) / BotHax (4): record claim first, then known claims.
    auto kaep = zephyr::bot::sellerPlatformAttempts("0");
    LUM_CHECK_EQ(kaep.front(), std::string("0"));
    LUM_CHECK_EQ(kaep[1], std::string("2,1,1"));
    auto bothax = zephyr::bot::sellerPlatformAttempts("4");
    LUM_CHECK_EQ(bothax.front(), std::string("4"));
    // Record already 2,1,1: deduplicated, no duplicate entry.
    auto mac = zephyr::bot::sellerPlatformAttempts("2,1,1");
    LUM_CHECK_EQ(mac.size(), static_cast<size_t>(7));
    LUM_CHECK_EQ(mac.front(), std::string("2,1,1"));
    // Full known order preserved after the record claim.
    LUM_CHECK_EQ(kaep[2], std::string("0,1,1"));
    LUM_CHECK_EQ(kaep[3], std::string("3,1,1"));
    LUM_CHECK_EQ(kaep[4], std::string("4"));
    LUM_CHECK_EQ(kaep[5], std::string("1"));
    LUM_CHECK_EQ(kaep[6], std::string("2"));
}

LUM_TEST(ProviderToken, autoNormalizesEveryShapeToCanonical) {
    const std::string token(100, 'A');
    const std::string rid = "000000000000000018DD01C91ED13830";
    const std::string mac = "02:64:B9:9F:89:D6";
    const std::string canonical =
        "token:" + token + "|rid:" + rid + "|mac:" + mac + "|wk:NONE0";
    auto normalize = [](const std::string& raw, std::string* noteOut) {
        zephyr::bot::BotCredentials creds;
        creds.ltoken = raw;
        std::string note;
        if (!zephyr::bot::normalizeProviderToken(creds, &note)) return std::string();
        if (noteOut) *noteOut = note;
        LUM_CHECK(creds.isProvider());
        LUM_CHECK_EQ(creds.provider.token, std::string(100, 'A'));
        LUM_CHECK_EQ(creds.provider.rid, std::string("000000000000000018DD01C91ED13830"));
        LUM_CHECK_EQ(creds.provider.mac, std::string("02:64:B9:9F:89:D6"));
        LUM_CHECK_EQ(creds.provider.wk, std::string("NONE0"));
        return creds.ltoken;
    };
    // Official 5-field (signed platform slot -> empty), keyed, 4-part, canonical itself.
    LUM_CHECK_EQ(normalize("code|" + token + "|" + mac + "|" + rid + "|-1961471292", nullptr), canonical);
    LUM_CHECK_EQ(normalize("name:neja|token:" + token + "|rid:" + rid + "|mac:" + mac + "|wk:NONE0", nullptr), canonical);
    LUM_CHECK_EQ(normalize(token + "|" + rid + "|" + mac + "|NONE0", nullptr), canonical);
    std::string note;
    LUM_CHECK_EQ(normalize(canonical, &note), canonical);
    LUM_CHECK_EQ(note, std::string("already canonical"));
    // Compact colon: NONE0 + real MAC detects macOS (2), the panda rule.
    const std::string compactCanon = canonical + "|platform:2";
    LUM_CHECK_EQ(normalize(mac + ":" + rid + ":NONE0:" + token, nullptr), compactCanon);
    LUM_CHECK_EQ(normalize(compactCanon, nullptr), compactCanon);
    // Malformed / bare still rejected.
    LUM_CHECK_EQ(normalize("token:x|rid:short|mac:m|wk:NONE0", nullptr), std::string());
    LUM_CHECK_EQ(normalize("just-a-plain-ltoken-string", nullptr), std::string());
}

LUM_TEST(ProviderToken, mascononKeyedSemicolonParses) {
    const std::string token(100, 'A');
    const std::string rid = "000000000000000018DD01C91ED13830";
    const std::string mac = "02:64:B9:9F:89:D6";
    const std::string wk = "0123456789abcdef0123456789abcdef";
    zephyr::bot::BotCredentials creds;
    const std::string line =
        "token:" + token + ";mac:" + mac + ";rid:" + rid + ";wk:" + wk;
    LUM_CHECK(zephyr::bot::looksLikeProviderToken(line));
    LUM_CHECK(zephyr::bot::parseProviderToken(line, creds));
    LUM_CHECK_EQ(creds.provider.token, token);
    LUM_CHECK_EQ(creds.provider.mac, mac);
    LUM_CHECK_EQ(creds.provider.rid, rid);
    LUM_CHECK_EQ(creds.provider.wk, wk);
}

LUM_TEST(ProviderToken, compactEmailPipePlatformParses) {
    // Seller export: email|mac:rid:wk:token|0. The trailing pipe carries the
    // platform. Using the email as the refresh token is what drew the HTML
    // support page ("the token refresh reply could not be read") instead of
    // a provider login.
    const std::string token(200, 'F');
    const std::string rid = "1282AA0012FFF9D14F324846FC9B43CF";
    const std::string wk = "C38C5B190AE54D1FAE584C3EACA219E5";
    const std::string mac = "85:30:07:11:4B:37";
    zephyr::bot::BotCredentials creds;
    const std::string line =
        "user@example.com|" + mac + ":" + rid + ":" + wk + ":" + token + "|0";
    LUM_CHECK(zephyr::bot::looksLikeProviderToken(line));
    LUM_CHECK(zephyr::bot::parseProviderToken(line, creds));
    LUM_CHECK_EQ(creds.provider.name, std::string("user@example.com"));
    LUM_CHECK_EQ(creds.provider.mac, mac);
    LUM_CHECK_EQ(creds.provider.rid, rid);
    LUM_CHECK_EQ(creds.provider.wk, wk);
    LUM_CHECK_EQ(creds.provider.token, token);
    LUM_CHECK_EQ(creds.provider.platform, std::string("0"));
}

LUM_TEST(ProviderToken, compactColonPlatformDoesNotBecomePartOfTheToken) {
    const std::string token = std::string(194, 'A') + "==";
    const std::string rid = "1282AA0012FFF9D14F324846FC9B43CF";
    const std::string wk = "C38C5B190AE54D1FAE584C3EACA219E5";
    const std::string mac = "85:30:07:11:4B:37";
    zephyr::bot::BotCredentials creds;
    const std::string line = "user@example.com|" + mac + ":" + rid + ":" + wk + ":" +
                             token + ":0";
    LUM_CHECK(zephyr::bot::looksLikeProviderToken(line));
    LUM_CHECK(zephyr::bot::parseProviderToken(line, creds));
    LUM_CHECK_EQ(creds.provider.token, token);
    LUM_CHECK_EQ(creds.provider.platform, std::string("0"));

    zephyr::bot::BotCredentials saved;
    saved.ltoken = "token:" + token + ":0==|rid:" + rid + "|mac:" + mac +
                   "|wk:" + wk + "|platform:0";
    LUM_CHECK(zephyr::bot::normalizeProviderToken(saved));
    LUM_CHECK_EQ(saved.provider.token, token);
    LUM_CHECK_EQ(saved.ltoken, zephyr::bot::canonicalProviderRecord(creds.provider));

    LUM_CHECK(zephyr::bot::parseProviderToken(line + "|2", creds));
    LUM_CHECK_EQ(creds.provider.token, token);
    LUM_CHECK_EQ(creds.provider.platform, std::string("2"));
}

LUM_TEST(ProviderToken, mascononColonFullParsesWithWk) {
    const std::string token(100, 'B');
    const std::string rid = "000000000000000018DD01C91ED13830";
    const std::string mac = "02:64:B9:9F:89:D6";
    const std::string wk = "0123456789abcdef0123456789abcdef";
    zephyr::bot::BotCredentials creds;
    const std::string line = "user@example.com:" + mac + ":" + rid + ":" + wk + ":" + token;
    LUM_CHECK(zephyr::bot::looksLikeProviderToken(line));
    LUM_CHECK(zephyr::bot::parseProviderToken(line, creds));
    LUM_CHECK_EQ(creds.provider.name, std::string("user@example.com"));
    LUM_CHECK_EQ(creds.provider.mac, mac);
    LUM_CHECK_EQ(creds.provider.rid, rid);
    LUM_CHECK_EQ(creds.provider.wk, wk);
    LUM_CHECK_EQ(creds.provider.token, token);
    // A real wk detects windows (0).
    LUM_CHECK_EQ(creds.provider.platform, std::string("0"));
}

LUM_TEST(ProviderToken, mascononColonNoWkFallsBackToValKey) {
    const std::string token(100, 'C');
    const std::string rid = "000000000000000018DD01C91ED13830";
    const std::string mac = "02:64:B9:9F:89:D6";
    zephyr::bot::BotCredentials creds;
    const std::string line = "user@example.com:" + mac + ":" + rid + ":" + token;
    LUM_CHECK(zephyr::bot::parseProviderToken(line, creds));
    LUM_CHECK_EQ(creds.provider.wk, std::string("40db4045f2d8c572efe8c4a060605726"));
    LUM_CHECK_EQ(creds.provider.rid, rid);
    LUM_CHECK_EQ(creds.provider.token, token);
    LUM_CHECK_EQ(creds.provider.platform, std::string("0"));
}

LUM_TEST(ProviderToken, mascononPipeMultiColumnShuffledParses) {
    const std::string token(100, 'D');
    const std::string rid = "000000000000000018DD01C91ED13830";
    const std::string mac = "02:64:B9:9F:89:D6";
    const std::string wk = "0123456789abcdef0123456789abcdef";
    zephyr::bot::BotCredentials creds;
    // Token first, growid, email, rid, mac, wk -- no fixed order.
    const std::string line = token + "|some_growid|user@example.com|" + rid + "|" + mac + "|" + wk;
    LUM_CHECK(zephyr::bot::looksLikeProviderToken(line));
    LUM_CHECK(zephyr::bot::parseProviderToken(line, creds));
    LUM_CHECK_EQ(creds.provider.token, token);
    LUM_CHECK_EQ(creds.provider.name, std::string("user@example.com"));
    LUM_CHECK_EQ(creds.provider.mac, mac);
    LUM_CHECK_EQ(creds.provider.rid, rid);
    LUM_CHECK_EQ(creds.provider.wk, wk);
}

LUM_TEST(ProviderToken, pandaFormat3EmailMacRidTokenParses) {
    const std::string token(100, 'E');
    const std::string rid = "000000000000000018DD01C91ED13830";
    const std::string mac = "02:64:B9:9F:89:D6";
    zephyr::bot::BotCredentials creds;
    const std::string line = "user@example.com|" + mac + "|" + rid + "|" + token;
    LUM_CHECK(zephyr::bot::looksLikeProviderToken(line));
    LUM_CHECK(zephyr::bot::parseProviderToken(line, creds));
    LUM_CHECK_EQ(creds.provider.token, token);
    LUM_CHECK_EQ(creds.provider.mac, mac);
    LUM_CHECK_EQ(creds.provider.rid, rid);
    LUM_CHECK_EQ(creds.provider.wk, std::string("NONE0"));
    // NONE0 + real MAC detects macOS (2).
    LUM_CHECK_EQ(creds.provider.platform, std::string("2"));
}

LUM_TEST(ProviderToken, pandaSuffixOnFormat1WinsOverDetect) {
    const std::string token(100, 'F');
    const std::string rid = "000000000000000018DD01C91ED13830";
    const std::string mac = "02:64:B9:9F:89:D6";
    const std::string wk = "0123456789abcdef0123456789abcdef";
    zephyr::bot::BotCredentials creds;
    // Format1 with |2 suffix: detect would say windows (real wk), suffix wins.
    const std::string line = "user@example.com|" + token + "|" + mac + "|" + rid + "|" + wk + "|2";
    LUM_CHECK(zephyr::bot::parseProviderToken(line, creds));
    LUM_CHECK_EQ(creds.provider.wk, wk);
    LUM_CHECK_EQ(creds.provider.platform, std::string("2"));
    zephyr::bot::BotCredentials named;
    const std::string namedLine =
        "user@example.com|" + token + "|" + mac + "|" + rid + "|" + wk + "|android";
    LUM_CHECK(zephyr::bot::parseProviderToken(namedLine, named));
    LUM_CHECK_EQ(named.provider.platform, std::string("4"));
}

LUM_TEST(ProviderToken, detectPlatformMacosAndMobile) {
    const std::string token(100, 'G');
    const std::string rid = "000000000000000018DD01C91ED13830";
    const std::string mac = "02:64:B9:9F:89:D6";
    // Compact, NONE0 + real MAC -> macOS (2); NONE0 + mobile MAC -> Android (4).
    zephyr::bot::BotCredentials creds;
    LUM_CHECK(zephyr::bot::parseProviderToken(mac + ":" + rid + ":NONE0:" + token, creds));
    LUM_CHECK_EQ(creds.provider.platform, std::string("2"));
    zephyr::bot::BotCredentials mobile;
    LUM_CHECK(zephyr::bot::parseProviderToken(
        "02:00:00:00:00:00:" + rid + ":NONE0:" + token, mobile));
    LUM_CHECK_EQ(mobile.provider.platform, std::string("4"));
    // Compact with a real wk still detects windows (0): the Kaep identity.
    zephyr::bot::BotCredentials kaep;
    const std::string wk = "0123456789abcdef0123456789abcdef";
    LUM_CHECK(zephyr::bot::parseProviderToken(mac + ":" + rid + ":" + wk + ":" + token, kaep));
    LUM_CHECK_EQ(kaep.provider.platform, std::string("0"));
}

LUM_TEST(ProviderToken, tokenCleaningExtractsAndDecodes) {
    // ?token= extraction plus %2B decode plus base64 re-pad (98 + %2B = 99
    // chars, %4 == 3, so one '=' is appended).
    const std::string rid = "000000000000000018DD01C91ED13830";
    const std::string mac = "02:64:B9:9F:89:D6";
    zephyr::bot::BotCredentials creds;
    const std::string raw = std::string(98, 'A') + "%2B";
    const std::string line =
        "token:https://login.example/?x=1&token=" + raw + "|rid:" + rid + "|mac:" + mac + "|wk:NONE0";
    LUM_CHECK(zephyr::bot::parseProviderToken(line, creds));
    LUM_CHECK_EQ(creds.provider.token, std::string(98, 'A') + "+=");
    // Lowercase escapes decode too, and %3D becomes the padding itself.
    zephyr::bot::BotCredentials lower;
    const std::string rawLower = std::string(97, 'B') + "%2f%3d";
    const std::string lineLower =
        "token:" + rawLower + "|rid:" + rid + "|mac:" + mac + "|wk:NONE0";
    LUM_CHECK(zephyr::bot::parseProviderToken(lineLower, lower));
    // 97 + '/' + '=' = 99 chars, %4 == 3 -> one more '='.
    LUM_CHECK_EQ(lower.provider.token, std::string(97, 'B') + "/==");
}

LUM_TEST(ProviderToken, nothVidSurvivesNormalize) {
    const std::string token(100, 'H');
    const std::string rid = "000000000000000018DD01C91ED13830";
    const std::string mac = "02:64:B9:9F:89:D6";
    zephyr::bot::BotCredentials creds;
    creds.ltoken = "code|" + token + "|" + mac + "|" + rid + "|2|VID123";
    std::string note;
    LUM_CHECK(zephyr::bot::normalizeProviderToken(creds, &note));
    LUM_CHECK_EQ(creds.provider.vid, std::string("VID123"));
    LUM_CHECK_EQ(creds.provider.platform, std::string("2"));
    const std::string canonical = creds.ltoken;
    LUM_CHECK(canonical.find("|vid:VID123") != std::string::npos);
    // Idempotent: normalizing the canonical form changes nothing.
    std::string note2;
    LUM_CHECK(zephyr::bot::normalizeProviderToken(creds, &note2));
    LUM_CHECK_EQ(creds.ltoken, canonical);
    LUM_CHECK_EQ(note2, std::string("already canonical"));
}

// Builds the byte shape a phone writes for one field: the name, the flag bytes,
// a little-endian uint32 length, then the value. The gap is a parameter because
// the real file varies it and the parser has to scan rather than assume.
namespace {

std::string saveDatField(const std::string& name, const std::string& value, size_t gap) {
    std::string out = name;
    out.append(gap, '\x00');
    const auto length = static_cast<uint32_t>(value.size());
    for (size_t i = 0; i < sizeof(uint32_t); ++i) {
        out.push_back(static_cast<char>((length >> (8 * i)) & 0xFF));
    }
    out += value;
    return out;
}

} // namespace

LUM_TEST(SaveDat, findsTheRefreshTokenAndIgnoresFcmToken) {
    // A token is a few hundred bytes of base64-ish text, which is what the
    // parser's length window is calibrated for.
    const std::string token(472, 'A');
    const std::string fcm(472, 'B');

    std::string blob = "growid\x00\x01\x00\x00\x00";
    // FCMToken comes FIRST and its name contains `Token`, which is the trap: a
    // naive scan returns the notification registration and the login is refused
    // for a reason nothing points at.
    blob += saveDatField("FCMToken", fcm, 5);
    blob += saveDatField("Token", token, 6);

    LUM_CHECK(zephyr::bot::looksLikeSaveDat(blob));
    LUM_CHECK_EQ(zephyr::bot::refreshTokenFromSaveDat(blob), token);

    // Every gap in the observed window parses, because the flag count is not
    // fixed across app versions.
    for (size_t gap = 5; gap <= 9; ++gap) {
        const std::string one = saveDatField("Token", token, gap);
        LUM_CHECK_EQ(zephyr::bot::refreshTokenFromSaveDat(one), token);
    }

    // A file with only an FCM token has no credential in it.
    const std::string onlyFcm = saveDatField("FCMToken", fcm, 5);
    LUM_CHECK(!zephyr::bot::looksLikeSaveDat(onlyFcm));
    LUM_CHECK(zephyr::bot::refreshTokenFromSaveDat(onlyFcm).empty());

    // A length that points past the end, and a length below the plausible floor,
    // are both rejected rather than returning garbage.
    std::string truncated = "Token";
    truncated.append(5, '\x00');
    truncated.append(3, '\x00');
    truncated.push_back('\x10'); // 0x10000000 bytes, far past the end
    LUM_CHECK(zephyr::bot::refreshTokenFromSaveDat(truncated).empty());
    LUM_CHECK(zephyr::bot::refreshTokenFromSaveDat(saveDatField("Token", "short", 5)).empty());
    LUM_CHECK(zephyr::bot::refreshTokenFromSaveDat("").empty());
}

LUM_TEST(SaveDat, theRecordItBuildsIsAProviderTokenWithNoPinnedPlatform) {
    const std::string token(472, 'C');
    const std::string blob = saveDatField("Token", token, 6);

    const std::string record = zephyr::bot::providerRecordFromSaveDat(blob);
    LUM_CHECK(!record.empty());

    zephyr::bot::BotCredentials creds;
    LUM_CHECK(zephyr::bot::looksLikeProviderToken(record));
    LUM_CHECK(zephyr::bot::parseProviderToken(record, creds));
    LUM_CHECK(creds.isProvider());
    LUM_CHECK_EQ(creds.provider.token, token);
    // NONE0 is what the server keeps for an install that has no wk.
    LUM_CHECK_EQ(creds.provider.wk, std::string("NONE0"));
    // A fresh identity per import, so two phones do not present as one device.
    LUM_CHECK_EQ(creds.provider.rid.size(), static_cast<size_t>(32));
    LUM_CHECK_EQ(creds.provider.mac.size(), static_cast<size_t>(17));
    // Left empty on purpose: the mobile default applies at login, and pinning a
    // platform here would make every imported account claim the same client.
    LUM_CHECK(creds.provider.platform.empty());

    // A blob with no token yields no record rather than a broken one.
    LUM_CHECK(zephyr::bot::providerRecordFromSaveDat("").empty());
    LUM_CHECK(zephyr::bot::providerRecordFromSaveDat("not a save.dat").empty());
}

// ---------------------------------------------------------------------------
// The Lucifer compatibility surface
// ---------------------------------------------------------------------------

#include "Game/Items/ItemDatabase.hpp"
#include "Scripting/Bindings/LuciferCompat.hpp"

namespace {

/// Runs a chunk through a loaded LuaScript and reads one global back.
/// `LuaScript::load` is what installs the bindings, so this is the only way to
/// exercise them from a test.
struct ScriptRun {
    zephyr::scripting::LuaScript script;
    zephyr::scripting::ScriptContext context;

    ScriptRun(const char* name, const std::string& source, const zephyr::game::ItemDatabase* items,
              zephyr::bot::BotManager* bots = nullptr, zephyr::bot::Bot* bot = nullptr)
        : script(name, source, zephyr::scripting::ScriptRuntimeConfig{}) {
        context.scriptName = name;
        context.items = items;
        context.bots = bots;
        // The bot the script is bound to, the way the Scripts panel binds one
        // when a script starts from a bot's page. `getBot()` and the global
        // `bot` both answer this one.
        context.bot = bot;
        loaded = script.load(context).isOk();
    }

    bool loaded = false;
    [[nodiscard]] zephyr::scripting::LuaRuntime* runtime() const { return script.runtime(); }
};

std::vector<uint8_t> seedItemsDat(uint32_t growTime) {
    protocol::ByteWriter writer;
    writer.writeU16(26);
    writer.writeU32(2);
    constexpr char key[] = "PBG892FXX982ABC*";
    const auto writeSeed = [&writer, &key](uint32_t id, uint32_t seedGrowTime) {
    writer.writeU32(id);
    writer.writeU16(0);
    writer.writeU8(game::itemType::kSeed);
    writer.writeU8(0);
    constexpr std::string_view name = "Dirt Seed";
    writer.writeU16(static_cast<uint16_t>(name.size()));
    for (size_t i = 0; i < name.size(); ++i) {
        writer.writeU8(static_cast<uint8_t>(name[i]) ^
                       static_cast<uint8_t>(key[(id % 16 + i) % 16]));
    }
    const auto string = [&writer](std::string_view value = {}) {
        writer.writeU16(static_cast<uint16_t>(value.size()));
        if (!value.empty()) writer.writeBytes(value.data(), value.size());
    };
    string("tiles_page1.rttex");
    writer.writeU32(0);
    writer.writeU8(0);
    writer.writeU32(0);
    writer.writeU8(0);
    writer.writeU8(0);
    writer.writeU8(1);
    writer.writeU8(0);
    writer.writeU8(0);
    writer.writeU8(0);
    writer.writeU32(0);
    writer.writeU8(0);
    writer.writeU16(0);
    writer.writeU8(0);
    string();
    writer.writeU32(0);
    writer.writeU32(0);
    for (int i = 0; i < 4; ++i) string();
    for (int i = 0; i < 4; ++i) writer.writeU8(0);
    writer.writeU32(0xFFFFFFFFu);
    writer.writeU32(0xFFFFFFFFu);
    writer.writeU32(0);
    writer.writeU32(seedGrowTime);
    writer.writeU16(0);
    writer.writeU16(0);
    for (int i = 0; i < 3; ++i) string();
    for (int i = 0; i < 80; ++i) writer.writeU8(0);
    string();
    for (int i = 0; i < 13; ++i) writer.writeU8(0);
    writer.writeU32(0);
    writer.writeU32(0);
    for (int i = 0; i < 25; ++i) writer.writeU8(0);
    string();
    string();
    writer.writeU32(0);
    writer.writeU32(0);
    for (int i = 0; i < 9; ++i) writer.writeU8(0);
    writer.writeU16(0);
    string("seed readiness test");
    writer.writeU32(0);
    writer.writeU8(0);
    string();
    writer.writeU32(0);
    writer.writeU8(0);
    };
    writeSeed(3, growTime);
    writeSeed(5, 0);
    return writer.take();
}

} // namespace

LUM_TEST(LuciferCompat, getInfoReadsTheCatalogueByIdAndByName) {
    // A real catalogue is not needed: loadBuiltIn is the documented fallback and
    // has stable ids, so the test does not depend on items.dat being present.
    zephyr::game::ItemDatabase items;
    items.loadBuiltIn();
    LUM_CHECK(items.loaded());

    ScriptRun run("compat-info", R"(
        byId = getInfo(2)
        byName = getInfo("Dirt")
        numericString = getInfo("2")
        missing = getInfo(999999)
        every = getInfos()
        count = 0
        for i, item in pairs(every) do count = count + 1 end
    )", &items);
    LUM_CHECK(run.loaded);

    lua_State* lua = run.runtime()->state();
    const auto field = [lua](const char* global, const char* key) -> std::string {
        lua_getglobal(lua, global);
        if (!lua_istable(lua, -1)) {
            lua_pop(lua, 1);
            return "<not a table>";
        }
        lua_getfield(lua, -1, key);
        std::string value = lua_isnumber(lua, -1)
                                ? std::to_string(static_cast<long long>(lua_tointeger(lua, -1)))
                                : std::string(lua_tostring(lua, -1) ? lua_tostring(lua, -1) : "nil");
        lua_pop(lua, 2);
        return value;
    };

    // getInfo(id) and getInfo(name) must agree, and a numeric string must not
    // silently take the name path.
    LUM_CHECK_EQ(field("byId", "id"), std::string("2"));
    LUM_CHECK_EQ(field("byName", "id"), std::string("2"));
    LUM_CHECK_EQ(field("numericString", "id"), std::string("2"));
    LUM_CHECK_EQ(field("byId", "name"), std::string("Dirt"));
    // The engine's own field names are what the table carries; a Lucifer script
    // reads `action_type`, and this test pins the existing spelling rather than
    // inventing a second one.
    LUM_CHECK(field("byId", "action_type") != std::string("nil"));

    lua_getglobal(lua, "missing");
    LUM_CHECK(lua_isnil(lua, -1));
    lua_pop(lua, 1);

    lua_getglobal(lua, "count");
    LUM_CHECK_EQ(static_cast<size_t>(lua_tointeger(lua, -1)), items.size());
    lua_pop(lua, 1);
}

LUM_TEST(LuciferCompat, anAbsentCatalogueAnswersNilInsteadOfCrashing) {
    // The context runs without an item database in every bare harness, and a
    // script calling getInfo there must get nil, not an access violation.
    ScriptRun run("compat-noitems", R"(
        info = getInfo(2)
        every = getInfos()
        count = 0
        for i, item in pairs(every) do count = count + 1 end
    )", nullptr);
    LUM_CHECK(run.loaded);

    lua_State* lua = run.runtime()->state();
    lua_getglobal(lua, "info");
    LUM_CHECK(lua_isnil(lua, -1));
    lua_pop(lua, 1);
    lua_getglobal(lua, "count");
    LUM_CHECK_EQ(lua_tointeger(lua, -1), lua_Integer{0});
    lua_pop(lua, 1);
}

LUM_TEST(LuciferCompat, readAndWriteForwardToTheSandboxedFileApi) {
    // read/write must be the engine's own file binding under Lucifer's names:
    // same sandbox, so the outside-the-directory refusal has one definition.
    ScriptRun run("compat-files", R"(
        ok = write("compat-note.txt", "hello")
        back = read("compat-note.txt")
        escaped = read("../../../../windows/win.ini")
    )", nullptr);
    LUM_CHECK(run.loaded);

    lua_State* lua = run.runtime()->state();
    lua_getglobal(lua, "back");
    const char* text = lua_tostring(lua, -1);
    // With no scriptRoot the file API refuses (nil), which is the sandbox
    // working: a script cannot read or write anything until it has a root.
    LUM_CHECK(text == nullptr || std::string(text) == "hello");
    lua_pop(lua, 1);

    lua_getglobal(lua, "escaped");
    LUM_CHECK(lua_isnil(lua, -1));
    lua_pop(lua, 1);
}

LUM_TEST(Scripting, theSandboxSwitchesRefuseWhenTheConfigurationForbidsIt) {
    // scripts.allow_file_io and scripts.allow_http were read into the runtime
    // configuration and nothing ever asked about them, so both switches did
    // nothing: a script read and wrote files, and reached the network, with
    // the permission off. The refusal is the whole point of the switch.
    zephyr::scripting::LuaScript fileScript("sandbox-file", R"(
        contents, why = file.read("note.txt")
        written, writeWhy = file.write("note.txt", "hello")
    )",
                                           zephyr::scripting::ScriptRuntimeConfig{});
    zephyr::scripting::ScriptContext fileContext;
    fileContext.scriptName = "sandbox-file";
    // A root, so only the switch can refuse: without one the file API says
    // "disabled" for a different reason.
    fileContext.scriptRoot = ".";
    fileContext.allowFileIo = false;
    LUM_CHECK(fileScript.load(fileContext).isOk());

    lua_State* lua = fileScript.runtime()->state();
    lua_getglobal(lua, "contents");
    LUM_CHECK(lua_isnil(lua, -1));
    lua_pop(lua, 1);
    lua_getglobal(lua, "why");
    const char* why = lua_tostring(lua, -1);
    LUM_CHECK(why != nullptr && std::string(why).find("disabled") != std::string::npos);
    lua_pop(lua, 1);
    lua_getglobal(lua, "written");
    // file.write answers (false, why): a boolean, not a nil.
    LUM_CHECK(lua_isboolean(lua, -1) && !lua_toboolean(lua, -1));
    lua_pop(lua, 1);

    zephyr::scripting::LuaScript httpScript("sandbox-http", R"(
        ok, why = http.get("https://example.invalid")
    )",
                                            zephyr::scripting::ScriptRuntimeConfig{});
    zephyr::scripting::ScriptContext httpContext;
    httpContext.scriptName = "sandbox-http";
    httpContext.allowHttp = false;
    LUM_CHECK(httpScript.load(httpContext).isOk());

    lua = httpScript.runtime()->state();
    lua_getglobal(lua, "ok");
    // http.get answers (false, why): a boolean, not a nil.
    LUM_CHECK(lua_isboolean(lua, -1) && !lua_toboolean(lua, -1));
    lua_pop(lua, 1);
    lua_getglobal(lua, "why");
    const char* httpWhy = lua_tostring(lua, -1);
    LUM_CHECK(httpWhy != nullptr && std::string(httpWhy).find("disabled") != std::string::npos);
    lua_pop(lua, 1);
}

LUM_TEST(LuciferCompat, addBotAcceptsTheTableFormAndRefusesTheEmptyOne) {    // addBot({name=..., token=...}) is the shape Lucifer documents. The refusal
    // paths matter more than the success one here: a bot manager that is absent
    // must be reported, not dereferenced, and a table with neither secret must
    // say so instead of creating a guest account this build cannot log in.
    ScriptRun run("compat-addbot", R"(
        id, why = addBot({ name = "nobody" })
        missingReason = why
        noManager, managerReason = addBot("someone")
    )", nullptr);
    LUM_CHECK(run.loaded);

    lua_State* lua = run.runtime()->state();
    lua_getglobal(lua, "id");
    LUM_CHECK(lua_isnil(lua, -1));
    lua_pop(lua, 1);

    lua_getglobal(lua, "missingReason");
    const char* reason = lua_tostring(lua, -1);
    // With no bot manager the refusal names that, which is checked before the
    // table is even read: a table can only be validated against a manager that
    // exists, and reporting the missing manager is the actionable answer.
    LUM_CHECK(reason != nullptr &&
              std::string(reason).find("bot manager") != std::string::npos);
    lua_pop(lua, 1);

    // The string form forwards to the engine's addBot, which reports the absent
    // manager rather than crashing.
    lua_getglobal(lua, "noManager");
    LUM_CHECK(lua_isnil(lua, -1));
    lua_pop(lua, 1);
}

LUM_TEST(LuciferCompat, addBotUsesDisplayAndRefusesCredentialsAsLabels) {
    zephyr::bot::BotManager manager(nullptr, nullptr, nullptr);
    ScriptRun run("compat-display", R"(
        account, why = addBot({
            name = "TestGrowID", display = "farm@example.invalid", password = "test-password"
        })
        refused, errorText = addBot({
            name = string.rep("sample", 20), display = "other@example.invalid",
            secret = "other@example.invalid"
        })
    )", nullptr, &manager);
    LUM_CHECK(run.loaded);
    const auto* account = manager.find("farm@example.invalid");
    LUM_CHECK(account != nullptr);
    LUM_CHECK_EQ(account->config().username, std::string("TestGrowID"));
    LUM_CHECK(manager.find("other@example.invalid") == nullptr);
    lua_getglobal(run.runtime()->state(), "errorText");
    const char* error = lua_tostring(run.runtime()->state(), -1);
    LUM_CHECK(error != nullptr && std::string(error).find("sample") == std::string::npos);
    lua_pop(run.runtime()->state(), 1);
}

LUM_TEST(LuciferCompat, executorCanAddAndFindBotsWithoutABoundBot) {
    zephyr::bot::BotManager manager(nullptr, nullptr, nullptr);
    ScriptRun run("compat-executor", R"(
        assert(getBot() == nil)
        local account, err = addBot("TestGrowID", "test-password")
        assert(account, err)
        assert(getBot("TestGrowID").name == account.name)
        assert(getBot(1).name == account.name)
        assert(getBot("missing") == nil)
        assert(getBot(2) == nil)
        assert(account:hasToken() == false)
        assert(account:isInArea(0, 0, 99, 59) == false)
        verified = true
    )", nullptr, &manager);
    LUM_CHECK(run.loaded);
    lua_getglobal(run.runtime()->state(), "verified");
    LUM_CHECK(lua_toboolean(run.runtime()->state(), -1));
    lua_pop(run.runtime()->state(), 1);
}

LUM_TEST(LuciferCompat, aRealBindingIsNeverShadowedByACompatAlias) {
    // The compatibility layer installs only what is missing. `removeColor` and
    // `getLocal` exist natively, so the aliases must leave them alone, and the
    // native addBot must remain reachable under its saved name for the adapter
    // to forward to.
    ScriptRun run("compat-no-shadow", R"(
        colored = removeColor("`4R`2G")
        nativeAddBot = type(__zephyr_addBot)
        localType = type(getLocal)
    )", nullptr);
    LUM_CHECK(run.loaded);

    lua_State* lua = run.runtime()->state();
    lua_getglobal(lua, "colored");
    LUM_CHECK_EQ(std::string(lua_tostring(lua, -1)), std::string("RG"));
    lua_pop(lua, 1);

    lua_getglobal(lua, "nativeAddBot");
    LUM_CHECK_EQ(std::string(lua_tostring(lua, -1)), std::string("function"));
    lua_pop(lua, 1);

    lua_getglobal(lua, "localType");
    LUM_CHECK_EQ(std::string(lua_tostring(lua, -1)), std::string("function"));
    lua_pop(lua, 1);
}

LUM_TEST(FleetState, publishesViewsClaimsAndScopesModules) {
    auto fleet = std::make_shared<zephyr::bot::FleetState>();

    zephyr::bot::FleetBotView a;
    a.id = 1;
    a.name = "a";
    a.inWorld = true;
    a.worldName = "FARM";
    a.x = 10;
    a.y = 5;
    fleet->upsert(a);
    zephyr::bot::FleetBotView b = a;
    b.id = 2;
    b.name = "b";
    fleet->upsert(b);

    LUM_CHECK_EQ(fleet->size(), size_t{2});
    LUM_CHECK_EQ(fleet->inWorld("FARM").size(), size_t{2});
    LUM_CHECK_EQ(fleet->inWorld("OTHER").size(), size_t{0});

    // The first claim wins; the other bot is refused the same key.
    const std::string key = zephyr::bot::objectClaimKey("FARM", 778);
    LUM_CHECK(fleet->claim(key, 1));
    LUM_CHECK(!fleet->claim(key, 2));
    LUM_CHECK(fleet->claim(key, 1)); // re-claim by the owner is true
    LUM_CHECK_EQ(fleet->owner(key).value_or(0), uint32_t{1});

    // Erasing a bot releases its claims, so a reaped bot holds nothing.
    fleet->erase(1);
    LUM_CHECK(!fleet->owner(key).has_value());
    LUM_CHECK_EQ(fleet->size(), size_t{1});

    // Module gating: fleet-wide by default, then scoped to one bot.
    zephyr::bot::AutomationConfig config;
    config.setEnabled("collect", true);
    LUM_CHECK(config.isEnabledFor("collect", 2));
    config.setScope("collect", {7});
    LUM_CHECK(config.isEnabledFor("collect", 7));
    LUM_CHECK(!config.isEnabledFor("collect", 2));
    fleet->setConfig(config);
    LUM_CHECK(fleet->config().isEnabledFor("collect", 7));
}

LUM_TEST(LoginCooldown, classifiesGameServerRefusalsLikeMori) {
    using zephyr::game::classifyGameServerRefusal;

    // The categories and waits mirror Mori bot/core.rs::logon_fail. A test that
    // pins the numbers is what keeps a "wait longer" edit from silently making
    // the account hammer the server again.
    const auto twofa = classifyGameServerRefusal("action|log\nAdvanced Account Protection");
    LUM_CHECK_EQ(twofa.seconds, uint32_t{120});
    LUM_CHECK_EQ(twofa.stop, false);
    LUM_CHECK(twofa.kind == "two_factor");

    const auto overload = classifyGameServerRefusal("action|log\nSERVER OVERLOADED");
    LUM_CHECK_EQ(overload.seconds, uint32_t{30});
    LUM_CHECK(overload.kind == "server_overload");

    const auto tooMany = classifyGameServerRefusal("Too many people logging in");
    LUM_CHECK_EQ(tooMany.seconds, uint32_t{5});
    LUM_CHECK(tooMany.kind == "too_many_logins");

    const auto maintenance = classifyGameServerRefusal("Server is undergoing maintenance");
    LUM_CHECK_EQ(maintenance.seconds, uint32_t{600});
    LUM_CHECK(maintenance.kind == "maintenance");

    const auto update = classifyGameServerRefusal("action|logon_fail\nUPDATE REQUIRED");
    LUM_CHECK_EQ(update.stop, true);
    LUM_CHECK(update.kind == "update_required");

    const auto banned = classifyGameServerRefusal("your account has been banned");
    LUM_CHECK_EQ(banned.stop, true);
    LUM_CHECK(banned.kind == "banned");

    const auto wrong = classifyGameServerRefusal("Invalid credentials");
    LUM_CHECK_EQ(wrong.stop, true);
    LUM_CHECK(wrong.kind == "wrong_credentials");

    const auto generic = classifyGameServerRefusal("action|logon_fail");
    LUM_CHECK(generic.seconds > 0);
    LUM_CHECK_EQ(generic.stop, false);

    const auto unknown = classifyGameServerRefusal("something harmless");
    LUM_CHECK_EQ(unknown.seconds, uint32_t{0});
    LUM_CHECK_EQ(unknown.stop, false);
}

LUM_TEST(BotApi, pacingSetterChangesTheBotAndPersists) {
    // bot:walkms(n) is the Lua door to the same per-bot pacing the Automation
    // tab's sliders edit: Bot::setPacing (which keeps the durable config copy in
    // step) plus BotManager::save(). The pins are the readback through
    // bot:pacing(), the persisted BotConfig, the writer of bots.json and the
    // refused range, whose message has to carry the ceiling: a script that set
    // 4000 and read back 3000 must be able to see which one won.
    TempDir dir("botapi-pacing");
    core::Storage::setDefaultRoot(dir.path());

    zephyr::game::ItemDatabase items;
    items.loadBuiltIn();
    zephyr::bot::BotManager manager(nullptr, nullptr, &items);
    const auto created = manager.create([] {
        zephyr::bot::BotConfig config;
        config.name = "pacer";
        config.username = "pacer";
        config.world = "FARM";
        return config;
    }());
    LUM_CHECK_MSG(!created.hasError(), created.error().toString().c_str());

    ScriptRun run("botapi-pacing", R"(
        local bots = getBots()
        botCount = #bots
        local b = bots[1]
        b:walkms(500)
        walkAfterSet = b:pacing().walk_ms
        b:dropms(700)
        dropAfterSet = b:pacing().inventory_ms
        badWalkOk, badWalkMsg = b:walkms(4000)
        walkStill = b:pacing().walk_ms
    )", &items, &manager);
    LUM_CHECK(run.loaded);

    lua_State* lua = run.runtime()->state();
    lua_getglobal(lua, "botCount");
    LUM_CHECK_EQ(lua_tointeger(lua, -1), lua_Integer{1});
    lua_pop(lua, 1);

    lua_getglobal(lua, "walkAfterSet");
    LUM_CHECK_EQ(lua_tointeger(lua, -1), lua_Integer{500});
    lua_pop(lua, 1);

    lua_getglobal(lua, "dropAfterSet");
    LUM_CHECK_EQ(lua_tointeger(lua, -1), lua_Integer{700});
    lua_pop(lua, 1);

    // The refusal is the same two-value shape every method answers with, and it
    // must name the ceiling rather than silently clamping.
    lua_getglobal(lua, "badWalkOk");
    LUM_CHECK(lua_toboolean(lua, -1) == 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "badWalkMsg");
    LUM_CHECK(lua_tostring(lua, -1) != nullptr &&
              std::string(lua_tostring(lua, -1)).find("3000") != std::string::npos);
    lua_pop(lua, 1);

    // The refused write changed nothing.
    lua_getglobal(lua, "walkStill");
    LUM_CHECK_EQ(lua_tointeger(lua, -1), lua_Integer{500});
    lua_pop(lua, 1);

    zephyr::bot::Bot* bot = manager.find(created.value());
    LUM_CHECK(bot != nullptr);
    LUM_CHECK_EQ(bot->config().pacing.walkMs, uint32_t{500});
    LUM_CHECK_EQ(bot->config().pacing.inventoryMs, uint32_t{700});

    // Persisted where the sliders persist: bots.json beside the run root.
    const core::Storage storage(dir.path());
    const auto document = storage.readJson(storage.path("bots/bots.json"));
    LUM_CHECK(!document.hasError());
    const core::JsonValue& entry = document.value()["bots"].asArray().front();
    LUM_CHECK_EQ(entry["pacing"].getInt("walk_ms", -1), int64_t{500});
    LUM_CHECK_EQ(entry["pacing"].getInt("inventory_ms", -1), int64_t{700});

    core::Storage::setDefaultRoot(std::string());
}

LUM_TEST(BotApi, autofarmTogglesFilterAndRange) {
    // bot:autofarm is the AutoFarm card's Enabled switch from Lua: a real task
    // toggle (queue the composite / cancelTaskNamed), not a field write -- the
    // readback is the queue, which is what the card reads too. auto_collect and
    // collect_range are config through the card's own setters, and all of it
    // persists through the same one-door save. The no-world refusal is the
    // card's own wording, because it is the same rule.
    TempDir dir("botapi-autofarm");
    core::Storage::setDefaultRoot(dir.path());

    zephyr::game::ItemDatabase items;
    items.loadBuiltIn();
    zephyr::bot::BotManager manager(nullptr, nullptr, &items);
    const auto created = manager.create([] {
        zephyr::bot::BotConfig config;
        config.name = "farmer";
        config.username = "farmer";
        config.world = "FARM";
        return config;
    }());
    LUM_CHECK_MSG(!created.hasError(), created.error().toString().c_str());

    ScriptRun run("botapi-autofarm", R"(
        local b = getBots()[1]
        noWorldOk, noWorldMsg = b:autofarm(true)
        stopIdleOk = b:autofarm(false)
        defaultCollect = b.auto_collect
        g_bot = b
    )", &items, &manager);
    LUM_CHECK(run.loaded);

    lua_State* lua = run.runtime()->state();
    lua_getglobal(lua, "noWorldOk");
    LUM_CHECK(lua_toboolean(lua, -1) == 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "noWorldMsg");
    LUM_CHECK(lua_tostring(lua, -1) != nullptr &&
              std::string(lua_tostring(lua, -1)).find("world") != std::string::npos);
    lua_pop(lua, 1);

    // Cancelling when nothing runs is the state the call asked for: ok, no error.
    lua_getglobal(lua, "stopIdleOk");
    LUM_CHECK(lua_toboolean(lua, -1) == 1);
    lua_pop(lua, 1);
    lua_getglobal(lua, "defaultCollect");
    LUM_CHECK(lua_toboolean(lua, -1) == 0);
    lua_pop(lua, 1);

    // The world arrives exactly the way world entry delivers it in the other
    // farm tests: a full 24x24 tile map through loadWorldData.
    zephyr::bot::Bot* bot = manager.find(created.value());
    LUM_CHECK(bot != nullptr);
    WorldBuilder builder;
    builder.begin("START", 24, 24, 24 * 24);
    for (int32_t y = 0; y < 24; ++y) {
        for (int32_t x = 0; x < 24; ++x) {
            WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
        }
    }
    LUM_CHECK(bot->loadWorldData(builder.finish()).isOk());

    const auto followUp = run.runtime()->run(R"(
        farmOn, farmMsg = g_bot:autofarm(true)
        running = g_bot.auto_farm
        collectOk, collectMsg = g_bot:autocollect(true)
        collectNow = g_bot.auto_collect
        rangeBefore = g_bot.collect_range
        badRangeOk, badRangeMsg = pcall(function() g_bot.collect_range = 9999 end)
        g_bot.collect_range = 2
        rangeNew = g_bot.collect_range
        farmOff = g_bot:autofarm(false)
        afterStop = g_bot.auto_farm
    )", "botapi-autofarm-2");
    LUM_CHECK_MSG(!followUp.hasError(), followUp.error().toString().c_str());

    lua_getglobal(lua, "farmOn");
    LUM_CHECK(lua_toboolean(lua, -1) == 1);
    lua_pop(lua, 1);
    lua_getglobal(lua, "running");
    LUM_CHECK(lua_toboolean(lua, -1) == 1);
    lua_pop(lua, 1);

    lua_getglobal(lua, "collectOk");
    LUM_CHECK(lua_toboolean(lua, -1) == 1);
    lua_pop(lua, 1);
    lua_getglobal(lua, "collectNow");
    LUM_CHECK(lua_toboolean(lua, -1) == 1);
    lua_pop(lua, 1);

    // The struct default, before any write.
    lua_getglobal(lua, "rangeBefore");
    LUM_CHECK_EQ(lua_tointeger(lua, -1), lua_Integer{5});
    lua_pop(lua, 1);

    // The out-of-range write is a hard refusal (its message rises as an error),
    // and the readback proves the stored value is untouched.
    lua_getglobal(lua, "badRangeOk");
    LUM_CHECK(lua_toboolean(lua, -1) == 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "badRangeMsg");
    LUM_CHECK(lua_tostring(lua, -1) != nullptr &&
              std::string(lua_tostring(lua, -1)).find("1..25") != std::string::npos);
    lua_pop(lua, 1);

    lua_getglobal(lua, "rangeNew");
    LUM_CHECK_EQ(lua_tointeger(lua, -1), lua_Integer{2});
    lua_pop(lua, 1);

    lua_getglobal(lua, "farmOff");
    LUM_CHECK(lua_toboolean(lua, -1) == 1);
    lua_pop(lua, 1);
    lua_getglobal(lua, "afterStop");
    LUM_CHECK(lua_toboolean(lua, -1) == 0);
    lua_pop(lua, 1);

    LUM_CHECK_EQ(bot->config().collectRangeTiles, int32_t{2});
    LUM_CHECK(bot->config().autoFarm.autoCollect);
    LUM_CHECK(!bot->automation()->hasTaskNamed("auto-farm"));

    const core::Storage storage(dir.path());
    const auto document = storage.readJson(storage.path("bots/bots.json"));
    LUM_CHECK(!document.hasError());
    const core::JsonValue& entry = document.value()["bots"].asArray().front();
    LUM_CHECK_EQ(entry["auto_farm"].getBool("auto_collect", false), true);
    LUM_CHECK_EQ(entry.getInt("collect_range_tiles", -1), int64_t{2});

    core::Storage::setDefaultRoot(std::string());
}

LUM_TEST(WorldApi, reportsTreeReadinessFromSeedAgeAndCatalogueGrowTime) {
    zephyr::game::ItemDatabase items;
    LUM_CHECK(items.loadFromBuffer(seedItemsDat(30)).isOk());
    bot::BotConfig config;
    config.name = "tree-api";
    bot::BotManager manager(nullptr, nullptr, &items);
    const auto created = manager.create(config);
    LUM_CHECK(created.hasValue());
    if (!created.hasValue()) return;
    bot::Bot* owner = manager.find(created.value());
    WorldBuilder builder;
    builder.begin("FARM", 6, 1, 6);
    WorldBuilder::tile(builder.writer, 3, 0, 0, game::tileFlags::kIsSeedling,
                       game::tileExtra::kSeed, {}, 29);
    WorldBuilder::tile(builder.writer, 3, 0, 0, game::tileFlags::kIsSeedling,
                       game::tileExtra::kSeed, {}, 30);
    WorldBuilder::tile(builder.writer, 2, 0, 0, 0);
    WorldBuilder::tile(builder.writer, 5, 0, 0, game::tileFlags::kIsSeedling,
                       game::tileExtra::kSeed, {}, 100000);
    WorldBuilder::tile(builder.writer, 5, 0, 0, 0, game::tileExtra::kSeed, {}, 0);
    WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
    LUM_CHECK(owner->loadWorldData(builder.finish()).isOk());

    ScriptRun run("tree-ready", R"(
        local growing = getTile(0, 0)
        local ripe = getTile(1, 0)
        local block = getTile(2, 0)
        local unknown = getTile(3, 0)
        local matureUnknownGrowTime = getTile(4, 0)
        age = growing.seed_age
        growingReady = growing:isReadyToHarvest()
        ripeReady = ripe:isReadyToHarvest()
        ripeAge = ripe.seed_age
        blockReady = block:isReadyToHarvest()
        emptyReady = getTile(5, 0):isReadyToHarvest()
        unknownReady = unknown:isReadyToHarvest()
        matureUnknownGrowTimeReady = matureUnknownGrowTime:isReadyToHarvest()
        tamperedReady = (function()
            ripe.seed_age = 0
            ripe.fg = 2
            return ripe:isReadyToHarvest()
        end)()
        legacyHarvest = ripe:canHarvest()
    )", &items, &manager, owner);
    LUM_CHECK(run.loaded);
    lua_State* lua = run.runtime()->state();
    lua_getglobal(lua, "age");
    LUM_CHECK_EQ(lua_tointeger(lua, -1), lua_Integer{29});
    lua_pop(lua, 1);
    lua_getglobal(lua, "growingReady");
    LUM_CHECK(lua_toboolean(lua, -1) == 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "ripeReady");
    LUM_CHECK(lua_toboolean(lua, -1) != 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "ripeAge");
    LUM_CHECK_EQ(lua_tointeger(lua, -1), lua_Integer{30});
    lua_pop(lua, 1);
    lua_getglobal(lua, "blockReady");
    LUM_CHECK(lua_toboolean(lua, -1) == 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "emptyReady");
    LUM_CHECK(lua_toboolean(lua, -1) == 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "legacyHarvest");
    LUM_CHECK(lua_toboolean(lua, -1) != 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "unknownReady");
    LUM_CHECK(lua_toboolean(lua, -1) == 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "matureUnknownGrowTimeReady");
    LUM_CHECK(lua_toboolean(lua, -1) != 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "tamperedReady");
    LUM_CHECK(lua_toboolean(lua, -1) != 0);
    lua_pop(lua, 1);
}

LUM_TEST(BotApi, statusSpeaksTheDocumentedVocabularyAndReconnectIsReal) {
    // The Lucifer-style farm script waits with `while bot.status ~=
    // BotStatus.online`. `bot.status` returned the BotState display name
    // ("created", "in world"), so that comparison was true forever and the
    // script never left its reconnect loop. It now answers the six documented
    // words while `bot:state()` keeps the exact engine state. auto_reconnect was
    // swallowed by __newindex; it now reaches the config.
    TempDir dir("botapi-status");
    core::Storage::setDefaultRoot(dir.path());

    zephyr::game::ItemDatabase items;
    items.loadBuiltIn();
    zephyr::bot::BotManager manager(nullptr, nullptr, &items);
    const auto created = manager.create([] {
        zephyr::bot::BotConfig config;
        config.name = "status";
        config.username = "status";
        return config;
    }());
    LUM_CHECK_MSG(!created.hasError(), created.error().toString().c_str());

    ScriptRun run("botapi-status", R"(
        local b = getBots()[1]
        statusNow = b.status
        onlineWord = BotStatus.online
        offlineWord = BotStatus.offline
        exactState = b:state()
        reconnectBefore = b.auto_reconnect
        b.auto_reconnect = false
        reconnectAfter = b.auto_reconnect
        webhookKind = type(Webhook)
        webhookNewKind = Webhook and type(Webhook.new) or "nil"
    )", &items, &manager);
    LUM_CHECK(run.loaded);

    lua_State* lua = run.runtime()->state();
    const auto stringGlobal = [lua](const char* name) -> std::string {
        lua_getglobal(lua, name);
        std::string value = lua_tostring(lua, -1) ? lua_tostring(lua, -1) : "<nil>";
        lua_pop(lua, 1);
        return value;
    };
    const auto boolGlobal = [lua](const char* name) -> bool {
        lua_getglobal(lua, name);
        const bool value = lua_toboolean(lua, -1) != 0;
        lua_pop(lua, 1);
        return value;
    };

    LUM_CHECK_EQ(stringGlobal("statusNow"), std::string("offline"));
    LUM_CHECK_EQ(stringGlobal("onlineWord"), std::string("online"));
    LUM_CHECK_EQ(stringGlobal("offlineWord"), std::string("offline"));
    // The exact state is still available under its old name.
    LUM_CHECK_EQ(stringGlobal("exactState"), std::string("created"));
    LUM_CHECK_EQ(stringGlobal("webhookKind"), std::string("table"));
    LUM_CHECK_EQ(stringGlobal("webhookNewKind"), std::string("function"));

    LUM_CHECK(boolGlobal("reconnectBefore"));
    LUM_CHECK(!boolGlobal("reconnectAfter"));
    zephyr::bot::Bot* bot = manager.find(created.value());
    LUM_CHECK(bot != nullptr);
    LUM_CHECK(!bot->config().autoReconnect);
}

LUM_TEST(BotApi, botPropertiesAreValuesAndTheGlobalBotIsTheBoundOne) {
    // The live failure: a script doing `bot.x + 1` died with "attempt to
    // perform arithmetic on a function value", and one comparing `bot.x` with
    // a number died with "attempt to compare function with number". The
    // methods table carries "x", "y", "name" and "ping" as well, and it was
    // consulted first, so every property read handed the script a function.
    TempDir dir("botapi-properties");
    core::Storage::setDefaultRoot(dir.path());

    zephyr::game::ItemDatabase items;
    items.loadBuiltIn();
    zephyr::bot::BotManager manager(nullptr, nullptr, &items);
    const auto created = manager.create([] {
        zephyr::bot::BotConfig config;
        config.name = "props";
        config.username = "props";
        return config;
    }());
    LUM_CHECK_MSG(!created.hasError(), created.error().toString().c_str());

    ScriptRun run("botapi-properties", R"(
        local b = getBots()[1]
        xKind = type(b.x)
        yKind = type(b.y)
        nameKind = type(b.name)
        statusKind = type(b.status)
        pingKind = type(b.ping)
        methodXKind = type(b:getX())
        methodYKind = type(b:getY())
        globalKind = type(bot)
        globalXKind = type(bot.x)
        globalYKind = type(bot.y)
        globalNameKind = type(bot.name)
        sameX = (bot.x == b.x) and (bot.y == b.y) and (bot.name == b.name)
        -- The arithmetic the live script does: this is what died with
        -- "attempt to perform arithmetic on a function value".
        arithmetic = b.x + 1
        compared = (b.x < 10)
    )", &items, &manager, manager.find(created.value()));
    LUM_CHECK(run.loaded);

    lua_State* lua = run.runtime()->state();
    const auto stringGlobal = [lua](const char* name) -> std::string {
        lua_getglobal(lua, name);
        std::string value = lua_tostring(lua, -1) ? lua_tostring(lua, -1) : "<nil>";
        lua_pop(lua, 1);
        return value;
    };
    const auto boolGlobal = [lua](const char* name) -> bool {
        lua_getglobal(lua, name);
        const bool value = lua_toboolean(lua, -1) != 0;
        lua_pop(lua, 1);
        return value;
    };

    // The properties are values, and the methods still answer under their own
    // names.
    LUM_CHECK_EQ(stringGlobal("xKind"), std::string("number"));
    LUM_CHECK_EQ(stringGlobal("yKind"), std::string("number"));
    LUM_CHECK_EQ(stringGlobal("nameKind"), std::string("string"));
    LUM_CHECK_EQ(stringGlobal("statusKind"), std::string("string"));
    LUM_CHECK_EQ(stringGlobal("pingKind"), std::string("number"));
    LUM_CHECK_EQ(stringGlobal("methodXKind"), std::string("number"));
    LUM_CHECK_EQ(stringGlobal("methodYKind"), std::string("number"));
    // The global `bot` is the bound bot, and it reads the same.
    LUM_CHECK_EQ(stringGlobal("globalKind"), std::string("table"));
    LUM_CHECK_EQ(stringGlobal("globalXKind"), std::string("number"));
    LUM_CHECK_EQ(stringGlobal("globalYKind"), std::string("number"));
    LUM_CHECK_EQ(stringGlobal("globalNameKind"), std::string("string"));
    LUM_CHECK(boolGlobal("sameX"));
    LUM_CHECK_EQ(stringGlobal("arithmetic"), std::string("1"));
    LUM_CHECK(boolGlobal("compared"));

    // The world object had the same defect: its methods table carries "name",
    // "width", "height" and "version", and it was consulted first, so
    // `world.name` was a function.
    zephyr::bot::Bot* bot = manager.find(created.value());
    LUM_CHECK(bot != nullptr);
    WorldBuilder builder;
    builder.begin("START", 24, 24, 24 * 24);
    for (int32_t y = 0; y < 24; ++y) {
        for (int32_t x = 0; x < 24; ++x) {
            WorldBuilder::tile(builder.writer, 0, 0, 0, 0);
        }
    }
    LUM_CHECK(bot->loadWorldData(builder.finish()).isOk());
    const auto worldRun = run.runtime()->run(R"(
        local w = getWorld()
        assert(w:isValidTile(23, 23))
        assert(not w:isValidTile(24, 23))
        worldNameKind = type(w.name)
        worldWidthKind = type(w.width)
        worldHeightKind = type(w.height)
        worldVersionKind = type(w.version)
        worldTileCountKind = type(w.tile_count)
        worldName = w.name
    )", "botapi-properties-world");
    LUM_CHECK_MSG(!worldRun.hasError(), worldRun.error().toString().c_str());
    LUM_CHECK_EQ(stringGlobal("worldNameKind"), std::string("string"));
    LUM_CHECK_EQ(stringGlobal("worldWidthKind"), std::string("number"));
    LUM_CHECK_EQ(stringGlobal("worldHeightKind"), std::string("number"));
    LUM_CHECK_EQ(stringGlobal("worldVersionKind"), std::string("number"));
    LUM_CHECK_EQ(stringGlobal("worldTileCountKind"), std::string("number"));
    LUM_CHECK_EQ(stringGlobal("worldName"), std::string("START"));
}

LUM_TEST(RotationAPI, zephyrPlanAndLuciferWorldManagerShareOneConfig) {
    TempDir dir("rotation-api");
    core::Storage::setDefaultRoot(dir.path());
    zephyr::game::ItemDatabase items;
    items.loadBuiltIn();
    zephyr::bot::BotManager manager(nullptr, nullptr, &items);
    zephyr::bot::BotConfig config;
    config.name = "rotator";
    config.username = "rotator";
    const auto created = manager.create(config);
    LUM_CHECK_MSG(!created.hasError(), created.error().toString().c_str());

    ScriptRun run("rotation-api", R"(
        local b = getBots()[1]
        configured, configureError = zephyr.rotation.configure(b, {
            farms = {"FARM1"}, seedId = 3, farmSeconds = 90
        })
        local worldManager = getWorldManager()
        worldManager:addFarm("FARM2:DOOR:2", 2)
        worldManager:addStorage("STORE:SEED", StorageType.seed, 3)
        worldManager:selectAll()
        worldCount = #worldManager.worlds
        rotationEnabled = b.rotation.enabled
        rotationStatus = b.rotation.status
        started, startError = zephyr.rotation.start(b)
    )", &items, &manager);
    LUM_CHECK(run.loaded);
    lua_State* lua = run.runtime()->state();
    lua_getglobal(lua, "configured");
    LUM_CHECK(lua_toboolean(lua, -1) != 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "started");
    LUM_CHECK(lua_toboolean(lua, -1) == 0);
    lua_pop(lua, 1);
    lua_getglobal(lua, "worldCount");
    LUM_CHECK_EQ(lua_tointeger(lua, -1), lua_Integer{1});
    lua_pop(lua, 1);
    const zephyr::bot::Bot* bot = manager.find(created.value());
    LUM_CHECK(bot != nullptr);
    LUM_CHECK_EQ(bot->config().rotationWorlds.size(), size_t{2});
    LUM_CHECK_EQ(bot->config().rotationWorlds[1], std::string("FARM2:DOOR"));
    LUM_CHECK_EQ(bot->config().rotationSeedStorageWorld, std::string("STORE:SEED"));
}

LUM_TEST_MAIN()


LUM_TEST(LuaRuntime, memoryBudgetRejectsOversizedAllocationsAndRecoversAfterCollection) {
    ScriptRuntimeConfig config; config.memoryLimitKb = 256;
    LuaRuntime runtime(config); LUM_CHECK(runtime.state() != nullptr);
    const auto rejected = runtime.run("payload = string.rep('x', 1024 * 1024)", "too-large");
    LUM_CHECK(rejected.hasError());
    LUM_CHECK(runtime.lastError().find("memory") != std::string::npos);
    LUM_CHECK(runtime.runCooperative("payload = string.rep('x', 1024 * 1024)", "cooperative-too-large").hasError());
    LUM_CHECK(!runtime.suspended());
    for (int batch = 0; batch < 20; ++batch) {
        LUM_CHECK(!runtime.run("payload = string.rep('x', 96 * 1024)", "within-cap").hasError());
        LUM_CHECK(!runtime.run("payload = nil", "release").hasError());
        lua_gc(runtime.state(), LUA_GCCOLLECT);
    }
    LUM_CHECK(lua_gc(runtime.state(), LUA_GCCOUNT) < 256);
    config.memoryLimitKb = 2048;
    runtime.setConfig(config);
    LUM_CHECK(!runtime.run("payload = string.rep('x', 1024 * 1024)", "raised-cap").hasError());
}

LUM_TEST(LuaRuntime, unlimitedMemoryAndSmallInitializationLimitsHaveDefinedBehavior) {
    ScriptRuntimeConfig unlimited; unlimited.memoryLimitKb = 0;
    LuaRuntime runtime(unlimited); LUM_CHECK(runtime.state() != nullptr);
    LUM_CHECK(!runtime.run("payload = string.rep('x', 128 * 1024)", "unlimited").hasError());
    for (const size_t kilobytes : {size_t{1}, size_t{8}, size_t{16}}) {
        ScriptRuntimeConfig tiny; tiny.memoryLimitKb = kilobytes;
        LuaRuntime bounded(tiny);
        // The allocator or protected standard-library initialization rejects it cleanly.
        LUM_CHECK(bounded.state() == nullptr);
        LUM_CHECK(bounded.run("return 1", "unavailable").hasError());
    }
}

LUM_TEST(LuaRuntime, repeatedChunksAndErrorsPreserveTheCallingStack) {
    LuaRuntime runtime;
    lua_pushinteger(runtime.state(), 42);
    for (int chunk = 0; chunk < 100; ++chunk) {
        LUM_CHECK(!runtime.run("local value = 1 + 2", "repeat").hasError());
        LUM_CHECK_EQ(lua_gettop(runtime.state()), 1);
        LUM_CHECK(runtime.run("error('expected')", "error").hasError());
        LUM_CHECK_EQ(lua_gettop(runtime.state()), 1);
        LUM_CHECK(runtime.run("local = 3", "syntax").hasError());
        LUM_CHECK_EQ(lua_gettop(runtime.state()), 1);
    }
    LUM_CHECK_EQ(lua_tointeger(runtime.state(), 1), lua_Integer{42});
    lua_pop(runtime.state(), 1);
}

LUM_TEST(LuaRuntime, syntaxErrorsUseTheLoaderStatusForBothExecutionModes) {
    LuaRuntime runtime;
    const auto regular = runtime.run("local = 3", "regular");
    LUM_CHECK(regular.hasError());
    LUM_CHECK(regular.error().code() == core::ErrorCode::LUA_SYNTAX_ERROR);
    const auto cooperative = runtime.runCooperative("local = 3", "cooperative");
    LUM_CHECK(cooperative.hasError());
    LUM_CHECK(cooperative.error().code() == core::ErrorCode::LUA_SYNTAX_ERROR);
    LUM_CHECK_EQ(lua_gettop(runtime.state()), 0);
}

LUM_TEST(LuaRuntime, restartingAfterAnInterruptRestoresTheInstructionBudget) {
    ScriptRuntimeConfig config; config.instructionBudget = 5000;
    LuaRuntime runtime(config);
    runtime.interrupt("stopped earlier");
    const auto result = runtime.run("local sum=0; for i=1,100000 do sum=sum+i end", "restart");
    LUM_CHECK(result.hasError());
    LUM_CHECK(runtime.lastError().find("instruction budget") != std::string::npos);
}


LUM_TEST(BotApi, numericInputsRejectWrappingBeforeTargetingTilesOrItems) {
    game::ItemDatabase items; items.loadBuiltIn();
    bot::BotManager bots(nullptr, nullptr, &items);
    const auto created = bots.create(bot::BotConfig{.name="numeric-validation"});
    LUM_CHECK(created.hasValue());
    auto* client = bots.find(created.value()); LUM_CHECK(client != nullptr);
    WorldBuilder world; world.begin("NUMERIC",10,10,100);
    for (int tile=0; tile<100; ++tile) WorldBuilder::tile(world.writer,0,0,0,0);
    LUM_CHECK(client->loadWorldData(world.finish()).isOk());
    client->players().setLocalPlayer(42);
    client->players().add({.netId=42,.userId=7,.name="Numeric fixture",.x=1,.y=1});
    client->inventory().applyUpdate(0,2,10);
    ScriptRun run("numeric-validation", R"(
        local b=getBot()
        local function rejects(fn)
            local ok=pcall(fn)
            assert(not ok, 'an out-of-range value reached the underlying API')
        end
        rejects(function() b:move(4294967301,1) end)
        rejects(function() b:punch(4294967301,1) end)
        rejects(function() b:place(1,1,65538) end)
        rejects(function() b:place(1,1,-65534) end)
        rejects(function() b:wear(65538) end)
        rejects(function() b:unwear(-1) end)
        rejects(function() getTile(4294967297,1) end)
        rejects(function() getItemCount(65538) end)
        rejects(function() getItem(-1) end)
        rejects(function() getInfo(4294967298) end)
        local ok,message=b:drop(-1,1)
        assert(ok==false and type(message)=='string')
        ok,message=b:drop(65538,1)
        assert(ok==false and type(message)=='string')
        ok,message=b:moveTo(2147483647,0)
        assert(ok==false and type(message)=='string')
        assert(getTile(1,1).x==1)
        assert(getItem(2).id==2 and getItemCount(2)==10)
        assert(type(b.x)=='number' and type(b.y)=='number')
    )", &items, &bots, client);
    LUM_CHECK_MSG(run.loaded, run.script.info().lastError.c_str());
    LUM_CHECK_EQ(client->localPlayer()->x,1);
    LUM_CHECK_EQ(client->localPlayer()->y,1);
    LUM_CHECK_EQ(client->inventory().countOf(2),10u);
}


LUM_TEST(BotApi, unsupportedIdentityAndAppearanceSettersNeverClaimSuccess) {
    bot::BotManager bots(nullptr,nullptr,nullptr);
    const auto created=bots.create(bot::BotConfig{.name="unsupported-setters"});
    LUM_CHECK(created.hasValue());
    auto* client=bots.find(created.value());
    ScriptRun run("unsupported-setters", R"(
        local b=getBot()
        for _,call in ipairs({
            function() return b:setSkin(2) end,
            function() return b:setCountry('id') end,
            function() return b:setMac('fixture') end,
            function() return b:setRid('fixture') end,
            function() return b:updateBot() end
        }) do
            local ok,message=call()
            assert(ok==false and type(message)=='string' and message:find('not implemented'))
        end
        local ok,message=b:setSkin(99)
        assert(ok==false and message:find('1 to 6'))
    )", nullptr,&bots,client);
    LUM_CHECK_MSG(run.loaded,run.script.info().lastError.c_str());
}

namespace {
struct TileMutationAllocator {
    lua_State* lua;
    lua_Alloc original;
    void* originalUserdata=nullptr;
    game::World& world;
    bool armed=true,changed=false;
    TileMutationAllocator(lua_State* state,game::World& source):lua(state),world(source) {
        original=lua_getallocf(lua,&originalUserdata);
        lua_setallocf(lua,allocate,this);
    }
    ~TileMutationAllocator() {lua_setallocf(lua,original,originalUserdata);}
    static void* allocate(void* userdata,void* pointer,size_t oldSize,size_t newSize) {
        auto& self=*static_cast<TileMutationAllocator*>(userdata);
        if(self.armed && newSize>0) {
            self.armed=false;
            // Emulate a network mutation exactly when Lua starts formatting its result.
            const auto guard=self.world.writeGuard();
            if(auto* tile=self.world.tile(0,0)) {tile->foreground=3;self.changed=true;}
        }
        return self.original(self.originalUserdata,pointer,oldSize,newSize);
    }
};
}

LUM_TEST(WorldApi, tileResultsUseOwnedSnapshotsBeforeLuaAllocates) {
    game::ItemDatabase items;items.loadBuiltIn();
    bot::Bot client(1,bot::BotConfig{},nullptr,&items);
    WorldBuilder map;map.begin("SNAPSHOT",1,1,1);WorldBuilder::tile(map.writer,2,0,0,0);
    LUM_CHECK(client.loadWorldData(map.finish()).isOk());
    ScriptRun run("tile-snapshot","",&items,nullptr,&client);LUM_CHECK(run.loaded);
    auto* lua=run.runtime()->state();
    for(const char* name:{"getTile","getTiles","getTilesSafe"}) {
        {const auto guard=client.world().world().writeGuard();client.world().world().tile(0,0)->foreground=2;}
        const bool single=std::string_view(name)=="getTile";
        // Prime the call frame before installing an allocator mutation point.
        lua_getglobal(lua,name);if(single){lua_pushinteger(lua,0);lua_pushinteger(lua,0);}
        LUM_CHECK_EQ(lua_pcall(lua,single?2:0,1,0),LUA_OK);lua_pop(lua,1);
        lua_getglobal(lua,name);if(single){lua_pushinteger(lua,0);lua_pushinteger(lua,0);}
        {
            TileMutationAllocator allocator(lua,client.world().world());
            LUM_CHECK_EQ(lua_pcall(lua,single?2:0,1,0),LUA_OK);
            LUM_CHECK(allocator.changed);
        }
        if(!single) lua_rawgeti(lua,-1,1);
        lua_getfield(lua,-1,"fg");
        LUM_CHECK_EQ(lua_tointeger(lua,-1),lua_Integer{2});
        lua_pop(lua,single?2:3);
        LUM_CHECK_EQ(client.world().world().tileAt(0,0).foreground,uint16_t{3});
    }
}

LUM_TEST(WorldApi, parentTileQueriesRejectMissingAndWrappingIndices) {
    game::ItemDatabase items;items.loadBuiltIn();
    bot::Bot client(1,bot::BotConfig{},nullptr,&items);
    WorldBuilder map;map.begin("PARENT",2,1,2);
    WorldBuilder::tile(map.writer,2,0,0,0);WorldBuilder::tile(map.writer,3,0,0,0);
    LUM_CHECK(client.loadWorldData(map.finish()).isOk());
    ScriptRun run("parent-validation",R"(
        local w=getWorld()
        assert(w:getTileParent({parent=0}).fg==2)
        assert(w:getTileParent({parent=4294967296})==nil)
        assert(w:getTileParent({parent=-1})==nil)
        assert(w:getTileParent({parent='not an index'})==nil)
        assert(w:getTileParent({})==nil)
    )",&items,nullptr,&client);
    LUM_CHECK_MSG(run.loaded,run.script.info().lastError.c_str());
}
