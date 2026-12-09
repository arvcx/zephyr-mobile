#include "Scripting/Bindings/UtilAPI.hpp"

#include <chrono>
#include <string>
#include <vector>

#include "Bot/Bot.hpp"
#include "Bot/BotManager.hpp"
#include "Core/Logger.hpp"
#include "Core/Version.hpp"
#include "Scripting/Bindings/BotAPI.hpp"
#include "Scripting/LuaRuntime.hpp"
#include "Scripting/ScriptContext.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

using core::LogLevel;

namespace {

ScriptContext* contextOf(lua_State* lua) { return fetchContext(lua); }

/// The runtime that owns this thread, so sleep() can ask whether it is running
/// inside the cooperative coroutine.
LuaRuntime* runtimeOf(lua_State* lua) {
    lua_getfield(lua, LUA_REGISTRYINDEX, "zephyr.runtime");
    auto* runtime = static_cast<LuaRuntime*>(lua_touserdata(lua, -1));
    lua_pop(lua, 1);
    return runtime;
}

void writeScriptLog(ScriptContext* context, LogLevel level, std::string_view message,
                    const char* source) {
    std::string line = context != nullptr ? context->scriptName : "script";
    line += ": ";
    line += message;
    auto& logger = core::Logger::instance();
    if (logger.isEnabled(level)) {
        core::LogRecord record{};
        record.level = level;
        record.subsystem = "script";
        record.source = source;
        record.message = line;
        record.time = std::chrono::system_clock::now();
        if (context != nullptr) {
            record.botId = context->botId;
            if (context->bots != nullptr && record.botId != 0) {
                record.botName = context->bots->botName(record.botId);
            } else if (context->bot != nullptr) {
                record.botId = context->bot->id();
                record.botName = context->bot->nameSnapshot();
            }
        }
        logger.submit(record);
    }
    if (context != nullptr && context->bus != nullptr) {
        context->bus->publish(std::make_shared<core::ConsoleEvent>(toString(level), line));
    }
}

int luaLog(lua_State* lua) {
    const char* levelText = luaL_optstring(lua, 1, "info");
    size_t length = 0;
    const char* message = luaL_optlstring(lua, 2, "", &length);
    LogLevel parsed = LogLevel::Info;
    static_cast<void>(core::parseLogLevel(levelText, parsed));
    writeScriptLog(contextOf(lua), parsed, std::string_view(message, length), __func__);
    return 0;
}

int luaPrint(lua_State* lua) {
    const int count = lua_gettop(lua);
    std::string joined;
    for (int i = 1; i <= count; ++i) {
        if (i > 1) {
            joined += '\t';
        }
        size_t length = 0;
        const char* text = luaL_tolstring(lua, i, &length);
        joined.append(text, length);
        lua_pop(lua, 1);
    }
    writeScriptLog(contextOf(lua), LogLevel::Info, joined, __func__);
    return 0;
}

/// sleep(ms) yields to the engine instead of blocking a thread. The main chunk
/// runs inside a coroutine, so yielding hands control back to the manager, which
/// resumes the script once the delay has passed.
///
/// A listener callback runs on the main state, where a yield is not possible:
/// blocking there would stall the whole engine, so the delay is skipped.
int luaSleep(lua_State* lua) {
    const lua_Integer milliseconds = luaL_optinteger(lua, 1, 0);
    LuaRuntime* runtime = runtimeOf(lua);
    if (runtime == nullptr || runtime->cooperativeThread() != lua) {
        ScriptContext* context = contextOf(lua);
        LUM_WARN("scripting.api",
                 "sleep(%lld) ignored: not inside the script body (%s)",
                 static_cast<long long>(milliseconds),
                 context != nullptr ? context->scriptName.c_str() : "unknown script");
        return 0;
    }
    lua_pushinteger(lua, milliseconds);
    return lua_yield(lua, 1);
}

int luaVersion(lua_State* lua) {
    lua_pushstring(lua, ZEPHYR_VERSION_STRING);
    return 1;
}

int luaNow(lua_State* lua) {
    lua_pushinteger(lua, static_cast<lua_Integer>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count()));
    return 1;
}

int luaBoundBotId(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    lua_pushinteger(lua, context == nullptr ? 0 : static_cast<lua_Integer>(context->botId));
    return 1;
}

/// Reads a string field from the table at `index`, or an empty string.
std::string tableString(lua_State* lua, int index, const char* key) {
    lua_getfield(lua, index, key);
    std::string out;
    if (lua_isstring(lua, -1)) {
        size_t length = 0;
        const char* text = lua_tolstring(lua, -1, &length);
        out.assign(text, length);
    }
    lua_pop(lua, 1);
    return out;
}

/// Splits a SylphieJS/Tempo style token line
/// (`public_key|token|mac|rid|hash|platform`, or the same without the leading
/// `@name`) into its fields. Returns the token field, and fills the rest it can
/// see. The engine only ever uses the token; the others are decoded so a pasted
/// line from a token list parses instead of being rejected as a bad Grow ID.
struct ParsedToken {
    std::string token;
    std::string mac;
    std::string rid;
    std::string platform;
};

ParsedToken parseTokenLine(const std::string& line) {
    std::vector<std::string> chunks;
    std::string current;
    for (const char ch : line) {
        if (ch == '|') {
            chunks.push_back(current);
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    chunks.push_back(current);
    // A leading "@name" segment is present in some exports; skip it when found.
    size_t base = (!chunks.empty() && !chunks.front().empty() && chunks.front().front() == '@') ? 1 : 0;
    ParsedToken out;
    if (chunks.size() >= base + 1) {
        out.token = chunks[base];
    }
    if (chunks.size() >= base + 2) {
        out.mac = chunks[base + 1];
    }
    if (chunks.size() >= base + 3) {
        out.rid = chunks[base + 2];
    }
    if (chunks.size() >= base + 5) {
        out.platform = chunks[base + 4];
    }
    return out;
}

/// addBot(details) — creates a bot that logs in with an ltoken.
///
/// `details` is a table. The ltoken may be spelled `ltoken`, `token` or
/// `secret`: the token lists in circulation use all three names for the same
/// field, and a script that pastes one should not have to translate it. A full
/// `public_key|token|mac|rid|...` line is stored whole, because the connection
/// layer splits it and uses the identity fields to refresh the token.
/// `name` names the bot and keys its stored token; when it is blank the token's
/// first segment, or a placeholder, is used. It is a label, not a credential: a
/// name containing a `|` or longer than 40 characters is refused with a warning,
/// because it would put the token itself into bots.json and into every log line
/// the bot writes. `mac`, `rid`, `platform` are accepted so a copied token-list
/// entry parses, and ignored where the token already carries identity.
///
/// Returns the new bot as a script object, so `bot:connect()` and the rest of
/// the bot methods work on the result straight away (`bot.id` is the id the
/// Bots page shows), or nil plus an error string. It runs on the script's
/// cooperative thread, so a script can `addBot` then `sleep`, which is what a
/// token-list importer needs.
int luaAddBot(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    if (context == nullptr || context->bots == nullptr) {
        lua_pushnil(lua);
        lua_pushstring(lua, "no bot manager is available to this script");
        return 2;
    }
    if (!lua_istable(lua, 1)) {
        lua_pushnil(lua);
        lua_pushstring(lua, "addBot expects a table of bot details");
        return 2;
    }

    std::string name = tableString(lua, 1, "name");
    // Three spellings for the same credential. `secret` is what the Lucifer-era
    // token lists call it.
    std::string raw = tableString(lua, 1, "ltoken");
    if (raw.empty()) {
        raw = tableString(lua, 1, "token");
    }
    if (raw.empty()) {
        raw = tableString(lua, 1, "secret");
    }
    if (raw.empty()) {
        lua_pushnil(lua);
        lua_pushstring(lua, "addBot needs an 'ltoken', 'token' or 'secret' field");
        return 2;
    }

    // The name is a label: it is written to bots.json and printed at the head of
    // every line this bot logs. A token pasted into it is therefore persisted in
    // the clear and shown on screen, which is exactly what storing the token in
    // the secure store avoids. Refuse it and say what to do instead.
    if (name.find('|') != std::string::npos || name.size() > 40) {
        const std::string message =
            "addBot: 'name' is the bot's label, not the token (" + std::to_string(name.size()) +
            " characters). Use the entry's @name as the name and pass the token as 'ltoken'.";
        lua_pushnil(lua);
        lua_pushlstring(lua, message.data(), message.size());
        LUM_LOG("script", LogLevel::Warn, "%s", message.c_str());
        return 2;
    }

    ParsedToken parsed = parseTokenLine(raw);
    // The whole line is stored, not just the token field: the connection layer
    // splits `token|rid|mac|wk` and uses the identity fields to refresh the
    // token. Keeping only the first field here would throw that identity away.
    const std::string& ltoken = raw;

    if (name.empty()) {
        // Fall back to the grow-id segment of a token line, then to a unique
        // placeholder: "token_bot", then "token_bot2", ... so a script that only
        // set `token` still produces a named bot and a second one cannot collide
        // with the first (name or credential key).
        name = parsed.token.empty() ? std::string() : parsed.token;
        if (name.empty() || name == ltoken) {
            name = context->bots->uniqueTokenBotName();
        }
    }

    bot::BotConfig config;
    config.name = name;
    config.username = name;
    const core::Result<uint32_t> created = context->bots->createFromToken(name, ltoken, config);
    if (created.hasError()) {
        lua_pushnil(lua);
        const std::string message = created.error().toString();
        lua_pushlstring(lua, message.data(), message.size());
        return 2;
    }
    // A bot object, not the bare id. The importers in circulation call methods
    // on the result immediately (`bot:getConsole()`, `bot:connect()`), and a
    // number made that an "attempt to index a number value" error.
    pushObject(lua, kBotMetatableName, static_cast<int>(created.value()));
    return 1;
}

void registerFunction(lua_State* lua, const char* name, lua_CFunction function) {
    lua_pushcfunction(lua, function);
    lua_setglobal(lua, name);
}

/// Shared body for after(ms, fn) and every(ms, fn). The timer is appended to the
/// registry table; LuaRuntime::runDueTimers fires it. Returns an integer handle
/// the script can pass to stopTimer(), or nil on a bad argument.
int registerTimer(lua_State* lua, bool repeating) {
    const lua_Integer delay = luaL_optinteger(lua, 1, 0);
    // The function may be argument 1 or 2 depending on call order (SylphieJS
    // uses (ms, fn); some scripts pass (fn, ms)).
    int fnIndex = 2;
    if (lua_isfunction(lua, 1)) {
        fnIndex = 1;
    }
    if (!lua_isfunction(lua, fnIndex)) {
        lua_pushnil(lua);
        return 1;
    }
    const uint64_t now = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    lua_getfield(lua, LUA_REGISTRYINDEX, "zephyr.timers");
    if (!lua_istable(lua, -1)) {
        lua_pop(lua, 1);
        lua_pushnil(lua);
        return 1;
    }
    const lua_Integer handle = luaL_len(lua, -1) + 1;
    lua_newtable(lua);
    lua_pushvalue(lua, fnIndex);
    lua_setfield(lua, -2, "fn");
    lua_pushinteger(lua, static_cast<lua_Integer>(now + static_cast<uint64_t>(delay < 0 ? 0 : delay)));
    lua_setfield(lua, -2, "due");
    lua_pushinteger(lua, delay);
    lua_setfield(lua, -2, "interval");
    // Whether the timer repeats, kept separately from the interval: `every(0, f)`
    // repeats with an interval of 0, which is indistinguishable from a one shot
    // if the interval is all that is stored. runDueTimers needs the difference.
    lua_pushboolean(lua, repeating ? 1 : 0);
    lua_setfield(lua, -2, "repeat");
    lua_pushboolean(lua, 0);
    lua_setfield(lua, -2, "dead");
    lua_seti(lua, -2, handle);
    lua_pop(lua, 1);
    lua_pushinteger(lua, handle);
    return 1;
}

int luaAfter(lua_State* lua) { return registerTimer(lua, false); }
int luaEvery(lua_State* lua) { return registerTimer(lua, true); }

/// stopTimer(handle) marks a timer dead so runDueTimers skips it.
int luaStopTimer(lua_State* lua) {
    lua_getfield(lua, LUA_REGISTRYINDEX, "zephyr.timers");
    if (lua_istable(lua, -1)) {
        lua_geti(lua, -1, luaL_checkinteger(lua, 1));
        if (lua_istable(lua, -1)) {
            lua_pushboolean(lua, 1);
            lua_setfield(lua, -2, "dead");
        }
        lua_pop(lua, 1);
    }
    lua_pop(lua, 1);
    return 0;
}

/// removeColor(text) — strips Growtopia colour codes (`\`4`, `` `w `` style: a
/// backtick or grave followed by one hex/letter) from a string.
int luaRemoveColor(lua_State* lua) {
    size_t length = 0;
    const char* text = luaL_checklstring(lua, 1, &length);
    std::string out;
    out.reserve(length);
    for (size_t i = 0; i < length; ++i) {
        const char ch = text[i];
        if ((ch == '`' || ch == '\x60' || ch == '\\') && i + 1 < length) {
            ++i; // consume the colour selector that follows
            continue;
        }
        out.push_back(ch);
    }
    lua_pushlstring(lua, out.data(), out.size());
    return 1;
}

/// runThread(fn, ...) — SylphieJS runs `fn` in its own cooperative coroutine.
/// This engine's runtime has a single cooperative thread (one script body), so a
/// true second thread cannot be spawned here. Rather than silently drop the
/// callback, it is invoked immediately with the arguments, which is correct for
/// the common case of a one-shot body and never loses the work.
int luaRunThread(lua_State* lua) {
    luaL_checktype(lua, 1, LUA_TFUNCTION);
    const int arguments = lua_gettop(lua) - 1;
    lua_pushvalue(lua, 1);
    if (arguments > 0) {
        lua_insert(lua, 2);
    }
    if (lua_pcall(lua, arguments, 0, 0) != LUA_OK) {
        const char* message = lua_tostring(lua, -1);
        lua_pushstring(lua, "info");
        lua_pushfstring(lua, "runThread callback error: %s", message != nullptr ? message : "?");
        return luaLog(lua);
    }
    return 0;
}

/// getProxyManager() — the reported proxy mode, mirroring SylphieJS. This engine
/// does not expose a live proxy manager to scripts, so the mode is the bot's own
/// configuration fact: proxied or direct.
int luaGetProxyManager(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    const bool proxied = context != nullptr && context->bot != nullptr &&
                         !context->bot->snapshot().activeProxy.empty();
    lua_newtable(lua);
    lua_pushstring(lua, proxied ? "socks5" : "none");
    lua_setfield(lua, -2, "mode");
    const std::string label =
        proxied ? context->bot->snapshot().activeProxy : std::string("direct");
    lua_pushlstring(lua, label.data(), label.size());
    lua_setfield(lua, -2, "label");
    return 1;
}

/// clearConsole() — empties the bound bot's log ring (Mori spelling).
int luaClearConsole(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    if (context != nullptr && context->bot != nullptr) {
        context->bot->clearLog();
    }
    return 0;
}

/// Installs an enum table: a name -> its own string, so both `Platform.macos`
/// and comparing against "macos" work, the way SylphieJS scripts use them.
void installEnumTable(lua_State* lua, const char* tableName,
                      std::initializer_list<const char*> names) {
    lua_newtable(lua);
    for (const char* name : names) {
        lua_pushstring(lua, name);
        lua_setfield(lua, -2, name);
    }
    lua_setglobal(lua, tableName);
}

} // namespace

void installUtilApi(lua_State* lua) {
    registerFunction(lua, "log", luaLog);
    registerFunction(lua, "print", luaPrint);
    registerFunction(lua, "sleep", luaSleep);
    registerFunction(lua, "zephyrVersion", luaVersion);
    registerFunction(lua, "now", luaNow);
    registerFunction(lua, "getBotId", luaBoundBotId);
    registerFunction(lua, "addBot", luaAddBot);
    registerFunction(lua, "removeColor", luaRemoveColor);
    registerFunction(lua, "runThread", luaRunThread);
    registerFunction(lua, "getProxyManager", luaGetProxyManager);
    // Timers, SylphieJS style: after(ms, fn) fires once, every(ms, fn) repeats,
    // stopTimer(handle) cancels. Driven from LuaRuntime::runDueTimers.
    registerFunction(lua, "after", luaAfter);
    registerFunction(lua, "every", luaEvery);
    registerFunction(lua, "stopTimer", luaStopTimer);
    registerFunction(lua, "clearConsole", luaClearConsole);
    // SylphieJS/Mori aliases: chat() is say(), world() is join/warp, position()
    // is the local player's tile. They are registered in BotAPI/WorldAPI where
    // the bot is reachable; clearConsole lives here because it needs only the
    // context.

    // Enums a SylphieJS script reads. They are plain name -> string tables, so
    // `Platform.macos` is "macos" and a comparison against the literal holds.
    installEnumTable(lua, "Platform", {"windows", "android", "macos", "linux", "unknown"});
    installEnumTable(lua, "BotStatus",
                     {"offline", "connecting", "online", "wrong_password", "maintenance",
                      "captcha_requested", "suspended", "error"});
    installEnumTable(lua, "Proxy", {"none", "http", "https", "socks5"});
    installEnumTable(lua, "VariantType",
                     {"float", "string", "vec2", "vec3", "uint", "entity", "component", "rect",
                      "int"});
    // Event keys are the names the dispatcher already accepts (listen/parseLuaEvent
    // aliases included), so addEvent(Event.game_message, fn) resolves.
    installEnumTable(lua, "Event",
                     {"packet", "world_enter", "world_join", "world_leave", "bot_connect",
                      "connect", "bot_disconnect", "disconnect", "console", "tick", "player_join",
                      "player_leave", "chat", "game_message", "tile_change"});

    // The coroutine library stays available: scripts may spawn their own
    // coroutines, and sleep() yields the main chunk's one.
    lua_pushboolean(lua, 1);
    lua_setglobal(lua, "__zephyr_cooperative");
}

} // namespace zephyr::scripting
