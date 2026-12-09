#pragma once

// Event bindings: listen(name, callback) and the engine side dispatcher.

#include "Scripting/LuaEvents.hpp"

struct lua_State;

namespace zephyr::scripting {
void installEventApi(lua_State* lua);
}
