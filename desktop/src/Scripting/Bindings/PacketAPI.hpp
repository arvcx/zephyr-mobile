#pragma once

// Packet bindings: sendPacket(netId, fields), sendUpdate(kind, ...) and the
// read only inspection helpers a script can use for diagnostics.

struct lua_State;

namespace zephyr::scripting {
void installPacketApi(::lua_State* lua);
}
