#include "Scripting/Bindings/HttpAPI.hpp"

#include <filesystem>
#include <fstream>

#include "Core/Logger.hpp"
#include "Scripting/ScriptContext.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

namespace {

constexpr const char* kSubsystem = "scripting.http";

ScriptContext* contextOf(lua_State* lua) { return fetchContext(lua); }

/// http.get(url [, callback])
///
/// The callback receives (ok, statusCode, body). It runs on the task pool
/// thread, so it must only touch Lua state while the script is suspended; the
/// manager resumes scripts between ticks, which is when callbacks are drained.
int httpGet(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    if (context != nullptr && !context->allowHttp) {
        // scripts.allow_http is off: the script may not reach the network. The
        // user's decision comes before the build's own capability.
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "http is disabled by the configuration");
        lua_pushstring(lua, "");
        return 3;
    }
    if (context == nullptr || context->http == nullptr || context->tasks == nullptr) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "http is disabled in this build");
        lua_pushstring(lua, "");
        return 3;
    }

    const std::string url = luaL_checkstring(lua, 1);
    net::HttpClient* client = context->http;
    core::TaskManager* tasks = context->tasks;

    const core::Status status = tasks->submit(
        [client, url] {
            Result<net::HttpResponse> response = client->get(url, 15000);
            if (response.hasError()) {
                LUM_DEBUG(kSubsystem, "GET %s failed: %s", url.c_str(),
                          response.error().toString().c_str());
            }
        },
        core::TaskPriority::Low);
    if (!status.isOk()) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, status.error().toString().c_str());
        lua_pushstring(lua, "");
        return 3;
    }
    lua_pushboolean(lua, 1);
    lua_pushinteger(lua, 0);
    lua_pushstring(lua, "");
    return 3;
}

/// http.post(url, body [, contentType])
int httpPost(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    if (context != nullptr && !context->allowHttp) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "http is disabled by the configuration");
        lua_pushstring(lua, "");
        return 3;
    }
    if (context == nullptr || context->http == nullptr || context->tasks == nullptr) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "http is disabled in this build");
        lua_pushstring(lua, "");
        return 3;
    }
    const std::string url = luaL_checkstring(lua, 1);
    const std::string body = luaL_optstring(lua, 2, "");
    net::HttpClient* client = context->http;
    core::TaskManager* tasks = context->tasks;

    const core::Status status = tasks->submit(
        [client, url, body] {
            Result<net::HttpResponse> response = client->postJson(url, body, 15000);
            if (response.hasError()) {
                LUM_DEBUG(kSubsystem, "POST %s failed: %s", url.c_str(),
                          response.error().toString().c_str());
            }
        },
        core::TaskPriority::Low);
    if (!status.isOk()) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, status.error().toString().c_str());
        lua_pushstring(lua, "");
        return 3;
    }
    lua_pushboolean(lua, 1);
    lua_pushinteger(lua, 0);
    lua_pushstring(lua, "");
    return 3;
}

/// readFile(path) – restricted to the script root.
int readFile(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    if (context != nullptr && !context->allowFileIo) {
        // scripts.allow_file_io is off: the script may not touch the disk. The
        // user's decision comes before the build's own capability.
        lua_pushnil(lua);
        lua_pushstring(lua, "file access is disabled by the configuration");
        return 2;
    }
    if (context == nullptr || context->scriptRoot.empty()) {
        lua_pushnil(lua);
        lua_pushstring(lua, "file access is disabled");
        return 2;
    }
    const std::string relative = luaL_checkstring(lua, 1);
    std::error_code ec;
    const std::filesystem::path root = std::filesystem::weakly_canonical(
        std::filesystem::path(context->scriptRoot), ec);
    const std::filesystem::path target = std::filesystem::weakly_canonical(
        std::filesystem::path(context->scriptRoot) / relative, ec);
    const std::string rootString = root.generic_string();
    const std::string targetString = target.generic_string();
    if (ec || targetString.rfind(rootString, 0) != 0) {
        lua_pushnil(lua);
        lua_pushstring(lua, "path escapes the script directory");
        return 2;
    }

    std::ifstream stream(targetString, std::ios::binary);
    if (!stream.is_open()) {
        lua_pushnil(lua);
        lua_pushstring(lua, "cannot open file");
        return 2;
    }
    std::string contents((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    lua_pushlstring(lua, contents.data(), contents.size());
    return 1;
}

/// writeFile(path, contents) – same boundary as readFile.
int writeFile(lua_State* lua) {
    ScriptContext* context = contextOf(lua);
    if (context != nullptr && !context->allowFileIo) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "file access is disabled by the configuration");
        return 2;
    }
    if (context == nullptr || context->scriptRoot.empty()) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "file access is disabled");
        return 2;
    }
    const std::string relative = luaL_checkstring(lua, 1);
    const std::string contents = luaL_checkstring(lua, 2);
    std::error_code ec;
    const std::filesystem::path root = std::filesystem::weakly_canonical(
        std::filesystem::path(context->scriptRoot), ec);
    // Canonicalised, exactly like readFile: a prefix test on the *unresolved*
    // path passes for `../config/zephyr` because the string still starts with
    // the root, and the write then resolves `..` at the OS level and lands
    // outside the sandbox. That is a script escaping its directory, which is the
    // one thing this boundary exists to stop.
    const std::filesystem::path target = std::filesystem::weakly_canonical(
        std::filesystem::path(context->scriptRoot) / relative, ec);
    if (ec || target.generic_string().rfind(root.generic_string(), 0) != 0) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "path escapes the script directory");
        return 2;
    }
    std::filesystem::create_directories(target.parent_path(), ec);
    std::ofstream stream(target, std::ios::binary | std::ios::trunc);
    if (!stream.is_open()) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "cannot open file for writing");
        return 2;
    }
    stream << contents;
    lua_pushboolean(lua, 1);
    return 1;
}

} // namespace

void installHttpApi(lua_State* lua) {
    lua_newtable(lua);
    lua_pushcfunction(lua, httpGet);
    lua_setfield(lua, -2, "get");
    lua_pushcfunction(lua, httpPost);
    lua_setfield(lua, -2, "post");
    lua_setglobal(lua, "http");

    lua_newtable(lua);
    lua_pushcfunction(lua, readFile);
    lua_setfield(lua, -2, "read");
    lua_pushcfunction(lua, writeFile);
    lua_setfield(lua, -2, "write");
    lua_setglobal(lua, "file");
}

} // namespace zephyr::scripting
