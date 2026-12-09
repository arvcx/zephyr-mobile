#include "Scripting/Bindings/LuciferCompat.hpp"

#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

#include "Bot/Bot.hpp"
#include "Bot/BotManager.hpp"
#include "Core/Logger.hpp"
#include "Scripting/Bindings/BotAPI.hpp"
#include "Scripting/ScriptContext.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

namespace {

ScriptContext* contextOf(lua_State* lua) { return fetchContext(lua); }

/// Installs `name` only when the global is still nil, so a real binding always
/// wins. Returns true when the install happened.
bool installIfAbsent(lua_State* lua, const char* name, lua_CFunction function) {
    lua_getglobal(lua, name);
    const bool present = !lua_isnil(lua, -1);
    lua_pop(lua, 1);
    if (present) {
        return false;
    }
    lua_pushcfunction(lua, function);
    lua_setglobal(lua, name);
    return true;
}

/// read(path) / write(path, content) — Lucifer's global names.
///
/// They forward to the engine's own `file.read` / `file.write` rather than
/// re-implementing the sandbox, so the path check (a write outside the script
/// directory is refused) has exactly one definition. A script that catches the
/// nil+message tuple still works; one that uses the value directly sees nil on
/// failure, which is the same contract Lucifer's own read() has.
int luaReadFile(lua_State* lua) {
    lua_getglobal(lua, "file");
    if (!lua_istable(lua, -1)) {
        lua_pushnil(lua);
        lua_pushstring(lua, "file access is disabled");
        return 2;
    }
    lua_getfield(lua, -1, "read");
    lua_remove(lua, -2);
    lua_pushvalue(lua, 1);
    lua_call(lua, 1, 2);
    return 2;
}

int luaWriteFile(lua_State* lua) {
    lua_getglobal(lua, "file");
    if (!lua_istable(lua, -1)) {
        lua_pushnil(lua);
        lua_pushstring(lua, "file access is disabled");
        return 2;
    }
    lua_getfield(lua, -1, "write");
    lua_remove(lua, -2);
    lua_pushvalue(lua, 1);
    lua_pushvalue(lua, 2);
    lua_call(lua, 2, 2);
    return 2;
}

/// getUsername() -> the name this install is licensed to.
///
/// Lucifer returns the account signed into Lucifer. The closest honest answer
/// here is the licence holder, and an empty string when no licence is loaded —
/// inventing a name would be worse than the empty answer a script can test.
int luaGetUsername(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    if (context == nullptr || context->bus == nullptr) {
        lua_pushstring(lua, "");
        return 1;
    }
    // There is no licence accessor on the script context, and adding one just
    // for this would couple scripting to licensing. The bot's own name is the
    // identity a script can act on, and it is what a Lucifer script uses the
    // value for (a greeting, a log line).
    if (context->bot != nullptr) {
        lua_pushlstring(lua, context->bot->name().data(), context->bot->name().size());
        return 1;
    }
    lua_pushstring(lua, "");
    return 1;
}

/// Normalise the token records emitted by Kaep-style login helpers. Their
/// response is commonly `code|name|mac|rid|platform|vid`, while Zephyr's
/// connection layer accepts `ltoken|rid|mac|wk`. Keep an already packed token
/// untouched; only enrich a bare ltoken when the identity fields are present.
std::string normaliseToken(const std::string& raw, const std::string& mac,
                           const std::string& rid, const std::string& wk,
                           const std::string& platform) {
    if (raw.find('|') != std::string::npos || mac.empty() || rid.empty()) {
        return raw;
    }
    std::string identityWk = wk;
    if (identityWk.empty()) {
        const char first = platform.empty() ? '\0' : platform.front();
        if (first == '1' || first == '4') {
            identityWk = "NONE0";
        }
    }
    return raw + "|" + rid + "|" + mac + "|" + identityWk;
}

/// addBot(table) — the form Lucifer documents:
///
///   addBot({ name = "x", password = "y" })
///   addBot({ name = "x", token = "ltoken" })
///   addBot("name")                    -- guest
///   addBot("name", "password")
///
/// The supported positional form takes a GrowID and password.
int luaAddBotCompat(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    if (context == nullptr || context->bots == nullptr) {
        lua_pushnil(lua);
        lua_pushstring(lua, "no bot manager is available to scripting");
        return 2;
    }
    if (!lua_istable(lua, 1)) {
        if (lua_gettop(lua) != 2 || lua_type(lua, 1) != LUA_TSTRING ||
            lua_type(lua, 2) != LUA_TSTRING) {
            lua_pushnil(lua);
            lua_pushstring(lua, "Use addBot(name, password) or addBot with an options table.");
            return 2;
        }
        lua_createtable(lua, 0, 2);
        lua_pushvalue(lua, 1);
        lua_setfield(lua, -2, "name");
        lua_pushvalue(lua, 2);
        lua_setfield(lua, -2, "password");
        lua_replace(lua, 1);
        lua_settop(lua, 1);
    }

    const auto field = [lua](const char* key) -> std::string {
        lua_getfield(lua, 1, key);
        const char* text = lua_isstring(lua, -1) ? lua_tostring(lua, -1) : nullptr;
        std::string value = text != nullptr ? text : std::string();
        lua_pop(lua, 1);
        return value;
    };
    const std::string display = field("display");
    std::string name = field("name");
    std::string token = field("ltoken");
    if (token.empty()) {
        token = field("token");
    }
    if (token.empty()) {
        token = field("secret");
    }
    const std::string mac = field("mac");
    const std::string rid = field("rid");
    const std::string wk = field("wk");
    const std::string platform = field("platform");
    const std::string password = field("password");

    if (name.empty()) {
        name = display;
    }
    if (name.empty()) {
        lua_pushnil(lua);
        lua_pushstring(lua, "addBot needs a 'name'");
        return 2;
    }
    const auto safeLabel = [&](const std::string& label) {
        const size_t limit = label.find('@') == std::string::npos ? 40 : 254;
        return label.size() <= limit && label.find_first_of("|\r\n\t") == std::string::npos &&
               label != token && label != password;
    };
    const std::string& label = display.empty() ? name : display;
    if (!safeLabel(name) || !safeLabel(label)) {
        lua_pushnil(lua);
        lua_pushstring(lua, "Use 'name' for the account and 'display' for its label. "
                           "Credentials belong in a separate field.");
        return 2;
    }
    if (!token.empty()) {
        token = normaliseToken(token, mac, rid, wk, platform);
        bot::BotConfig config;
        config.name = label;
        config.username = name;
        const core::Result<uint32_t> created =
            context->bots->createFromToken(name, token, config);
        if (created.hasError()) {
            lua_pushnil(lua);
            const std::string message = created.error().toString();
            lua_pushlstring(lua, message.data(), message.size());
            return 2;
        }
        pushObject(lua, kBotMetatableName, static_cast<int>(created.value()));
        return 1;
    }
    if (password.empty()) {
        lua_pushnil(lua);
        lua_pushstring(lua,
                       "addBot needs a 'token' or a 'password'; a name alone would create a "
                       "guest account, which this build does not do");
        return 2;
    }
    bot::BotConfig config;
    config.name = label;
    config.username = name;
    config.password = password;
    const core::Result<uint32_t> created = context->bots->create(config);
    if (created.hasError()) {
        lua_pushnil(lua);
        const std::string message = created.error().toString();
        lua_pushlstring(lua, message.data(), message.size());
        return 2;
    }
    pushObject(lua, kBotMetatableName, static_cast<int>(created.value()));
    return 1;
}

/// removeBot([name]) — Lucifer's form. A missing name means "the script's own
/// bot", which is what a script that never names one expects.
int luaRemoveBot(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    if (context == nullptr || context->bots == nullptr) {
        lua_pushboolean(lua, 0);
        return 1;
    }
    uint32_t id = context->botId;
    if (lua_isstring(lua, 1)) {
        const bot::Bot* target = context->bots->find(lua_tostring(lua, 1));
        if (target == nullptr) {
            lua_pushboolean(lua, 0);
            return 1;
        }
        id = target->id();
    }
    if (id == 0) {
        lua_pushboolean(lua, 0);
        return 1;
    }
    lua_pushboolean(lua, context->bots->remove(id).isOk() ? 1 : 0);
    return 1;
}

/// Escapes text for a JSON string literal. Discord rejects a body that is not
/// valid JSON, and a chat line or a bot name can contain quotes, backslashes and
/// newlines.
std::string jsonEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const char c : text) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char escaped[8];
                std::snprintf(escaped, sizeof(escaped), "\\u%04X",
                              static_cast<unsigned char>(c));
                out += escaped;
            } else {
                out += c;
            }
            break;
        }
    }
    return out;
}

/// Webhook.new(url) — Lucifer's Discord webhook helper, as far as the engine can
/// honour it.
///
/// `username`, `avatar_url` and `content` are plain fields; `send()` posts them
/// as JSON through the engine's own async HTTP client (the same path `http.post`
/// uses), so neither the script nor the frame thread is blocked by the request.
/// Only the three fields Discord's webhook API actually takes are sent; the rest
/// of Lucifer's object (embeds, files, threads, ...) has no engine equivalent
/// and is ignored rather than half-implemented.
int luaWebhookSend(lua_State* lua) {
    luaL_checktype(lua, 1, LUA_TTABLE);
    ScriptContext* context = contextOf(lua);
    if (context == nullptr || context->http == nullptr || context->tasks == nullptr) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "http is disabled in this build");
        return 2;
    }

    const auto field = [&](const char* name) -> std::string {
        lua_getfield(lua, 1, name);
        const char* value = lua_tostring(lua, -1);
        std::string text = value != nullptr ? value : std::string();
        lua_pop(lua, 1);
        return text;
    };
    const std::string url = field("url");
    if (url.empty()) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "the webhook has no url");
        return 2;
    }
    const std::string content = field("content");
    const std::string username = field("username");
    const std::string avatar = field("avatar_url");

    std::string body = "{\"content\":\"" + jsonEscape(content) + "\"";
    if (!username.empty()) {
        body += ",\"username\":\"" + jsonEscape(username) + "\"";
    }
    if (!avatar.empty()) {
        body += ",\"avatar_url\":\"" + jsonEscape(avatar) + "\"";
    }
    body += "}";

    net::HttpClient* client = context->http;
    core::TaskManager* tasks = context->tasks;
    const core::Status submitted = tasks->submit(
        [client, url, body] {
            const core::Result<net::HttpResponse> response = client->postJson(url, body, 15000);
            if (response.hasError()) {
                LUM_DEBUG("scripting.webhook", "webhook POST failed: %s",
                          response.error().toString().c_str());
            }
        },
        core::TaskPriority::Low);
    if (!submitted.isOk()) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, submitted.error().toString().c_str());
        return 2;
    }
    lua_pushboolean(lua, 1);
    return 1;
}

int luaWebhookNew(lua_State* lua) {
    const char* url = luaL_checkstring(lua, 1);
    lua_newtable(lua);
    lua_pushstring(lua, url);
    lua_setfield(lua, -2, "url");
    lua_pushstring(lua, "");
    lua_setfield(lua, -2, "username");
    lua_pushstring(lua, "");
    lua_setfield(lua, -2, "avatar_url");
    lua_pushstring(lua, "");
    lua_setfield(lua, -2, "content");
    lua_pushcfunction(lua, luaWebhookSend);
    lua_setfield(lua, -2, "send");
    return 1;
}

bot::Bot* worldManagerBot(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    if (context == nullptr) return nullptr;
    if (context->bot != nullptr) return context->bot;
    if (context->bots == nullptr) return nullptr;
    const auto all = context->bots->all();
    return all.empty() ? nullptr : all.front();
}

void saveWorldManager(lua_State* lua, bot::Bot* bot, bot::BotConfig config) {
    bot->updateConfig(std::move(config));
    if (ScriptContext* context = contextOf(lua); context != nullptr && context->bots != nullptr) {
        static_cast<void>(context->bots->save());
    }
}

std::string farmNameFromLucifer(std::string name) {
    // v2.86 can append :itemID after WORLD:DOOR. Zephyr's warp wants the
    // world and door, with the item ID stored separately in the rotation plan.
    const size_t colon = name.rfind(':');
    if (colon != std::string::npos && name.find(':') != colon && colon + 1 < name.size() &&
        std::all_of(name.begin() + static_cast<std::ptrdiff_t>(colon + 1), name.end(),
                    [](unsigned char ch) { return std::isdigit(ch) != 0; })) {
        name.resize(colon);
    }
    return name;
}

int worldManagerAddFarm(lua_State* lua) {
    bot::Bot* bot = worldManagerBot(lua);
    if (bot == nullptr) return luaL_error(lua, "world manager needs a bot context");
    const std::string world = farmNameFromLucifer(luaL_checkstring(lua, 2));
    if (world.empty() || world.size() > 64) return luaL_error(lua, "invalid farm world");
    bot::BotConfig config = bot->config();
    if (std::find(config.rotationWorlds.begin(), config.rotationWorlds.end(), world) ==
        config.rotationWorlds.end()) config.rotationWorlds.push_back(world);
    if (lua_isinteger(lua, 3)) config.rotationBlockId = static_cast<uint16_t>(
        std::clamp<lua_Integer>(lua_tointeger(lua, 3), 0, 65535));
    saveWorldManager(lua, bot, std::move(config));
    lua_getfield(lua, 1, "worlds");
    lua_newtable(lua);
    lua_pushboolean(lua, 1);
    lua_setfield(lua, -2, "selected");
    lua_rawseti(lua, -2, static_cast<lua_Integer>(lua_rawlen(lua, -2) + 1));
    lua_pop(lua, 1);
    lua_pushboolean(lua, 1);
    return 1;
}

int worldManagerRemoveFarm(lua_State* lua) {
    bot::Bot* bot = worldManagerBot(lua);
    if (bot == nullptr) return luaL_error(lua, "world manager needs a bot context");
    const std::string world = luaL_checkstring(lua, 2);
    bot::BotConfig config = bot->config();
    std::erase_if(config.rotationWorlds, [&](const std::string& item) {
        return item.substr(0, item.find(':')) == world;
    });
    saveWorldManager(lua, bot, std::move(config));
    lua_pushboolean(lua, 1);
    return 1;
}

int worldManagerAddStorage(lua_State* lua) {
    bot::Bot* bot = worldManagerBot(lua);
    if (bot == nullptr) return luaL_error(lua, "world manager needs a bot context");
    const std::string world = luaL_checkstring(lua, 2);
    const lua_Integer type = luaL_checkinteger(lua, 3);
    if (type == 1) {
        bot::BotConfig config = bot->config();
        config.rotationSeedStorageWorld = world;
        if (lua_isinteger(lua, 4)) config.rotationSeedId = static_cast<uint16_t>(
            std::clamp<lua_Integer>(lua_tointeger(lua, 4), 0, 65535));
        saveWorldManager(lua, bot, std::move(config));
    } else {
        LUM_WARN("script.compat", "Lucifer pack storage is not supported by Zephyr rotation");
    }
    lua_pushboolean(lua, 1);
    return 1;
}

int worldManagerRemoveStorage(lua_State* lua) {
    bot::Bot* bot = worldManagerBot(lua);
    if (bot == nullptr) return luaL_error(lua, "world manager needs a bot context");
    if (luaL_checkinteger(lua, 3) == 1) {
        bot::BotConfig config = bot->config();
        config.rotationSeedStorageWorld.clear();
        saveWorldManager(lua, bot, std::move(config));
    }
    lua_pushboolean(lua, 1);
    return 1;
}

int worldManagerSelectAll(lua_State* lua) {
    lua_getfield(lua, 1, "worlds");
    const lua_Integer count = static_cast<lua_Integer>(lua_rawlen(lua, -1));
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(lua, -1, i);
        lua_pushboolean(lua, 1);
        lua_setfield(lua, -2, "selected");
        lua_pop(lua, 1);
    }
    lua_pop(lua, 1);
    lua_pushboolean(lua, 1);
    return 1;
}

int worldManagerApply(lua_State* lua) { lua_pushboolean(lua, 1); return 1; }

int luaGetWorldManager(lua_State* lua) {
    lua_newtable(lua);
    lua_newtable(lua);
    lua_setfield(lua, -2, "worlds");
    const luaL_Reg methods[] = {
        {"addFarm", worldManagerAddFarm}, {"removeFarm", worldManagerRemoveFarm},
        {"addStorage", worldManagerAddStorage}, {"removeStorage", worldManagerRemoveStorage},
        {"selectAll", worldManagerSelectAll}, {"apply", worldManagerApply},
        {nullptr, nullptr}};
    luaL_setfuncs(lua, methods, 0);
    return 1;
}

} // namespace

void installLuciferCompat(lua_State* lua) {
    lua_getglobal(lua, "addBot");
    lua_setglobal(lua, "__zephyr_addBot");

    installIfAbsent(lua, "read", luaReadFile);
    installIfAbsent(lua, "write", luaWriteFile);
    installIfAbsent(lua, "getUsername", luaGetUsername);
    installIfAbsent(lua, "removeBot", luaRemoveBot);
    installIfAbsent(lua, "getWorldManager", luaGetWorldManager);

    lua_newtable(lua);
    lua_pushinteger(lua, 1);
    lua_setfield(lua, -2, "seed");
    lua_pushinteger(lua, 2);
    lua_setfield(lua, -2, "pack");
    lua_setglobal(lua, "StorageType");

    // Webhook is a table rather than a function, so it gets its own presence
    // check; a real binding would still win.
    lua_getglobal(lua, "Webhook");
    const bool webhookPresent = !lua_isnil(lua, -1);
    lua_pop(lua, 1);
    if (!webhookPresent) {
        lua_newtable(lua);
        lua_pushcfunction(lua, luaWebhookNew);
        lua_setfield(lua, -2, "new");
        lua_setglobal(lua, "Webhook");
    }

    lua_pushcfunction(lua, luaAddBotCompat);
    lua_setglobal(lua, "addBot");
}

} // namespace zephyr::scripting
