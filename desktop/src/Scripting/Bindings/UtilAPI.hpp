#pragma once

// Utility bindings: log, print, sleep, version, now.

struct lua_State;

namespace zephyr::scripting {
void installUtilApi(::lua_State* lua);
}
