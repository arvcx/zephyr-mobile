#pragma once

// Bot bindings: getBot(), bot:connect(), bot:walkTo(x, y), ...

struct lua_State;

namespace zephyr::scripting {

/// The metatable of the script-facing bot object. Shared so another binding
/// (addBot) can hand back a bot a script can call methods on, rather than only
/// its id.
inline constexpr const char* kBotMetatableName = "zephyr.Bot";

void installBotApi(::lua_State* lua);
}
