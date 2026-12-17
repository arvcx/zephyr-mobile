#pragma once
#include <cstdint>
#include <limits>
#include <type_traits>
extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

namespace zephyr::scripting {
// Validate before narrowing: wrapping an oversized coordinate/item can target a different tile.
template<typename T>
T checkedInteger(lua_State* lua, int index) {
    static_assert(std::is_integral_v<T> && sizeof(T) <= sizeof(uint32_t));
    const lua_Integer value = luaL_checkinteger(lua, index);
    if (value < static_cast<lua_Integer>(std::numeric_limits<T>::lowest()) ||
        value > static_cast<lua_Integer>(std::numeric_limits<T>::max()))
        luaL_argerror(lua, index, "integer is outside the supported range");
    return static_cast<T>(value);
}

template<typename T>
T optionalInteger(lua_State* lua, int index, T fallback) {
    return lua_isnoneornil(lua, index) ? fallback : checkedInteger<T>(lua, index);
}

inline uint16_t checkedItemId(lua_State* lua, int index) {
    const auto value = checkedInteger<uint16_t>(lua, index);
    if (value == 0 || value == UINT16_MAX)
        luaL_argerror(lua, index, "item id must be between 1 and 65534");
    return value;
}
}
