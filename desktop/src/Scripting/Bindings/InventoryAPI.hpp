#pragma once

// Inventory bindings: getInventory(), getItem(id), getItemCount(id).

struct lua_State;

namespace zephyr::scripting {
void installInventoryApi(::lua_State* lua);
}
