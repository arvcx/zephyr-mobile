#include "Scripting/Bindings/ClassAPI.hpp"

#include <cstdint>
#include <cstdio>
#include <string>

#include "Bot/Bot.hpp"
#include "Protocol/GameUpdatePacket.hpp"
#include "Scripting/ScriptContext.hpp"

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

namespace {

/// Tag stored under `__vt` so a method can tell which class its self is.
constexpr const char* kTag = "__vt";

void attachClass(lua_State* lua, const char* globalName);

/// Reads the type tag of the table at `index`, or an empty string.
std::string tagOf(lua_State* lua, int index) {
    lua_getfield(lua, index, kTag);
    const char* tag = lua_isstring(lua, -1) ? lua_tostring(lua, -1) : "";
    std::string out = tag != nullptr ? tag : "";
    lua_pop(lua, 1);
    return out;
}

// ── Vector2 / Vector3 ───────────────────────────────────────────────────────

int vector2New(lua_State* lua) {
    lua_newtable(lua);
    lua_pushnumber(lua, luaL_optnumber(lua, 1, 0.0));
    lua_setfield(lua, -2, "x");
    lua_pushnumber(lua, luaL_optnumber(lua, 2, 0.0));
    lua_setfield(lua, -2, "y");
    lua_pushstring(lua, "Vector2");
    lua_setfield(lua, -2, kTag);
    attachClass(lua, "Vector2");
    return 1;
}

int vector3New(lua_State* lua) {
    lua_newtable(lua);
    lua_pushnumber(lua, luaL_optnumber(lua, 1, 0.0));
    lua_setfield(lua, -2, "x");
    lua_pushnumber(lua, luaL_optnumber(lua, 2, 0.0));
    lua_setfield(lua, -2, "y");
    lua_pushnumber(lua, luaL_optnumber(lua, 3, 0.0));
    lua_setfield(lua, -2, "z");
    lua_pushstring(lua, "Vector3");
    lua_setfield(lua, -2, kTag);
    attachClass(lua, "Vector3");
    return 1;
}

int vectorToString(lua_State* lua) {
    const std::string tag = tagOf(lua, 1);
    char buffer[96];
    // The two floats are fields of the value, not further arguments: `self` is
    // the only thing on the stack at index 1, so reading indices 2 and 3 (what
    // this did) printed zeros for x and y on every Vector3.
    lua_getfield(lua, 1, "x");
    lua_getfield(lua, 1, "y");
    const double x = lua_tonumber(lua, -2);
    const double y = lua_tonumber(lua, -1);
    lua_pop(lua, 2);
    if (tag == "Vector3") {
        lua_getfield(lua, 1, "z");
        const double z = lua_tonumber(lua, -1);
        lua_pop(lua, 1);
        std::snprintf(buffer, sizeof(buffer), "(%.3f, %.3f, %.3f)", x, y, z);
    } else {
        std::snprintf(buffer, sizeof(buffer), "(%.3f, %.3f)", x, y);
    }
    lua_pushstring(lua, buffer);
    return 1;
}

// ── variant ─────────────────────────────────────────────────────────────────

/// variant.new() — a tagged value Lucifer scripts build and read. The stored
/// type is one of the VariantType enum strings; a script may also set it
/// directly.
int variantNew(lua_State* lua) {
    lua_newtable(lua);
    lua_pushstring(lua, "unused");
    lua_setfield(lua, -2, "type");
    lua_pushstring(lua, "variant");
    lua_setfield(lua, -2, kTag);
    attachClass(lua, "variant");
    return 1;
}

int variantSet(lua_State* lua) {
    // self, value... A single number -> int, float with a decimal point -> float,
    // a string -> string, three numbers -> vec3, two -> vec2.
    const int args = lua_gettop(lua);
    // lua_isstring is true for a number too (numbers coerce), so the type must be
    // tested explicitly or every integer would be stored as a string.
    if (args == 2 && lua_type(lua, 2) == LUA_TSTRING) {
        lua_pushstring(lua, "string");
        lua_setfield(lua, 1, "type");
        lua_pushvalue(lua, 2);
        lua_setfield(lua, 1, "value");
    } else if (args == 2 && lua_type(lua, 2) == LUA_TNUMBER) {
        const lua_Number number = lua_tonumber(lua, 2);
        const bool integral = number == static_cast<lua_Number>(static_cast<int64_t>(number));
        lua_pushstring(lua, integral ? "int32" : "float");
        lua_setfield(lua, 1, "type");
        lua_pushnumber(lua, number);
        lua_setfield(lua, 1, "value");
    } else if (args == 3 && lua_isnumber(lua, 2) && lua_isnumber(lua, 3)) {
        lua_pushstring(lua, "vector2");
        lua_setfield(lua, 1, "type");
        lua_newtable(lua);
        lua_pushnumber(lua, lua_tonumber(lua, 2));
        lua_setfield(lua, -2, "x");
        lua_pushnumber(lua, lua_tonumber(lua, 3));
        lua_setfield(lua, -2, "y");
        lua_setfield(lua, 1, "value");
    } else if (args >= 4 && lua_isnumber(lua, 2) && lua_isnumber(lua, 3) && lua_isnumber(lua, 4)) {
        lua_pushstring(lua, "vector3");
        lua_setfield(lua, 1, "type");
        lua_newtable(lua);
        lua_pushnumber(lua, lua_tonumber(lua, 2));
        lua_setfield(lua, -2, "x");
        lua_pushnumber(lua, lua_tonumber(lua, 3));
        lua_setfield(lua, -2, "y");
        lua_pushnumber(lua, lua_tonumber(lua, 4));
        lua_setfield(lua, -2, "z");
        lua_setfield(lua, 1, "value");
    } else {
        lua_pushstring(lua, "unused");
        lua_setfield(lua, 1, "type");
        lua_pushnil(lua);
        lua_setfield(lua, 1, "value");
    }
    return 0;
}

int variantGetType(lua_State* lua) {
    lua_getfield(lua, 1, "type");
    return 1;
}

int variantGetString(lua_State* lua) {
    lua_getfield(lua, 1, "value");
    if (!lua_isstring(lua, -1)) {
        lua_pop(lua, 1);
        lua_pushstring(lua, "");
    }
    return 1;
}

int variantGetInt(lua_State* lua) {
    lua_getfield(lua, 1, "value");
    const lua_Integer value = lua_isnumber(lua, -1) ? static_cast<lua_Integer>(lua_tonumber(lua, -1)) : 0;
    lua_pop(lua, 1);
    lua_pushinteger(lua, value);
    return 1;
}

int variantGetFloat(lua_State* lua) {
    lua_getfield(lua, 1, "value");
    const lua_Number value = lua_isnumber(lua, -1) ? lua_tonumber(lua, -1) : 0.0;
    lua_pop(lua, 1);
    lua_pushnumber(lua, value);
    return 1;
}

int variantGetVector2(lua_State* lua) {
    lua_getfield(lua, 1, "value");
    if (!lua_istable(lua, -1)) {
        lua_pop(lua, 1);
        return vector2New(lua);
    }
    return 1;
}

int variantGetVector3(lua_State* lua) {
    lua_getfield(lua, 1, "value");
    if (!lua_istable(lua, -1)) {
        lua_pop(lua, 1);
        return vector3New(lua);
    }
    return 1;
}

int variantReset(lua_State* lua) {
    lua_pushstring(lua, "unused");
    lua_setfield(lua, 1, "type");
    lua_pushnil(lua);
    lua_setfield(lua, 1, "value");
    return 0;
}

/// variant:print() — dumps the value as a string.
int variantPrint(lua_State* lua) {
    lua_getfield(lua, 1, "value");
    size_t length = 0;
    const char* text = luaL_tolstring(lua, -1, &length);
    lua_pushlstring(lua, text, length);
    return 1;
}

// ── variantlist ─────────────────────────────────────────────────────────────

/// variantlist.new() — an ordered list of variants.
int variantlistNew(lua_State* lua) {
    lua_newtable(lua);
    lua_newtable(lua);
    lua_setfield(lua, -2, "entries");
    lua_pushstring(lua, "variantlist");
    lua_setfield(lua, -2, kTag);
    attachClass(lua, "variantlist");
    return 1;
}

/// variantlist:get(index) — the variant at a 0-based index, or nil.
int variantlistGet(lua_State* lua) {
    lua_getfield(lua, 1, "entries");
    lua_geti(lua, -1, luaL_checkinteger(lua, 2) + 1);
    return 1;
}

/// variantlist:append(value) — adds an entry.
int variantlistAppend(lua_State* lua) {
    lua_getfield(lua, 1, "entries");
    const lua_Integer length = luaL_len(lua, -1);
    lua_pushvalue(lua, 2);
    lua_seti(lua, -2, length + 1);
    return 0;
}

int variantlistPrint(lua_State* lua) {
    lua_getfield(lua, 1, "entries");
    size_t length = 0;
    const char* text = luaL_tolstring(lua, -1, &length);
    lua_pushlstring(lua, text, length);
    return 1;
}

// ── GameUpdatePacket ────────────────────────────────────────────────────────

/// GameUpdatePacket.new() — a mutable packet table. Fields are named after the
/// Lucifer docs and alias onto the engine's packet header names. The engine
/// accepts it from bot:sendRaw().
int packetNew(lua_State* lua) {
    lua_newtable(lua);
    lua_pushinteger(lua, 0);
    lua_setfield(lua, -2, "type");
    lua_pushinteger(lua, 0);
    lua_setfield(lua, -2, "packet_type");
    lua_pushinteger(lua, 0);
    lua_setfield(lua, -2, "object_type");
    lua_pushinteger(lua, 0);
    lua_setfield(lua, -2, "count1");
    lua_pushinteger(lua, 0);
    lua_setfield(lua, -2, "count2");
    lua_pushinteger(lua, 0);
    lua_setfield(lua, -2, "netid");
    lua_pushinteger(lua, 0);
    lua_setfield(lua, -2, "item");
    lua_pushinteger(lua, 0);
    lua_setfield(lua, -2, "flags");
    lua_pushnumber(lua, 0);
    lua_setfield(lua, -2, "float_var");
    lua_pushinteger(lua, 0);
    lua_setfield(lua, -2, "int_data");
    lua_pushnumber(lua, 0);
    lua_setfield(lua, -2, "vec_x");
    lua_pushnumber(lua, 0);
    lua_setfield(lua, -2, "vec_y");
    lua_pushnumber(lua, 0);
    lua_setfield(lua, -2, "vec2_x");
    lua_pushnumber(lua, 0);
    lua_setfield(lua, -2, "vec2_y");
    lua_pushnumber(lua, 0);
    lua_setfield(lua, -2, "particle_rotation");
    lua_pushinteger(lua, 0);
    lua_setfield(lua, -2, "int_x");
    lua_pushinteger(lua, 0);
    lua_setfield(lua, -2, "int_y");
    lua_pushstring(lua, "GameUpdatePacket");
    lua_setfield(lua, -2, kTag);
    attachClass(lua, "GameUpdatePacket");
    return 1;
}

// ── RTVAR ───────────────────────────────────────────────────────────────────

/// Parses a "k|v\nk|v" pipe map into the params table located at `tableIndex`.
void parseInto(lua_State* lua, int tableIndex, const std::string& source) {
    lua_getfield(lua, tableIndex, "params");
    const int paramsIndex = lua_gettop(lua);
    std::string key;
    std::string value;
    bool inValue = false;
    const auto flush = [&]() {
        if (!key.empty() || !value.empty()) {
            lua_pushlstring(lua, key.data(), key.size());
            lua_pushlstring(lua, value.data(), value.size());
            lua_settable(lua, paramsIndex);
        }
        key.clear();
        value.clear();
        inValue = false;
    };
    for (const char ch : source) {
        if (ch == '\n') {
            flush();
        } else if ((ch == '|') && !inValue) {
            key = value;
            value.clear();
            inValue = true;
        } else {
            value.push_back(ch);
        }
    }
    flush();
    lua_pop(lua, 1); // params table
}

/// RTVAR.new([str]) — a runtime parameter list. Parses a pipe map when a string
/// is given, otherwise starts empty.
int rtvarNew(lua_State* lua) {
    lua_newtable(lua);
    lua_newtable(lua);
    lua_setfield(lua, -2, "params");
    lua_pushstring(lua, "RTVAR");
    lua_setfield(lua, -2, kTag);
    if (lua_isstring(lua, 1)) {
        parseInto(lua, lua_gettop(lua), lua_tostring(lua, 1));
    }
    attachClass(lua, "RTVAR");
    return 1;
}

int rtvarParams(lua_State* lua) {
    lua_getfield(lua, 1, "params");
    size_t length = 0;
    const char* text = luaL_tolstring(lua, -1, &length);
    lua_pushlstring(lua, text, length);
    return 1;
}

/// rtvar:append(key, value, separator)
int rtvarAppend(lua_State* lua) {
    lua_getfield(lua, 1, "params");
    lua_pushvalue(lua, 2);
    lua_pushvalue(lua, 3);
    lua_settable(lua, -3);
    return 0;
}

int rtvarContains(lua_State* lua) {
    lua_getfield(lua, 1, "params");
    lua_pushvalue(lua, 2);
    lua_gettable(lua, -2);
    lua_pushboolean(lua, !lua_isnil(lua, -1) ? 1 : 0);
    return 1;
}

int rtvarSize(lua_State* lua) {
    lua_getfield(lua, 1, "params");
    // The parameter map is keyed by name, so its array length is always 0; the
    // count has to be walked.
    lua_Integer count = 0;
    lua_pushnil(lua);
    while (lua_next(lua, -2) != 0) {
        ++count;
        lua_pop(lua, 1);
    }
    lua_pushinteger(lua, count);
    return 1;
}

int rtvarGet(lua_State* lua) {
    lua_getfield(lua, 1, "params");
    lua_pushvalue(lua, 2);
    lua_gettable(lua, -2);
    if (lua_isnil(lua, -1)) {
        lua_pushstring(lua, "");
    }
    return 1;
}

int rtvarGetInt(lua_State* lua) {
    lua_getfield(lua, 1, "params");
    lua_pushvalue(lua, 2);
    lua_gettable(lua, -2);
    const lua_Integer value = lua_isnumber(lua, -1) ? static_cast<lua_Integer>(lua_tonumber(lua, -1)) : 0;
    lua_pushinteger(lua, value);
    return 1;
}

int rtvarErase(lua_State* lua) {
    lua_getfield(lua, 1, "params");
    lua_pushvalue(lua, 2);
    lua_pushnil(lua);
    lua_settable(lua, -3);
    return 0;
}

/// rtvar:dump() — "key=value&..." joined with the separator the script chose.
int rtvarDump(lua_State* lua) {
    lua_getfield(lua, 1, "params");
    std::string out;
    lua_pushnil(lua);
    while (lua_next(lua, -2) != 0) {
        // value at -1, key at -2
        size_t keyLength = 0;
        const char* key = luaL_tolstring(lua, -2, &keyLength);
        const std::string keyString(key != nullptr ? key : "", keyLength);
        lua_pop(lua, 1);
        size_t valueLength = 0;
        const char* value = luaL_tolstring(lua, -1, &valueLength);
        const std::string valueString(value != nullptr ? value : "", valueLength);
        lua_pop(lua, 1);
        if (!out.empty()) {
            out += '&';
        }
        out += keyString;
        out += '=';
        out += valueString;
        lua_pop(lua, 1);
    }
    lua_pushlstring(lua, out.data(), out.size());
    return 1;
}

/// rtvar:parse(str) — fills the parameter map from a pipe map "k|v\nk|v".
int rtvarParse(lua_State* lua) {
    const char* text = luaL_checkstring(lua, 2);
    parseInto(lua, 1, std::string(text != nullptr ? text : ""));
    return 0;
}

void setFieldFunction(lua_State* lua, const char* name, lua_CFunction fn) {
    lua_pushcfunction(lua, fn);
    lua_setfield(lua, -2, name);
}

/// Gives the instance table on the stack the class table (named by `globalName`)
/// as its metatable's __index, so `instance:method()` resolves to the class
/// methods. Lucifer scripts call `variant.new():set(..)`, which needs this.
void attachClass(lua_State* lua, const char* globalName) {
    lua_getglobal(lua, globalName);
    const int classIndex = lua_gettop(lua);
    lua_newtable(lua);
    lua_pushvalue(lua, classIndex);
    lua_setfield(lua, -2, "__index");
    lua_setmetatable(lua, -3);
    lua_pop(lua, 1); // class table
}

} // namespace

void installClassApi(lua_State* lua) {
    // Vector2
    lua_newtable(lua);
    setFieldFunction(lua, "new", vector2New);
    lua_setglobal(lua, "Vector2");

    // Vector3
    lua_newtable(lua);
    setFieldFunction(lua, "new", vector3New);
    lua_setglobal(lua, "Vector3");

    // variant
    lua_newtable(lua);
    setFieldFunction(lua, "new", variantNew);
    setFieldFunction(lua, "getType", variantGetType);
    setFieldFunction(lua, "set", variantSet);
    setFieldFunction(lua, "reset", variantReset);
    setFieldFunction(lua, "getString", variantGetString);
    setFieldFunction(lua, "getInt", variantGetInt);
    setFieldFunction(lua, "getFloat", variantGetFloat);
    setFieldFunction(lua, "getVector2", variantGetVector2);
    setFieldFunction(lua, "getVector3", variantGetVector3);
    setFieldFunction(lua, "print", variantPrint);
    setFieldFunction(lua, "toString", vectorToString);
    lua_setglobal(lua, "variant");

    // variantlist
    lua_newtable(lua);
    setFieldFunction(lua, "new", variantlistNew);
    setFieldFunction(lua, "get", variantlistGet);
    setFieldFunction(lua, "append", variantlistAppend);
    setFieldFunction(lua, "print", variantlistPrint);
    lua_setglobal(lua, "variantlist");

    // GameUpdatePacket
    lua_newtable(lua);
    setFieldFunction(lua, "new", packetNew);
    lua_setglobal(lua, "GameUpdatePacket");

    // RTVAR
    lua_newtable(lua);
    setFieldFunction(lua, "new", rtvarNew);
    setFieldFunction(lua, "params", rtvarParams);
    setFieldFunction(lua, "append", rtvarAppend);
    setFieldFunction(lua, "contains", rtvarContains);
    setFieldFunction(lua, "size", rtvarSize);
    setFieldFunction(lua, "get", rtvarGet);
    setFieldFunction(lua, "getInt", rtvarGetInt);
    setFieldFunction(lua, "getLong", rtvarGetInt);
    setFieldFunction(lua, "erase", rtvarErase);
    setFieldFunction(lua, "dump", rtvarDump);
    setFieldFunction(lua, "parse", rtvarParse);
    lua_setglobal(lua, "RTVAR");
}

} // namespace zephyr::scripting
