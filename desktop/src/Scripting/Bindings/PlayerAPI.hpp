#pragma once

// Player bindings: getLocal(), getPlayer(id), getPlayers().

struct lua_State;

namespace zephyr::scripting {
void installPlayerApi(::lua_State* lua);
}
