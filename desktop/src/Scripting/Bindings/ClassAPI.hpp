#pragma once

// Protocol/utility classes the Lucifer API exposes as constructors: Vector2,
// Vector3, variant, variantlist, GameUpdatePacket and RTVAR. They are plain
// tables with methods, not userdata, because every value they hold is already a
// Lua value.

struct lua_State;

namespace zephyr::scripting {
void installClassApi(::lua_State* lua);
}
