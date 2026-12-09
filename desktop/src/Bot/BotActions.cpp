#include "Bot/BotActions.hpp"
#include "Bot/Bot.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"
#include <algorithm>
#include <cmath>


namespace zephyr::bot {

Result<MaterialPickup> pickupMaterials(Bot& bot,std::span<const uint16_t> required) {
    const auto* player=bot.localPlayer();
    if(!bot.hasWorld() || !player || !bot.inventoryReceived()) return MaterialPickup::Waiting;
    const auto generation=bot.worldGeneration();
    const int32_t startX=player->x,startY=player->y;
    const auto capacity=bot.serverInventoryCapacity();
    const bool noNewSlot=bot.inventory().isFull() ||
        (capacity!=0 && bot.inventory().usedSlots()>=capacity);
    const auto maxNodes=bot.configSnapshot().pathfindingMaxNodes;
    const auto& world=bot.world().world();
    auto drops=world.droppedItems();
    std::erase_if(drops,[&](const auto& drop) {
        return std::ranges::find(required,drop.itemId)==required.end() || bot.isProtectedDrop(drop) ||
            !std::isfinite(drop.x)||!std::isfinite(drop.y)||drop.x<0||drop.y<0 ||
            drop.x>=world.width()*32.0f || drop.y>=world.height()*32.0f ||
            bot.inventory().countOf(drop.itemId)>=200 ||
            (noNewSlot && !bot.inventory().has(drop.itemId));
    });
    const auto distance=[&](const auto& drop){return std::abs(startX-drop.tileX())+std::abs(startY-drop.tileY());};
    std::ranges::stable_sort(drops,{},distance);
    for(const auto& drop:drops) {
        if(generation!=bot.worldGeneration()) return Error(ErrorCode::BOT_PATH_INVALIDATED,"World changed during material pickup.");
        if(distance(drop)<=1) {
            const auto result=bot.collectObject(drop.x,drop.y,drop.uid);
            if(pacedOut(result)) return MaterialPickup::Waiting;
            return result.isOk()?Result<MaterialPickup>(MaterialPickup::Requested):Result<MaterialPickup>(result.error());
        }
        const int32_t x=drop.tileX(),y=drop.tileY();
        const PathNode goals[]={{x,y},{x-1,y},{x+1,y},{x,y-1},{x,y+1}};
        for(const auto& goal:goals) {
            if(!world.inBounds(goal.x,goal.y)||!world.isWalkable(goal.x,goal.y)) continue;
            const auto path=Pathfinder::findDirectional(world,startX,startY,goal.x,goal.y,maxNodes);
            if(path.hasError()||path.value().nodes.size()<2) continue;
            if(generation!=bot.worldGeneration()) return Error(ErrorCode::BOT_PATH_INVALIDATED,"World changed during material routing.");
            const auto* current=bot.localPlayer();
            if(!current || current->x!=startX || current->y!=startY) return MaterialPickup::Waiting;
            const auto& step=path.value().nodes[1];
            const auto result=bot.moveTo(step.x,step.y);
            if(pacedOut(result)) return MaterialPickup::Waiting;
            return result.isOk()?Result<MaterialPickup>(MaterialPickup::Moving):Result<MaterialPickup>(result.error());
        }
    }
    return MaterialPickup::Waiting;
}

const char* toString(ActionType type) noexcept {
    switch (type) {
    case ActionType::Move: return "move";
    case ActionType::Walk: return "walk";
    case ActionType::Punch: return "punch";
    case ActionType::Place: return "place";
    case ActionType::Collect: return "collect";
    case ActionType::Drop: return "drop";
    case ActionType::Wear: return "wear";
    case ActionType::Say: return "say";
    case ActionType::JoinWorld: return "join world";
    case ActionType::LeaveWorld: return "leave world";
    }
    return "unknown";
}

const char* toString(ActionState state) noexcept {
    switch (state) {
    case ActionState::Queued: return "queued";
    case ActionState::Running: return "running";
    case ActionState::Completed: return "completed";
    case ActionState::Failed: return "failed";
    case ActionState::Cancelled: return "cancelled";
    case ActionState::TimedOut: return "timed out";
    }
    return "unknown";
}

std::string ActionResult::describe() const {
    std::string out(toString(type));
    out += ok() ? " ok" : " failed";
    if (!ok() && !error.message().empty()) {
        out += ": ";
        out += error.message();
    }
    if (!detail.empty()) {
        out += " (";
        out += detail;
        out += ')';
    }
    return out;
}

// The action queue that used to live here was removed: nothing ever submitted
// to it. `Bot::executeAction` is the path the automation, the two verbs and the
// UI all take, and it runs an action immediately through the pacer -- so the
// queue's validate/submit/pending/paused machinery had no caller in `src/`, and
// `Bot::toJson` (its only indirect entry point) was itself unreachable.

} // namespace zephyr::bot
