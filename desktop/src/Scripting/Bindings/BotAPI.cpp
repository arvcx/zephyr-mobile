#include "Scripting/Bindings/BotAPI.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "Bot/Bot.hpp"
#include "Bot/BotActions.hpp"
#include "Bot/BotManager.hpp"
#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Automation/Presets.hpp"
#include "Bot/Farming/FarmingEngine.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"
#include "Core/Logger.hpp"
#include "Protocol/GameUpdatePacket.hpp"
#include "Scripting/ScriptContext.hpp"
#include "Scripting/LuaArguments.hpp"
#include <optional>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

namespace zephyr::scripting {

using core::Error;
using core::ErrorCode;
using core::Status;
// The pacing settings and the farm config live in the bot layer; the file only
// ever reads and writes whole structs of these two, so name them locally.
using bot::ActionPacer;
using bot::BotConfig;

namespace {

constexpr const char* kMetatable = kBotMetatableName;
constexpr const char* kTypeName = "bot";

/// The SylphieJS/Lucifer status vocabulary for `bot.status`.
///
/// docs/scripting.md has always shown `bot.status ~= "online"`, and both
/// reference clients compare against these six words; returning the BotState
/// display name ("in world", "connected") made every such comparison true and
/// sent a script's reconnect loop spinning forever. The exact state stays
/// available as `bot:state()`.
const char* botStatusName(bot::BotState state) noexcept {
    switch (state) {
    case bot::BotState::Created:
    case bot::BotState::Disconnected:
    case bot::BotState::Disconnecting:
        return "offline";
    case bot::BotState::Connecting:
    case bot::BotState::Authenticating:
    case bot::BotState::JoiningServer:
    case bot::BotState::Reconnecting:
    case bot::BotState::GettingServerAddress:
    case bot::BotState::ConnectingGameServer:
    case bot::BotState::ChangingSubserver:
        return "connecting";
    case bot::BotState::Connected:
    case bot::BotState::EnteringWorld:
    case bot::BotState::InWorld:
        return "online";
    case bot::BotState::Banned:
        return "suspended";
    case bot::BotState::Error:
        return "error";
    }
    return "unknown";
}

/// A `bot:findPath` walk in progress.
///
/// The call starts a destination walk and yields the script every 100 ms until
/// the bot arrives, fails, or the deadline passes — Lucifer's `findPath` returns
/// after the bot has moved, and a script that hits a tile right after the call
/// depends on that. The entries live in a fixed pool because a script cancelled
/// mid-walk must not leak: its entry is reclaimed by the deadline on the next
/// call, and the script thread is the only user.
struct FindPathWait {
    bool used = false;
    uint32_t botId = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint64_t deadlineMs = 0;
};

std::array<FindPathWait, 8> g_findPathWaits;
constexpr uint64_t kFindPathPollMs = 100;

uint64_t steadyNowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

FindPathWait* acquireFindPathWait() {
    const uint64_t now = steadyNowMs();
    for (FindPathWait& wait : g_findPathWaits) {
        if (wait.used && wait.deadlineMs < now) {
            wait.used = false;
        }
    }
    for (FindPathWait& wait : g_findPathWaits) {
        if (!wait.used) {
            wait.used = true;
            return &wait;
        }
    }
    return nullptr;
}

void releaseFindPathWait(FindPathWait* wait) {
    if (wait != nullptr) {
        wait->used = false;
    }
}

int findPathContinuation(lua_State* lua, int /*status*/, lua_KContext ctx) {
    const size_t index = static_cast<size_t>(ctx);
    if (index >= g_findPathWaits.size() || !g_findPathWaits[index].used) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "the walk was released");
        return 2;
    }
    FindPathWait& wait = g_findPathWaits[index];
    ScriptContext* context = fetchContext(lua);
    bot::Bot* bot = (context != nullptr && context->bots != nullptr)
                        ? context->bots->find(wait.botId)
                        : nullptr;
    const auto player = bot != nullptr ? bot->players().playerSnapshot(bot->localPlayerNetId()) : std::nullopt;
    const bool arrived = player.has_value() && player->x == wait.x && player->y == wait.y;
    if (arrived) {
        releaseFindPathWait(&wait);
        lua_pushboolean(lua, 1);
        return 1;
    }
    if (bot == nullptr || !bot->walking() || steadyNowMs() > wait.deadlineMs) {
        if (bot != nullptr && bot->walking()) {
            // The script is giving up on this walk; leaving the destination
            // behind would make the next command fight it for every step.
            bot->stopWalk();
        }
        releaseFindPathWait(&wait);
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "the walk did not reach the tile");
        return 2;
    }
    // Still walking: yield again, using the same protocol as sleep() — the
    // runtime reads the yielded integer as the resume delay.
    lua_pushinteger(lua, static_cast<lua_Integer>(kFindPathPollMs));
    return lua_yieldk(lua, 1, static_cast<lua_KContext>(index), findPathContinuation);
}


/// Resolves the bot behind a script facing object: the bound bot for the
/// singleton form, or the bot referenced by the userdata.
///
/// The userdata carries the bot id; when it names a different bot than the
/// bound one, that bot is fetched from the manager. That is what makes
/// `getBots()[i]:say()` reach the right bot rather than the script's own.
bot::Bot* resolveBot(lua_State* lua, int index) {
    ScriptContext* context = fetchContext(lua);
    if (context == nullptr) {
        return nullptr;
    }
    if (lua_isnoneornil(lua, index)) {
        if (context->bots != nullptr && context->botId != 0) {
            return context->bots->find(context->botId);
        }
        return context->bot;
    }
    if (index > 0) {
        int id = 0;
        if (readObject(lua, index, kMetatable, id)) {
            if (context->bots != nullptr) return context->bots->find(static_cast<uint32_t>(id));
            if (context->bot != nullptr && context->bot->id() == static_cast<uint32_t>(id)) {
                return context->bot;
            }
        }
    }
    return context->bots != nullptr && context->botId != 0
        ? context->bots->find(context->botId) : context->bot;
}

int pushStatus(lua_State* lua, const core::Status& status) {
    lua_pushboolean(lua, status.isOk() ? 1 : 0);
    lua_pushstring(lua, status.isOk() ? "" : status.error().toString().c_str());
    return 2;
}

/// pushError is the two-value (false, message) shape every method returns.
int pushError(lua_State* lua, ErrorCode code, const char* message) {
    return pushStatus(lua, Error(code, message));
}

int botSnapshot(lua_State* lua) {
    const auto* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        lua_pushnil(lua);
        lua_pushstring(lua, "no bot available");
        return 2;
    }
    const auto snapshot = bot->snapshot();
    lua_createtable(lua, 0, 7);
    lua_pushinteger(lua, snapshot.id);
    lua_setfield(lua, -2, "id");
    lua_pushstring(lua, bot::toString(snapshot.state));
    lua_setfield(lua, -2, "state");
    lua_pushboolean(lua, bot::isOnline(snapshot.state));
    lua_setfield(lua, -2, "online");
    lua_pushlstring(lua, snapshot.worldName.data(), snapshot.worldName.size());
    lua_setfield(lua, -2, "world");
    lua_pushinteger(lua, snapshot.x);
    lua_setfield(lua, -2, "x");
    lua_pushinteger(lua, snapshot.y);
    lua_setfield(lua, -2, "y");
    lua_pushboolean(lua, bot->inventoryReceived());
    lua_setfield(lua, -2, "inventory_ready");
    return 1;
}

int waitForBotState(lua_State* lua, int, lua_KContext inventory) {
    const auto* bot = resolveBot(lua, 1);
    if (bot == nullptr) return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot available");
    bool ready = false;
    if (inventory != 0) {
        ready = bot->inventoryReceived();
    } else if (bot->hasWorld()) {
        size_t size = 0;
        const char* name = lua_tolstring(lua, 2, &size);
        const std::string current = bot->snapshot().worldName;
        ready = size == 0 || std::ranges::equal(current, std::string_view(name, size),
            [](unsigned char a, unsigned char b) { return std::toupper(a) == std::toupper(b); });
    }
    if (ready) {
        lua_pushboolean(lua, 1);
        return 1;
    }
    if (steadyNowMs() >= static_cast<uint64_t>(lua_tointeger(lua, 3))) {
        return pushError(lua, ErrorCode::LUA_TIMEOUT,
                         inventory != 0 ? "inventory did not arrive" : "world did not load");
    }
    if (!lua_isyieldable(lua)) {
        return pushError(lua, ErrorCode::LUA_RUNTIME_ERROR, "wait requires the script body");
    }
    lua_pushinteger(lua, 50);
    return lua_yieldk(lua, 1, inventory, waitForBotState);
}

int startBotWait(lua_State* lua, bool inventory) {
    const lua_Integer timeout = luaL_optinteger(lua, inventory ? 2 : 3, 10000);
    if (timeout < 0 || timeout > 30000) {
        return pushError(lua, ErrorCode::INVALID_ARGUMENT, "timeout must be 0-30000 ms");
    }
    if (!inventory) luaL_checkstring(lua, 2);
    lua_settop(lua, 2);
    lua_pushinteger(lua, static_cast<lua_Integer>(steadyNowMs()) + timeout);
    return waitForBotState(lua, 0, inventory ? 1 : 0);
}

int botWaitForWorld(lua_State* lua) { return startBotWait(lua, false); }
int botWaitForInventory(lua_State* lua) { return startBotWait(lua, true); }

int botConnect(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    ScriptContext* context = fetchContext(lua);
    return pushStatus(lua, context->bots != nullptr ? context->bots->start(bot->id()) : bot->start());
}

int botDisconnect(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->stop());
}

int botMove(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->moveTo(checkedInteger<int32_t>(lua, 2),
                                       checkedInteger<int32_t>(lua, 3)));
}

/// bot:moveTile(x, y) — walk to an absolute tile. Uses the Mori-style
/// directional path so a click and a script take the same route.
int botMoveTile(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->walkPath(checkedInteger<int32_t>(lua, 2),
                                         checkedInteger<int32_t>(lua, 3)));
}

/// bot:moveTo(dx, dy) — step by an offset from the current tile. Lucifer spells
/// this `moveTo`; the absolute form is `moveTile`.
int botMoveOffset(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    const auto player = bot->players().playerSnapshot(bot->localPlayerNetId());
    if (!player) {
        return pushError(lua, ErrorCode::PLAYER_NOT_FOUND, "the bot has no local player yet");
    }
    const int64_t nx = static_cast<int64_t>(player->x) + checkedInteger<int32_t>(lua, 2);
    const int64_t ny = static_cast<int64_t>(player->y) + checkedInteger<int32_t>(lua, 3);
    if (nx < INT32_MIN || nx > INT32_MAX || ny < INT32_MIN || ny > INT32_MAX)
        return pushError(lua, ErrorCode::INVALID_ARGUMENT, "relative destination is outside the supported range");
    return pushStatus(lua, bot->moveTo(static_cast<int32_t>(nx), static_cast<int32_t>(ny)));
}

/// The four steppers. One tile by default; `moveLeft(n)` steps n tiles. They
/// ride the bot's pacer, so a script loop cannot outrun the walk clock.
int stepBy(lua_State* lua, int32_t dx, int32_t dy) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    const auto player = bot->players().playerSnapshot(bot->localPlayerNetId());
    if (!player) {
        return pushError(lua, ErrorCode::PLAYER_NOT_FOUND, "the bot has no local player yet");
    }
    const int32_t count = optionalInteger<int32_t>(lua, 2, 1);
    const int64_t nx = static_cast<int64_t>(player->x) + static_cast<int64_t>(dx) * count;
    const int64_t ny = static_cast<int64_t>(player->y) + static_cast<int64_t>(dy) * count;
    if (nx < INT32_MIN || nx > INT32_MAX || ny < INT32_MIN || ny > INT32_MAX)
        return pushError(lua, ErrorCode::INVALID_ARGUMENT, "relative destination is outside the supported range");
    return pushStatus(lua, bot->moveTo(static_cast<int32_t>(nx), static_cast<int32_t>(ny)));
}

int botMoveLeft(lua_State* lua) { return stepBy(lua, -1, 0); }
int botMoveRight(lua_State* lua) { return stepBy(lua, 1, 0); }
int botMoveUp(lua_State* lua) { return stepBy(lua, 0, -1); }
int botMoveDown(lua_State* lua) { return stepBy(lua, 0, 1); }

/// bot:isInWorld([name]) — true when the bot is in a world, and, when a name is
/// given, in that world.
int botIsInWorld(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr || !bot->hasWorld()) {
        lua_pushboolean(lua, 0);
        return 1;
    }
    if (lua_isnoneornil(lua, 2)) {
        lua_pushboolean(lua, 1);
        return 1;
    }
    const std::string wanted = luaL_checkstring(lua, 2);
    lua_pushboolean(lua, bot->world().name() == wanted ? 1 : 0);
    return 1;
}

int botWalkTo(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    const auto avoid = optionalInteger<uint16_t>(lua, 4, 0);
    return pushStatus(lua, bot->walkTo(checkedInteger<int32_t>(lua, 2),
                                       checkedInteger<int32_t>(lua, 3), avoid));
}

/// bot:punch(x, y) / bot:hit(x, y). `hit` is the Lucifer name.
int botPunch(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->punch(checkedInteger<int32_t>(lua, 2),
                                      checkedInteger<int32_t>(lua, 3)));
}

int botPlace(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->place(checkedInteger<int32_t>(lua, 2),
                                      checkedInteger<int32_t>(lua, 3),
                                      checkedItemId(lua, 4)));
}

int botSay(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->say(luaL_checkstring(lua, 2)));
}

int botJoin(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    // Routed through warp rather than joinWorld. `join` was the original name
    // and scripts in the wild call it, so it keeps working — but it now gets the
    // state check, the already-there check and the Warp pacer clock that warp()
    // applies. A script that used to spin join() in a loop was relying on the
    // server to absorb it.
    return pushStatus(lua, bot->warp(luaL_checkstring(lua, 2), false));
}

/// bot:warp(name, doorId?) — Lucifer accepts an optional door id as the second
/// argument. The engine has no door-targeted warp yet; the door id is accepted
/// and ignored rather than rejected so a copied script still warps.
int botWarp(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    // A non-string, non-nil second argument is the door id Lucifer allows; it is
    // not a remember flag. Only a third argument (or a boolean second) is read
    // as remember, so `warp("WORLD", "DOOR")` does not become remember=true.
    bool remember = false;
    if (lua_isboolean(lua, 2)) {
        remember = lua_toboolean(lua, 2) != 0;
    } else if (lua_isboolean(lua, 3)) {
        remember = lua_toboolean(lua, 3) != 0;
    }
    return pushStatus(lua, bot->warp(luaL_checkstring(lua, 2), remember));
}

int botLeave(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->leaveWorld());
}

int botItemAction(lua_State* lua, bool trash) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    const lua_Integer id = luaL_checkinteger(lua, 2);
    const lua_Integer count = luaL_optinteger(lua, 3, 0);
    if (id <= 0 || id >= game::kEmptySlot || count < 0 || count > UINT32_MAX) {
        return pushError(lua, ErrorCode::INVALID_ARGUMENT, "item id or amount is out of range");
    }
    const auto itemId = static_cast<uint16_t>(id);
    const auto amount = static_cast<uint32_t>(count);
    return pushStatus(lua, trash ? bot->trash(itemId, amount) : bot->drop(itemId, amount));
}

/// bot:drop(itemId[, count]). Omitting count keeps the whole-stack behavior.
int botDrop(lua_State* lua) { return botItemAction(lua, false); }

int botFastDrop(lua_State* lua) { return botDrop(lua); }

int botState(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    // The stable token, not the display text: `toString(BotState)` is Title Case
    // for the interface and is free to be reworded, but a script that compares
    // `bot:state()` against "in world" must not break when the label changes.
    lua_pushstring(lua, bot == nullptr ? "none" : bot::stateName(bot->state()));
    return 1;
}

int botX(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    const auto player = bot != nullptr ? bot->players().playerSnapshot(bot->localPlayerNetId()) : std::nullopt;
    lua_pushinteger(lua, !player ? 0 : player->x);
    return 1;
}

int botY(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    const auto player = bot != nullptr ? bot->players().playerSnapshot(bot->localPlayerNetId()) : std::nullopt;
    lua_pushinteger(lua, !player ? 0 : player->y);
    return 1;
}

int botName(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    lua_pushstring(lua, bot == nullptr ? "" : bot->name().c_str());
    return 1;
}

int botPing(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    lua_pushinteger(lua, bot == nullptr ? 0 : static_cast<lua_Integer>(bot->connection().stats().pingMs));
    return 1;
}

/// bot:getPing() — the same number as the `ping` field, as a method (Mori/nxrth
/// spell it as a call).
int botGetPing(lua_State* lua) { return botPing(lua); }

/// bot:isWearing(itemId) — true when the item occupies any equipment slot.
int botIsWearing(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        lua_pushboolean(lua, 0);
        return 1;
    }
    const auto itemId = checkedInteger<uint16_t>(lua, 2);
    bool worn = false;
    for (size_t slot = 0; slot < game::kEquipmentSlots && !worn; ++slot) {
        worn = bot->inventory().equipped(slot) == itemId;
    }
    lua_pushboolean(lua, worn ? 1 : 0);
    return 1;
}

/// bot:collectObject(uid) — picks up one dropped item by its uid. The object's
/// own pixel position is read from the bot's world, so only the uid is needed.
int botCollectObject(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr || !bot->hasWorld()) {
        return pushError(lua, ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    const auto uid = checkedInteger<uint32_t>(lua, 2);
    for (const game::DroppedItem& drop : bot->world().world().droppedItems()) {
        if (drop.uid == uid) {
            return pushStatus(lua, bot->collectObject(drop.x, drop.y, uid));
        }
    }
    return pushError(lua, ErrorCode::ITEM_NOT_FOUND, "no dropped item with that uid");
}

int botIsInTile(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    const auto player = bot != nullptr ? bot->players().playerSnapshot(bot->localPlayerNetId()) : std::nullopt;
    if (!player) {
        lua_pushboolean(lua, 0);
        return 1;
    }
    const int32_t x = checkedInteger<int32_t>(lua, 2);
    const int32_t y = checkedInteger<int32_t>(lua, 3);
    lua_pushboolean(lua, (player->x == x && player->y == y) ? 1 : 0);
    return 1;
}

/// bot:wear(itemId[, slot]) / bot:use(itemId) — equip an item.
int botWear(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    const auto itemId = checkedItemId(lua, 2);
    const auto slot = static_cast<size_t>(luaL_optinteger(lua, 3, 0));
    return pushStatus(lua, bot->wear(itemId, slot));
}

int botUnwear(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->unwear(checkedItemId(lua, 2)));
}

int botTrash(lua_State* lua) { return botItemAction(lua, true); }

int botFastTrash(lua_State* lua) { return botTrash(lua); }

int botWrench(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->wrench(checkedInteger<int32_t>(lua, 2),
                                       checkedInteger<int32_t>(lua, 3)));
}

int botWrenchPlayer(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->wrenchPlayer(checkedInteger<uint32_t>(lua, 2)));
}

int botRespawn(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->respawn());
}

int botBuy(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    // A numeric pack id or a store item name both work: the wire carries text.
    const char* item = luaL_checkstring(lua, 2);
    return pushStatus(lua, bot->buy(item));
}

/// bot:dialogReturn(name[, fields]) -- answers an OnDialogRequest, which is how
/// the game asks a question (a door's passcode, a lock's access grant).
///
/// `fields` is the dialog's own `key|value` lines, one per line, and the event
/// payload's `buttons` says which label to name:
///   function onDialog(d)
///     if d.name == "popup" and d.buttons:find("acceptlock") then
///       bot:dialogReturn("popup", "netID|12|\nbuttonClicked|acceptlock")
///     end
///   end
int botDialogReturn(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    const char* name = luaL_checkstring(lua, 2);
    const char* fields = luaL_optstring(lua, 3, "");
    return pushStatus(lua, bot->dialogReturn(name, fields));
}

int botActivate(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->activateTile(checkedInteger<int32_t>(lua, 2),
                                             checkedInteger<int32_t>(lua, 3)));
}

/// bot:enter([pass]) — Lucifer enters the door on the bot's own tile. That is a
/// tile activate on the player's position, which is what `activateTile` sends.
int botEnter(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    const auto player = bot->players().playerSnapshot(bot->localPlayerNetId());
    if (!player) {
        return pushError(lua, ErrorCode::PLAYER_NOT_FOUND, "the bot has no local player yet");
    }
    return pushStatus(lua, bot->activateTile(player->x, player->y));
}

/// bot:retrieve(x, y[, count]) — pull items out of a sucker machine. This is the
/// `dialog_return` sequence Lucifer scripts send by hand; the count is accepted
/// but the engine's retrieve takes all, because the dialog only offers one
/// amount per open.
int botRetrieve(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    const int32_t x = checkedInteger<int32_t>(lua, 2);
    const int32_t y = checkedInteger<int32_t>(lua, 3);
    // Wrench the machine, then answer the dialog it opens. The dialog name is
    // not known here, so the generic sucker-retrieve line is sent; a script that
    // needs a specific dialog uses sendPacket directly.
    const std::string dialog =
        "action|dialog_return\ndialog_name|itemsucker_seed\n" +
        std::string("tilex|") + std::to_string(x) + "\ntiley|" + std::to_string(y) +
        "\nbuttonClicked|retrieveitem\nchk_enablesucking|1|\n";
    const Status wrenched = bot->wrench(x, y);
    if (!wrenched.isOk()) {
        return pushStatus(lua, wrenched);
    }
    return pushStatus(lua, bot->connection().sendText(2, dialog));
}

int botSetDirection(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->setDirection(lua_toboolean(lua, 2) != 0));
}

/// bot:getPath(x, y) — the tile path to (x, y) as an array of {x, y} tables, or
/// nil when no route exists. Read-only: it does not move the bot (Mori getPath).
/// The walking form is `bot:findPath(x, y)`.
int botGetPath(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr || !bot->hasWorld()) {
        lua_pushnil(lua);
        return 1;
    }
    const auto player = bot->players().playerSnapshot(bot->localPlayerNetId());
    if (!player) {
        lua_pushnil(lua);
        return 1;
    }
    const core::Result<bot::PathResult> result = bot::Pathfinder::findDirectional(
        bot->world().world(), player->x, player->y,
        checkedInteger<int32_t>(lua, 2),
        checkedInteger<int32_t>(lua, 3));
    if (result.hasError() || result.value().nodes.empty()) {
        lua_pushnil(lua);
        return 1;
    }
    lua_newtable(lua);
    int index = 1;
    // The first node is the bot's own tile; the path proper starts at node 1.
    const std::vector<bot::PathNode>& nodes = result.value().nodes;
    for (size_t i = 1; i < nodes.size(); ++i) {
        lua_newtable(lua);
        lua_pushinteger(lua, nodes[i].x);
        lua_setfield(lua, -2, "x");
        lua_pushinteger(lua, nodes[i].y);
        lua_setfield(lua, -2, "y");
        lua_seti(lua, -2, index++);
    }
    return 1;
}

/// bot:findPath(x, y) — walk to an absolute tile and return once the bot is
/// there (or the walk fails). Lucifer's name for the movement primitive; it
/// used to be an alias of getPath, which only computed the route, so a script
/// that hits a tile right after the call acted from the old position and
/// nothing happened. `getPath` is still the read-only inspection form.
///
/// The call yields the script every `kFindPathPollMs` while the walk runs, so
/// the frame thread keeps running; the destination is the shared click-to-walk
/// one, advanced one step per bot tick.
int botFindPath(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    if (!bot->hasWorld()) {
        return pushError(lua, ErrorCode::BOT_NO_WORLD, "bot has no world loaded");
    }
    const int32_t x = checkedInteger<int32_t>(lua, 2);
    const int32_t y = checkedInteger<int32_t>(lua, 3);
    const auto player = bot->players().playerSnapshot(bot->localPlayerNetId());
    if (!player) {
        return pushError(lua, ErrorCode::PLAYER_NOT_FOUND, "the bot has no local player yet");
    }
    if (player->x == x && player->y == y) {
        lua_pushboolean(lua, 1);
        return 1;
    }

    FindPathWait* wait = acquireFindPathWait();
    if (wait == nullptr) {
        lua_pushboolean(lua, 0);
        lua_pushstring(lua, "too many scripts are waiting on a walk");
        return 2;
    }
    const uint64_t startedAtMs = steadyNowMs();
    const core::Status started = bot->walkPath(x, y);
    if (!started.isOk() && !bot::pacedOut(started)) {
        releaseFindPathWait(wait);
        return pushError(lua, started.error().code(), started.error().toString().c_str());
    }
    // A paced refusal means "queued": the destination is retained and the next
    // tick steps. The deadline is the route's own length at this bot's walk
    // pace, so a long cross-world route is not cut off while a stuck one gives
    // up instead of idling the script forever.
    const bot::ActionPacer::Settings pacing = bot->pacer().settings();
    const int32_t distance = std::abs(x - player->x) + std::abs(y - player->y);
    const uint64_t perStep =
        static_cast<uint64_t>(pacing.walkMs) + static_cast<uint64_t>(pacing.jitterMs) + 100;
    wait->botId = bot->id();
    wait->x = x;
    wait->y = y;
    wait->deadlineMs =
        startedAtMs + std::max<uint64_t>(10000, perStep * static_cast<uint64_t>(distance) + 5000);
    const auto index = static_cast<size_t>(wait - g_findPathWaits.data());
    lua_pushinteger(lua, static_cast<lua_Integer>(kFindPathPollMs));
    return lua_yieldk(lua, 1, static_cast<lua_KContext>(index), findPathContinuation);
}

/// bot:findWorldPath(x, y) — Lucifer's world-level path. The engine has one
/// pathfinder and this form walks the whole route synchronously with a single
/// pacing attempt per step; prefer `bot:findPath`, which keeps its destination
/// and reports only once the bot is there.
int botFindWorldPath(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    return pushStatus(lua, bot->walkTo(checkedInteger<int32_t>(lua, 2),
                                       checkedInteger<int32_t>(lua, 3)));
}

/// bot:clearConsole() — empties the bot's own log ring.
int botClearConsole(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot != nullptr) {
        bot->clearLog();
    }
    return 0;
}

/// bot:sendPacket(type, text) — a raw text action. Accepts Lucifer's numeric
/// packet type (2 Text, 3 GameMessage) as the first argument. A single string
/// argument is also accepted (the final packet type is then 2), which is the
/// older SylphieJS spelling.
int botSendPacket(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    int type = 2;
    const char* text = nullptr;
    if (lua_isnumber(lua, 2)) {
        type = checkedInteger<int>(lua, 2);
        text = luaL_checkstring(lua, 3);
    } else {
        text = luaL_checkstring(lua, 2);
    }
    return pushStatus(lua, bot->connection().sendText(type, text));
}

/// Reads an integer field from a table, or a fallback.
int32_t tableInt(lua_State* lua, int index, const char* key, int32_t fallback = 0) {
    lua_getfield(lua, index, key);
    const int32_t value = lua_isnumber(lua, -1) ? static_cast<int32_t>(lua_tointeger(lua, -1)) : fallback;
    lua_pop(lua, 1);
    return value;
}

float tableFloat(lua_State* lua, int index, const char* key, float fallback = 0.0f) {
    lua_getfield(lua, index, key);
    const float value = lua_isnumber(lua, -1) ? static_cast<float>(lua_tonumber(lua, -1)) : fallback;
    lua_pop(lua, 1);
    return value;
}

/// bot:sendRaw(packet) — sends a GameUpdatePacket built by a script. The table
/// is the one GameUpdatePacket.new() returns; the named fields map onto the
/// packet header the engine already sends.
int botSendRaw(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    if (lua_type(lua, 2) != LUA_TTABLE) {
        return pushError(lua, ErrorCode::INVALID_ARGUMENT, "sendRaw expects a GameUpdatePacket table");
    }
    protocol::GameUpdatePacket update;
    // `type` and `packet_type` are the same header byte; Lucifer uses `type`.
    update.setPacketType(static_cast<uint8_t>(tableInt(lua, 2, "type", tableInt(lua, 2, "packet_type"))));
    update.setObjectType(static_cast<uint8_t>(tableInt(lua, 2, "object_type")));
    update.setJumpCount(static_cast<uint8_t>(tableInt(lua, 2, "count1")));
    update.setAnimationType(static_cast<uint8_t>(tableInt(lua, 2, "count2")));
    update.setInnerNetId(tableInt(lua, 2, "netid"));
    update.setTargetNetId(tableInt(lua, 2, "target_netid"));
    update.setFlags(static_cast<uint32_t>(tableInt(lua, 2, "flags")));
    update.setFloatVariable(tableFloat(lua, 2, "float_var"));
    update.setValue(static_cast<uint32_t>(tableInt(lua, 2, "item", tableInt(lua, 2, "value"))));
    update.setVectorX(tableFloat(lua, 2, "vec_x", tableFloat(lua, 2, "pos_x")));
    update.setVectorY(tableFloat(lua, 2, "vec_y", tableFloat(lua, 2, "pos_y")));
    update.setVectorX2(tableFloat(lua, 2, "vec2_x", tableFloat(lua, 2, "pos2_x")));
    update.setVectorY2(tableFloat(lua, 2, "vec2_y", tableFloat(lua, 2, "pos2_y")));
    update.setParticleRotation(tableFloat(lua, 2, "particle_rotation"));
    update.setIntX(tableInt(lua, 2, "int_x"));
    update.setIntY(tableInt(lua, 2, "int_y"));
    return pushStatus(lua, bot->connection().sendUpdate(update));
}

/// bot:getWorld() — this bot's world userdata (nil when not in a world).
int botGetWorld(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr || !bot->hasWorld()) {
        lua_pushnil(lua);
        return 1;
    }
    // The world is a live view on the bound bot: identity is shared, so the
    // cached handle is reused when the bot is the script's own.
    if (bot == fetchContext(lua)->bot) {
        lua_getglobal(lua, "__zephyr_world");
        if (lua_isuserdata(lua, -1)) {
            return 1;
        }
        lua_pop(lua, 1);
        lua_getglobal(lua, "getWorld");
        if (lua_isfunction(lua, -1)) {
            lua_call(lua, 0, 1);
            return 1;
        }
        lua_pop(lua, 1);
    }
    lua_pushnil(lua);
    return 1;
}

/// bot:getInventory() — the inventory object for this bot.
int botGetInventory(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        lua_pushnil(lua);
        return 1;
    }
    lua_getglobal(lua, "__zephyr_inventory");
    if (lua_isuserdata(lua, -1)) {
        return 1;
    }
    lua_pop(lua, 1);
    lua_getglobal(lua, "getInventory");
    if (lua_isfunction(lua, -1)) {
        lua_call(lua, 0, 1);
        return 1;
    }
    lua_pushnil(lua);
    return 1;
}

/// bot:getLog() / bot:getConsole() — a { content, contents } view of the bot's
/// own log ring, plus append/clear. Appending writes to the bot's log, so the
/// console and the per-bot log never disagree.
int botGetLog(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    lua_newtable(lua);
    if (bot == nullptr) {
        return 1;
    }
    std::string joined;
    const std::vector<bot::BotLogRecord> records = bot->logRecords();
    for (const bot::BotLogRecord& record : records) {
        joined += record.message;
        joined += '\n';
    }
    lua_pushlstring(lua, joined.data(), joined.size());
    lua_setfield(lua, -2, "content");
    lua_pushlstring(lua, joined.data(), joined.size());
    lua_setfield(lua, -2, "contents");
    return 1;
}

int botGetLogContent(lua_State* lua) {
    // Method form: arguments are (self). Reuse botGetLog.
    return botGetLog(lua);
}

/// bot:getConsole() — same shape as getLog. Lucifer's console is the same text.
int botGetConsole(lua_State* lua) { return botGetLog(lua); }

/// bot:getLogin() — { mac, rid }. The engine stores no mac/rid in a
/// script-visible field, so they are reported empty rather than invented.
int botGetLogin(lua_State* lua) {
    lua_newtable(lua);
    lua_pushstring(lua, "");
    lua_setfield(lua, -2, "mac");
    lua_pushstring(lua, "");
    lua_setfield(lua, -2, "rid");
    return 1;
}

/// bot:getProxy() — the live proxy path of this bot, host:port or empty.
int botGetProxy(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    const std::string label = bot == nullptr ? std::string() : bot->snapshot().activeProxy;
    lua_pushlstring(lua, label.data(), label.size());
    return 1;
}

/// bot:getPlaytime() — seconds since this session started.
int botGetPlaytime(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    const uint64_t ms = bot == nullptr ? 0 : bot->uptimeMs();
    lua_pushinteger(lua, static_cast<lua_Integer>(ms / 1000));
    return 1;
}

/// bot:getAge() / bot:getActiveTime() — the engine does not track an account
/// age or a formatted active time, so both return the session uptime in
/// seconds. Reporting a real number that exists beats an invented one.
int botGetAge(lua_State* lua) { return botGetPlaytime(lua); }

/// bot:getActiveTime() — Lucifer returns a HH:MM:SS string.
int botGetActiveTime(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    const uint64_t seconds = (bot == nullptr ? 0 : bot->uptimeMs()) / 1000;
    char buffer[16];
    const uint64_t hours = seconds / 3600;
    const uint64_t minutes = (seconds / 60) % 60;
    const uint64_t secs = seconds % 60;
    std::snprintf(buffer, sizeof(buffer), "%02llu:%02llu:%02llu",
                  static_cast<unsigned long long>(hours),
                  static_cast<unsigned long long>(minutes),
                  static_cast<unsigned long long>(secs));
    lua_pushstring(lua, buffer);
    return 1;
}

/// bot:getSignal() — latest local Geiger reading, or nil before the first reading.
int botGetSignal(lua_State* lua) {
    const auto* selected = resolveBot(lua, 1);
    const auto signal = selected != nullptr ? selected->lastGeigerSignal() : std::nullopt;
    if (!signal) {
        lua_pushnil(lua);
        return 1;
    }
    lua_createtable(lua, 0, 4);
    lua_pushinteger(lua, signal->x);
    lua_setfield(lua, -2, "x");
    lua_pushinteger(lua, signal->y);
    lua_setfield(lua, -2, "y");
    lua_pushstring(lua, bot::toString(signal->area));
    lua_setfield(lua, -2, "type");
    lua_pushinteger(lua, static_cast<lua_Integer>(signal->atMs));
    lua_setfield(lua, -2, "timestamp_ms");
    return 1;
}

/// bot:getCaptcha() — the captcha link if one arrived. The engine has no captcha
/// surface, so it returns nil.
int botGetCaptcha(lua_State* lua) {
    lua_pushnil(lua);
    return 1;
}

// These compatibility names have no engine-backed implementation yet.
int botSetSkin(lua_State* lua) {
    if (resolveBot(lua, 1) == nullptr)
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    const int32_t skin = checkedInteger<int32_t>(lua, 2);
    if (skin < 1 || skin > 6)
        return pushError(lua, ErrorCode::INVALID_ARGUMENT, "skin must be 1 to 6");
    return pushError(lua, ErrorCode::NOT_IMPLEMENTED, "setSkin is not implemented; no skin change was applied");
}

int botSetCountry(lua_State* lua) {
    luaL_checkstring(lua, 2);
    return pushError(lua, ErrorCode::NOT_IMPLEMENTED, "setCountry is not implemented; no country change was applied");
}

int botUnsupportedIdentity(lua_State* lua) {
    return pushError(lua, ErrorCode::NOT_IMPLEMENTED, "identity updates are not implemented; no change was applied");
}

/// bot:runScript(content) — runs another chunk in this script's environment.
/// The engine's runtime starts one cooperative body per script, so a nested
/// body cannot run here; it reports that rather than silently doing nothing.
int botRunScript(lua_State* lua) {
    luaL_checkstring(lua, 2);
    lua_pushboolean(lua, 0);
    lua_pushstring(lua, "runScript is not supported; use a separate script");
    return 2;
}

/// bot:stopScript() — stops nothing; a script stops itself by returning.
int botStopScript(lua_State* lua) {
    static_cast<void>(lua);
    return 0;
}

int getBot(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    if (context == nullptr) {
        lua_pushnil(lua);
        return 1;
    }
    const bot::Bot* selected = context->bot;
    if (!lua_isnoneornil(lua, 1)) {
        selected = nullptr;
        if (context->bots != nullptr && lua_type(lua, 1) == LUA_TSTRING) {
            selected = context->bots->find(lua_tostring(lua, 1));
        } else if (context->bots != nullptr && lua_isinteger(lua, 1)) {
            const lua_Integer index = lua_tointeger(lua, 1);
            const auto bots = context->bots->all();
            if (index > 0 && static_cast<uint64_t>(index) <= bots.size()) {
                selected = bots[static_cast<size_t>(index - 1)];
            }
        }
    }
    if (selected == nullptr) {
        lua_pushnil(lua);
        return 1;
    }
    // Reuse the cached userdata when possible so identity comparisons hold.
    lua_getglobal(lua, "__zephyr_bot");
    if (lua_isuserdata(lua, -1)) {
        int id = 0;
        if (readObject(lua, -1, kMetatable, id) && static_cast<uint32_t>(id) == selected->id()) {
            return 1;
        }
        lua_pop(lua, 1);
    }
    return pushObject(lua, kMetatable, static_cast<int>(selected->id()));
}

int botHasToken(lua_State* lua) {
    const auto* bot = resolveBot(lua, 1);
    lua_pushboolean(lua, bot != nullptr && !bot->configSnapshot().ltokenKey.empty());
    return 1;
}

int botIsInArea(lua_State* lua) {
    const auto* bot = resolveBot(lua, 1);
    const auto minX = luaL_checkinteger(lua, 2);
    const auto minY = luaL_checkinteger(lua, 3);
    const auto maxX = luaL_checkinteger(lua, 4);
    const auto maxY = luaL_checkinteger(lua, 5);
    const auto player = bot != nullptr && bot->hasWorld() ? bot->players().playerSnapshot(bot->localPlayerNetId()) : std::nullopt;
    lua_pushboolean(lua, player.has_value() && player->x >= minX && player->x <= maxX &&
                         player->y >= minY && player->y <= maxY);
    return 1;
}

/// getBots() — every bot the manager owns, each a Bot userdata. Lucifer scripts
/// iterate this to find their own name among the fleet.
int getBots(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    lua_newtable(lua);
    if (context == nullptr || context->bots == nullptr) {
        if (context != nullptr && context->bot != nullptr) {
            lua_pushinteger(lua, 1);
            pushObject(lua, kMetatable, static_cast<int>(context->bot->id()));
            lua_settable(lua, -3);
        }
        return 1;
    }
    int index = 1;
    for (bot::Bot* bot : context->bots->all()) {
        if (bot == nullptr) {
            continue;
        }
        lua_pushinteger(lua, index++);
        pushObject(lua, kMetatable, static_cast<int>(bot->id()));
        lua_settable(lua, -3);
    }
    return 1;
}

/// Property read for `bot.NAME`. Fields resolve to live values; anything not a
/// field falls through to the method table, so both `bot.name` and `bot:say()`
/// work on the same object.

// -- Per-bot settings from Lua ---------------------------------------------
///
/// The pacing card on the Automation tab edits one door and persists through
/// one door: read the bot's settings, change one field, `Bot::setPacing`
/// (which also updates the durable `config_.pacing` copy), then
/// `BotManager::save()`. These bindings are that same door from Lua, so
/// `bot:walkms(500)` survives a restart in bots.json exactly like the slider.
/// The ranges are the sliders' own (drawAutoFarming); a value outside them is
/// refused rather than silently clamped, because a script should know when the
/// number it asked for is not the number stored.

int setPacingField(lua_State* lua, uint32_t max, void (*apply)(ActionPacer::Settings&, uint32_t),
                   const char* what) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    const lua_Integer requested = luaL_checkinteger(lua, 2);
    if (requested < 0 || requested > static_cast<lua_Integer>(max)) {
        std::string message = std::string("bot:") + what + " accepts 0.." +
                              std::to_string(max) + " ms";
        return pushError(lua, ErrorCode::INVALID_ARGUMENT, message.c_str());
    }
    ActionPacer::Settings settings = bot->config().pacing;
    apply(settings, static_cast<uint32_t>(requested));
    // One door: this writes config_.pacing too, which is what the save
    // below serializes. Editing the pacer alone left the durable copy at
    // the startup numbers (see the pacing slider in BotDetailPanel).
    bot->setPacing(settings);
    if (ScriptContext* context = fetchContext(lua);
        context != nullptr && context->bots != nullptr) {
        static_cast<void>(context->bots->save());
    }
    return pushStatus(lua, Status::ok());
}

int botWalkMs(lua_State* lua) {
    return setPacingField(lua, 3000, [](ActionPacer::Settings& s, uint32_t ms) { s.walkMs = ms; },
                          "walkms");
}

int botTileMs(lua_State* lua) {
    return setPacingField(lua, 2000, [](ActionPacer::Settings& s, uint32_t ms) { s.tileMs = ms; },
                          "tilems");
}

int botChatMs(lua_State* lua) {
    return setPacingField(lua, 5000, [](ActionPacer::Settings& s, uint32_t ms) { s.chatMs = ms; },
                          "chatms");
}

/// The Inventory clock covers drop / wear / collect, which is what the UI
/// calls "drop / wear". `bot:dropms` names it by what it actually paces.
int botDropMs(lua_State* lua) {
    return setPacingField(lua, 2000,
                          [](ActionPacer::Settings& s, uint32_t ms) { s.inventoryMs = ms; },
                          "dropms");
}

int botWarpMs(lua_State* lua) {
    return setPacingField(lua, 30000, [](ActionPacer::Settings& s, uint32_t ms) { s.warpMs = ms; },
                          "warpms");
}

/// `bot:jitterms(n)` is the Dynamic delay switch: the same switch is exactly
/// `jitterMs > 0`, so 0 disables it and n > 0 enables it with the window n.
int botJitterMs(lua_State* lua) {
    return setPacingField(lua, 2000,
                          [](ActionPacer::Settings& s, uint32_t ms) { s.jitterMs = ms; },
                          "jitterms");
}

/// bot:pacing() — the live settings of this bot, in the same keys the config
/// file uses. A dead reference returns nil rather than an empty table, which
/// would read as "configured to nothing".
int botPacing(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        lua_pushnil(lua);
        return 1;
    }
    const ActionPacer::Settings& settings = bot->config().pacing;
    lua_createtable(lua, 0, 6);
    lua_pushinteger(lua, static_cast<lua_Integer>(settings.walkMs));
    lua_setfield(lua, -2, "walk_ms");
    lua_pushinteger(lua, static_cast<lua_Integer>(settings.tileMs));
    lua_setfield(lua, -2, "tile_ms");
    lua_pushinteger(lua, static_cast<lua_Integer>(settings.chatMs));
    lua_setfield(lua, -2, "chat_ms");
    lua_pushinteger(lua, static_cast<lua_Integer>(settings.inventoryMs));
    lua_setfield(lua, -2, "inventory_ms");
    lua_pushinteger(lua, static_cast<lua_Integer>(settings.warpMs));
    lua_setfield(lua, -2, "warp_ms");
    lua_pushinteger(lua, static_cast<lua_Integer>(settings.jitterMs));
    lua_setfield(lua, -2, "jitter_ms");
    return 1;
}

/// bot:autofarm(true|false) — the AutoFarm master switch, the same composite
/// task the Enabled switch queues: PresetLibrary::build("auto-farm") on, and
/// cancelTaskNamed off. Not a field write (bot.auto_farm.enabled would set a
/// field nothing reads); it is the same task toggle the panel makes.
///
/// Disabling when nothing runs is the state the call asked for, so the
/// NOT_RUNNING refusal is swallowed and only a real refusal is returned.
int botAutoFarm(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    if (!lua_isboolean(lua, 2)) {
        return pushError(lua, ErrorCode::INVALID_ARGUMENT, "bot:autofarm(true|false)");
    }
    if (bot->automation() == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "this bot has no automation queue");
    }
    if (lua_toboolean(lua, 2) == 0) {
        const core::Status cancelled = bot->automation()->cancelTaskNamed("auto-farm");
        if (cancelled.error().code() == ErrorCode::NOT_RUNNING) {
            return pushStatus(lua, Status::ok());
        }
        return pushStatus(lua, cancelled);
    }
    if (!bot->hasWorld()) {
        return pushError(lua, ErrorCode::INVALID_ARGUMENT, "the bot needs to be in a world");
    }
    const auto built = bot::PresetLibrary::build("auto-farm", *bot);
    if (built.hasError()) {
        return pushStatus(lua, Error(ErrorCode::INVALID_ARGUMENT, built.error().toString()));
    }
    if (built.value().empty()) {
        return pushStatus(lua, Error(ErrorCode::INVALID_ARGUMENT, "the auto-farm preset is empty"));
    }
    return pushStatus(lua, bot->automation()->enqueue(built.value().front()));
}

/// Zephyr's native rotation API. Unlike Lucifer's mutable rotation object,
/// configuration is one explicit table and Start returns a status immediately.
int rotationConfigure(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    if (!lua_istable(lua, 2)) return pushError(lua, ErrorCode::INVALID_ARGUMENT, "rotation plan must be a table");
    BotConfig config = bot->config();
    lua_getfield(lua, 2, "farms");
    if (lua_istable(lua, -1)) {
        config.rotationWorlds.clear();
        const lua_Integer count = static_cast<lua_Integer>(lua_rawlen(lua, -1));
        for (lua_Integer i = 1; i <= count; ++i) {
            lua_rawgeti(lua, -1, i);
            if (lua_isstring(lua, -1)) config.rotationWorlds.emplace_back(lua_tostring(lua, -1));
            lua_pop(lua, 1);
        }
    }
    lua_pop(lua, 1);
    const auto stringField = [&](const char* key, std::string& value) {
        lua_getfield(lua, 2, key);
        if (lua_isstring(lua, -1)) value = lua_tostring(lua, -1);
        lua_pop(lua, 1);
    };
    const auto numberField = [&](const char* key, uint32_t& value, uint32_t low, uint32_t high) {
        lua_getfield(lua, 2, key);
        if (lua_isinteger(lua, -1)) value = static_cast<uint32_t>(std::clamp<lua_Integer>(
            lua_tointeger(lua, -1), low, high));
        lua_pop(lua, 1);
    };
    stringField("home", config.rotationHomeWorld);
    stringField("seedStorage", config.rotationSeedStorageWorld);
    uint32_t seedId = config.rotationSeedId, blockId = config.rotationBlockId;
    numberField("seedId", seedId, 0, 65535);
    numberField("blockId", blockId, 0, 65535);
    config.rotationSeedId = static_cast<uint16_t>(seedId);
    config.rotationBlockId = static_cast<uint16_t>(blockId);
    numberField("farmSeconds", config.rotationFarmSeconds, 30, 3600);
    numberField("homeSeconds", config.rotationHomeSeconds, 10, 3600);
    numberField("seedDropAmount", config.rotationSeedDropAmount, 1, 200);
    bot->updateConfig(config);
    if (ScriptContext* context = fetchContext(lua); context != nullptr && context->bots != nullptr) {
        static_cast<void>(context->bots->save());
    }
    return pushStatus(lua, Status::ok());
}

int rotationStart(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr || bot->automation() == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot automation is bound to this script");
    }
    if (!bot::isOnline(bot->state())) {
        return pushError(lua, ErrorCode::BOT_DISCONNECTED, "bot must be online for rotation");
    }
    const bot::RotationPlan plan = bot::rotationPlanFromConfig(bot->config());
    const auto* seed = bot->items() != nullptr ? bot->items()->find(plan.seedId) : nullptr;
    if (plan.farms.empty() || seed == nullptr || !seed->isSeedItem()) {
        return pushError(lua, ErrorCode::INVALID_ARGUMENT, "configure farm worlds and a valid seed ID first");
    }
    bot->automation()->cancelAll();
    return pushStatus(lua, bot->automation()->enqueue(
        std::make_shared<bot::FarmRotationTask>(plan), 1));
}

int rotationStop(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr || bot->automation() == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot automation is bound to this script");
    }
    const core::Status status = bot->automation()->cancelTaskNamed("farm rotation");
    if (!status.isOk() && status.error().code() == ErrorCode::NOT_RUNNING) {
        return pushStatus(lua, Status::ok());
    }
    return pushStatus(lua, status);
}

int botRotate(lua_State* lua) {
    if (!lua_isboolean(lua, 2)) return pushError(lua, ErrorCode::INVALID_ARGUMENT, "bot:rotate(true|false)");
    return lua_toboolean(lua, 2) ? rotationStart(lua) : rotationStop(lua);
}

bot::Bot* compatRotationBot(lua_State* lua) {
    ScriptContext* context = fetchContext(lua);
    if (context == nullptr) return nullptr;
    const uint32_t id = static_cast<uint32_t>(lua_tointeger(lua, lua_upvalueindex(1)));
    if (context->bot != nullptr && context->bot->id() == id) return context->bot;
    return context->bots != nullptr ? context->bots->find(id) : nullptr;
}

int compatRotationIndex(lua_State* lua) {
    bot::Bot* bot = compatRotationBot(lua);
    if (bot == nullptr) { lua_pushnil(lua); return 1; }
    const std::string key = luaL_checkstring(lua, 2);
    if (key == "enabled" || key == "status") {
        const bool running = bot->automation() != nullptr &&
            bot->automation()->hasTaskNamed("farm rotation");
        if (key == "enabled") lua_pushboolean(lua, running);
        else lua_pushinteger(lua, running ? 1 : 0);
    } else if (key == "pnb_world") {
        lua_pushstring(lua, bot->config().rotationHomeWorld.c_str());
    } else if (key == "pnb_punch_ms") {
        lua_pushinteger(lua, bot->config().pnbPunchMs);
    } else if (key == "pnb_place_ms") {
        lua_pushinteger(lua, bot->config().pnbPlaceMs);
    } else if (key == "seed_drop_amount") {
        lua_pushinteger(lua, bot->config().rotationSeedDropAmount);
    } else if (key == "pnb_in_home" || key == "auto_rest" || key == "harvest_roots" ||
               key == "dynamic_delay" || key == "visit_random_worlds") {
        lua_pushboolean(lua, key == "pnb_in_home" && !bot->config().rotationHomeWorld.empty());
    } else if (key == "harvest_interval" || key == "plant_interval" ||
               key == "break_interval" || key == "warp_interval") {
        lua_pushnumber(lua, bot->config().pacing.tileMs / 1000.0);
    } else {
        lua_pushnil(lua);
    }
    return 1;
}

int compatRotationNewIndex(lua_State* lua) {
    bot::Bot* bot = compatRotationBot(lua);
    if (bot == nullptr) return luaL_error(lua, "rotation bot no longer exists");
    const std::string key = luaL_checkstring(lua, 2);
    if (key == "enabled") {
        if (!lua_isboolean(lua, 3)) return luaL_error(lua, "rotation.enabled needs a boolean");
        if (bot->automation() == nullptr) return luaL_error(lua, "bot has no automation queue");
        const core::Status status = lua_toboolean(lua, 3)
            ? ([&] {
                const bot::RotationPlan plan = bot::rotationPlanFromConfig(bot->config());
                const auto* seed = bot->items() != nullptr ? bot->items()->find(plan.seedId) : nullptr;
                if (plan.farms.empty() || seed == nullptr || !seed->isSeedItem()) {
                    return core::Status(Error(ErrorCode::INVALID_ARGUMENT,
                        "configure farm worlds and seed ID before enabling rotation"));
                }
                bot->automation()->cancelAll();
                return bot->automation()->enqueue(std::make_shared<bot::FarmRotationTask>(plan), 1);
              })()
            : bot->automation()->cancelTaskNamed("farm rotation");
        if (!status.isOk() && !(lua_toboolean(lua, 3) == 0 &&
                                status.error().code() == ErrorCode::NOT_RUNNING)) {
            return luaL_error(lua, "%s", status.error().toString().c_str());
        }
        return 0;
    }
    BotConfig config = bot->config();
    bool changed = false;
    if (key == "pnb_world" && lua_isstring(lua, 3)) {
        config.rotationHomeWorld = lua_tostring(lua, 3);
        changed = true;
    } else if (key == "pnb_punch_ms" && lua_isnumber(lua, 3)) {
        config.pnbPunchMs = static_cast<uint32_t>(
            std::clamp<lua_Integer>(lua_tointeger(lua, 3), 10, 60000));
        changed = true;
    } else if (key == "pnb_place_ms" && lua_isnumber(lua, 3)) {
        config.pnbPlaceMs = static_cast<uint32_t>(
            std::clamp<lua_Integer>(lua_tointeger(lua, 3), 10, 60000));
        changed = true;
    } else if (key == "seed_drop_amount" && lua_isnumber(lua, 3)) {
        config.rotationSeedDropAmount = static_cast<uint32_t>(std::clamp<lua_Integer>(
            lua_tointeger(lua, 3), 1, 200));
        changed = true;
    }
    if (changed) {
        bot->updateConfig(config);
        if (ScriptContext* context = fetchContext(lua);
            context != nullptr && context->bots != nullptr) static_cast<void>(context->bots->save());
        return 0;
    }
    // Preserve unknown Lucifer fields for scripts that inspect what they wrote.
    lua_pushvalue(lua, 2);
    lua_pushvalue(lua, 3);
    lua_rawset(lua, 1);
    return 0;
}

/// bot:autocollect(true|false) — the AutoCollect filter of the farm config.
/// Config overwrites it live: the composite farm task re-reads it every tick,
/// so a farm already running picks it up without being re-queued. The change
/// persists through the same one-door save as the sliders.
int botAutoCollect(lua_State* lua) {
    bot::Bot* bot = resolveBot(lua, 1);
    if (bot == nullptr) {
        return pushError(lua, ErrorCode::BOT_NOT_FOUND, "no bot is bound to this script");
    }
    if (!lua_isboolean(lua, 2)) {
        return pushError(lua, ErrorCode::INVALID_ARGUMENT, "bot:autocollect(true|false)");
    }
    BotConfig::AutoFarmSettings settings = bot->config().autoFarm;
    settings.autoCollect = lua_toboolean(lua, 2) == 1;
    bot->setAutoFarmSettings(settings);
    if (ScriptContext* context = fetchContext(lua);
        context != nullptr && context->bots != nullptr) {
        static_cast<void>(context->bots->save());
    }
    return pushStatus(lua, Status::ok());
}

/// Pushes the value of a bot property and returns true when `key` is one.
///
/// The properties are the names a script reads as values (`bot.x`,
/// `bot.status`, `bot.name`, ...). They are answered here, before the methods
/// table is consulted, because several of them are spelled like a method as
/// well: the methods table carries "x", "y", "name" and "ping" for the
/// `bot:getX()`-style calls, and looking there first turned every property
/// read into a *function value*. A script doing `bot.x + 1` then died with
/// "attempt to perform arithmetic on a function value", and one comparing
/// `bot.x` with a number died with "attempt to compare function with number".
/// The reference clients push these as plain fields, so the property wins
/// here too; the method spellings (`getX`, `getY`, `getPing`) still answer.
bool pushBotProperty(lua_State* lua, bot::Bot* bot, const std::string& key) {
    if (bot == nullptr) {
        return false;
    }
    if (key == "name") {
        lua_pushstring(lua, bot->name().c_str());
    } else if (key == "id") {
        lua_pushinteger(lua, static_cast<lua_Integer>(bot->id()));
    } else if (key == "growid" || key == "username") {
        lua_pushstring(lua, bot->config().username.c_str());
    } else if (key == "status") {
        lua_pushstring(lua, botStatusName(bot->state()));
    } else if (key == "auto_reconnect") {
        lua_pushboolean(lua, bot->config().autoReconnect ? 1 : 0);
    } else if (key == "rotation") {
        lua_newtable(lua);
        lua_newtable(lua);
        lua_pushinteger(lua, static_cast<lua_Integer>(bot->id()));
        lua_pushcclosure(lua, compatRotationIndex, 1);
        lua_setfield(lua, -2, "__index");
        lua_pushinteger(lua, static_cast<lua_Integer>(bot->id()));
        lua_pushcclosure(lua, compatRotationNewIndex, 1);
        lua_setfield(lua, -2, "__newindex");
        lua_setmetatable(lua, -2);
    } else if (key == "world") {
        lua_pushstring(lua, bot->hasWorld() ? bot->world().name().c_str() : "");
    } else if (key == "netid" || key == "netId") {
        lua_pushinteger(lua, bot->localPlayerNetId());
    } else if (key == "x") {
        const auto player = bot->players().playerSnapshot(bot->localPlayerNetId());
        lua_pushinteger(lua, !player ? 0 : player->x);
    } else if (key == "y") {
        const auto player = bot->players().playerSnapshot(bot->localPlayerNetId());
        lua_pushinteger(lua, !player ? 0 : player->y);
    } else if (key == "ping") {
        lua_pushinteger(lua, static_cast<lua_Integer>(bot->connection().stats().pingMs));
    } else if (key == "gem_count") {
        lua_pushinteger(lua, static_cast<lua_Integer>(bot->gems()));
    } else if (key == "level") {
        lua_pushnil(lua);
    } else if (key == "auto_collect") {
        // The real filter this bot's farm config carries, not "does an
        // automation object exist" -- the two are unrelated.
        lua_pushboolean(lua, bot->config().autoFarm.autoCollect ? 1 : 0);
    } else if (key == "auto_farm") {
        // The AutoFarm master switch, derived from the task queue the same way
        // the Enabled switch on the AutoFarm card is.
        lua_pushboolean(lua, bot->automation() != nullptr &&
                                 bot->automation()->hasTaskNamed("auto-farm")
                             ? 1
                             : 0);
    } else if (key == "collect_range") {
        lua_pushinteger(lua, static_cast<lua_Integer>(bot->collectRangeTiles()));
    } else {
        return false;
    }
    return true;
}

/// The global `bot`: the same object `getBot()` hands out, for the scripts
/// that use it directly.
///
/// It is a proxy table, not the object itself: the bot a script is bound to can
/// change while the script runs (the Scripts panel binds one when the script
/// starts), and a proxy resolves the current one on every read. A script that
/// uses `bot.x` therefore gets the same answer as one that calls
/// `getBot().x`, and a script with no bot bound reads nil instead of dying on
/// the proxy itself.
int botGlobalIndex(lua_State* lua) {
    // Stack: proxy, key.
    lua_getglobal(lua, "getBot");
    lua_call(lua, 0, 1);
    if (!lua_istable(lua, -1) && !lua_isuserdata(lua, -1)) {
        lua_pop(lua, 1);
        lua_pushnil(lua);
        return 1;
    }
    // The bot object answers the key through its own metatable, so a property
    // read here is the same read `getBot().x` is.
    lua_pushvalue(lua, 2);
    lua_gettable(lua, -2);
    return 1;
}

int botIndex(lua_State* lua) {
    // Stack: self, key.
    if (lua_type(lua, 2) != LUA_TSTRING) {
        lua_pushnil(lua);
        return 1;
    }
    const std::string key = lua_tostring(lua, 2);
    bot::Bot* bot = resolveBot(lua, 1);

    // A property wins over a method of the same name: `bot.x` is the tile the
    // bot stands on, not the function that answers it.
    if (pushBotProperty(lua, bot, key)) {
        return 1;
    }

    // Not a property: the methods table.
    lua_getmetatable(lua, 1);
    lua_getfield(lua, -1, "methods");
    if (!lua_istable(lua, -1)) {
        lua_pop(lua, 2);
        lua_pushnil(lua);
        return 1;
    }
    lua_getfield(lua, -1, key.c_str());
    if (lua_isfunction(lua, -1)) {
        return 1;
    }
    lua_pop(lua, 3);

    // A field the script set on this object (botNewIndex stored it in the
    // user value table). An unset one is nil, which is what an unknown key
    // has always meant.
    lua_getiuservalue(lua, 1, 1);
    lua_getfield(lua, -1, key.c_str());
    return 1;
}

/// Property write for `bot.auto_collect = true`, `bot.collect_range = 3` (and
/// the `bot.auto_farm` read above). The two writeable keys go through the same
/// doors the AutoFarm card uses -- `setAutoFarmSettings` / `setCollectRangeTiles`
/// -- and persist through the same one-door save; every other field is stored
/// in the object's user value table (see pushObject) so a script that keeps
/// its own state on the bot does not error, and reads it back through botIndex.
int botNewIndex(lua_State* lua) {
    // Stack: self, key, value.
    const std::string key = lua_type(lua, 2) == LUA_TSTRING ? std::string(lua_tostring(lua, 2))
                                                           : std::string();
    if (key == "auto_collect" || key == "collect_range" || key == "auto_reconnect") {
        bot::Bot* bot = resolveBot(lua, 1);
        if (bot == nullptr) {
            return luaL_error(lua, "no bot is bound to this script");
        }
        if (key == "auto_collect") {
            if (!lua_isboolean(lua, 3)) {
                return luaL_error(lua, "bot.auto_collect takes a boolean");
            }
            BotConfig::AutoFarmSettings settings = bot->config().autoFarm;
            settings.autoCollect = lua_toboolean(lua, 3) == 1;
            bot->setAutoFarmSettings(settings);
        } else if (key == "auto_reconnect") {
            if (!lua_isboolean(lua, 3)) {
                return luaL_error(lua, "bot.auto_reconnect takes a boolean");
            }
            bot->setAutoReconnect(lua_toboolean(lua, 3) == 1);
        } else {
            const lua_Integer tiles = luaL_checkinteger(lua, 3);
            if (tiles < 1 || tiles > BotConfig::kMaxCollectRangeTiles) {
                return luaL_error(lua, "bot.collect_range accepts 1..%d",
                                  static_cast<int>(BotConfig::kMaxCollectRangeTiles));
            }
            bot->setCollectRangeTiles(static_cast<int32_t>(tiles));
        }
        if (ScriptContext* context = fetchContext(lua);
            context != nullptr && context->bots != nullptr) {
            static_cast<void>(context->bots->save());
        }
        return 0;
    }
    lua_getiuservalue(lua, 1, 1);          // the object's field table
    if (!lua_istable(lua, -1)) {
        // No table to write into (an object from another path); swallowing the
        // assignment is better than writing through an invalid index.
        lua_pop(lua, 1);
        return 0;
    }
    lua_pushvalue(lua, 2);
    lua_pushvalue(lua, 3);
    lua_rawset(lua, -3);
    lua_pop(lua, 1);
    return 0;
}

const luaL_Reg kBotMethods[] = {
    {"connect", botConnect},
    {"disconnect", botDisconnect},
    {"move", botMove},
    {"moveTile", botMoveTile},
    {"moveTo", botMoveOffset},
    {"moveLeft", botMoveLeft},
    {"moveRight", botMoveRight},
    {"moveUp", botMoveUp},
    {"moveDown", botMoveDown},
    {"isInWorld", botIsInWorld},
    {"walkTo", botWalkTo},
    {"punch", botPunch},
    {"hit", botPunch},
    {"wrench", botWrench},
    {"wrenchPlayer", botWrenchPlayer},
    {"place", botPlace},
    {"drop", botDrop},
    {"fastDrop", botFastDrop},
    {"trash", botTrash},
    {"fastTrash", botFastTrash},
    {"wear", botWear},
    {"use", botWear},
    {"unwear", botUnwear},
    {"buy", botBuy},
    {"dialogReturn", botDialogReturn},
    {"activate", botActivate},
    {"active", botActivate},
    {"enter", botEnter},
    {"retrieve", botRetrieve},
    {"respawn", botRespawn},
    {"setDirection", botSetDirection},
    {"face", botSetDirection},
    {"isInTile", botIsInTile},
    {"isInArea", botIsInArea},
    {"getPath", botGetPath},
    {"findPath", botFindPath},
    {"snapshot", botSnapshot},
    {"waitForWorld", botWaitForWorld},
    {"waitForInventory", botWaitForInventory},
    {"findWorldPath", botFindWorldPath},
    {"getWorld", botGetWorld},
    {"getInventory", botGetInventory},
    {"getLog", botGetLogContent},
    {"getConsole", botGetConsole},
    {"getLogin", botGetLogin},
    {"getProxy", botGetProxy},
    {"getPlaytime", botGetPlaytime},
    {"getAge", botGetAge},
    {"getActiveTime", botGetActiveTime},
    {"getSignal", botGetSignal},
    {"getCaptcha", botGetCaptcha},
    {"walkms", botWalkMs},
    {"tilems", botTileMs},
    {"chatms", botChatMs},
    {"dropms", botDropMs},
    {"warpms", botWarpMs},
    {"jitterms", botJitterMs},
    {"pacing", botPacing},
    {"autofarm", botAutoFarm},
    {"rotate", botRotate},
    {"autocollect", botAutoCollect},
    {"setSkin", botSetSkin},
    {"setCountry", botSetCountry},
    {"setMac", botUnsupportedIdentity},
    {"setRid", botUnsupportedIdentity},
    {"updateBot", botUnsupportedIdentity},
    {"runScript", botRunScript},
    {"stopScript", botStopScript},
    {"getPing", botGetPing},
    {"hasToken", botHasToken},
    {"isWearing", botIsWearing},
    {"collectObject", botCollectObject},
    {"collect", botCollectObject},
    {"clearConsole", botClearConsole},
    {"sendPacket", botSendPacket},
    {"sendPacketText", botSendPacket},
    {"sendRaw", botSendRaw},
    {"say", botSay},
    {"join", botJoin},
    {"warp", botWarp},
    {"leaveWorld", botLeave},
    {"state", botState},
    {"x", botX},
    {"y", botY},
    {"name", botName},
    {"ping", botPing},
    {"getX", botX},
    {"getY", botY},
    {nullptr, nullptr},
};

const luaL_Reg kBotFunctions[] = {
    {"getBot", getBot},
    {"getBots", getBots},
    {nullptr, nullptr},
};

} // namespace

void installBotApi(lua_State* lua) {
    const int metatable = lua_gettop(lua);

    luaL_newmetatable(lua, kMetatable);

    // A `methods` table holds the callable surface. The metatable's __index is a
    // function so a property read can consult that table and then the live bot
    // fields, and __newindex lets a script set auto_collect style flags without
    // erroring. This is what makes `bot.name` a value while `bot:say()` still
    // resolves to a function.
    lua_newtable(lua);
    luaL_setfuncs(lua, kBotMethods, 0);
    lua_setfield(lua, -2, "methods");

    lua_pushcfunction(lua, botIndex);
    lua_setfield(lua, -2, "__index");
    lua_pushcfunction(lua, botNewIndex);
    lua_setfield(lua, -2, "__newindex");

    lua_pushstring(lua, kTypeName);
    lua_setfield(lua, -2, "__type");
    lua_pushstring(lua, "Zephyr.Bot");
    lua_setfield(lua, -2, "__name");
    lua_pop(lua, 1);

    for (const luaL_Reg* entry = kBotFunctions; entry->name != nullptr; ++entry) {
        lua_pushcfunction(lua, entry->func);
        lua_setglobal(lua, entry->name);
    }

    // The global `bot`, for the scripts that use it instead of getBot().
    lua_newtable(lua);
    lua_newtable(lua);
    lua_pushcfunction(lua, botGlobalIndex);
    lua_setfield(lua, -2, "__index");
    lua_setmetatable(lua, -2);
    lua_setglobal(lua, "bot");

    lua_newtable(lua);               // zephyr
    lua_newtable(lua);               // zephyr.rotation
    lua_pushcfunction(lua, rotationConfigure);
    lua_setfield(lua, -2, "configure");
    lua_pushcfunction(lua, rotationStart);
    lua_setfield(lua, -2, "start");
    lua_pushcfunction(lua, rotationStop);
    lua_setfield(lua, -2, "stop");
    lua_setfield(lua, -2, "rotation");
    lua_setglobal(lua, "zephyr");

    // Types are registered in the registry so readObject can compare them.
    luaL_getmetatable(lua, kMetatable);
    lua_setfield(lua, LUA_REGISTRYINDEX, kMetatable);

    static_cast<void>(metatable);
}

} // namespace zephyr::scripting
