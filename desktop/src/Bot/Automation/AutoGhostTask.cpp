#include "Bot/Automation/AutoGhostTask.hpp"
#include <algorithm>
#include <cmath>
#include <chrono>
#include <limits>

namespace zephyr::bot {
namespace {
std::string_view worldName(std::string_view target) {
    return target.substr(0,target.find('|'));
}
bool validSupplyWorld(std::string_view target) {
    if (target.empty()) return true;
    const auto door=target.find('|');
    return target.size()<=32 && !worldName(target).empty() &&
        (door==std::string_view::npos || (door+1<target.size() && target.find('|',door+1)==std::string_view::npos)) &&
        std::ranges::all_of(target,[](unsigned char c){return c>0x20 && c<0x7f;});
}
void normalizeWorld(std::string& target) {
    for(size_t i=0;i<worldName(target).size();++i)
        if(target[i]>='a' && target[i]<='z') target[i]=static_cast<char>(target[i]-'a'+'A');
}
}

const char* toString(GhostHuntPhase phase) noexcept {
    switch (phase) {
    case GhostHuntPhase::Restocking: return "Restocking supplies";
    case GhostHuntPhase::Storing: return "Storing rewards";
    case GhostHuntPhase::Returning: return "Returning to hunt";
    case GhostHuntPhase::Idle: return "Idle";
    case GhostHuntPhase::Preparing: return "Preparing equipment";
    case GhostHuntPhase::Searching: return "Searching";
    case GhostHuntPhase::Approaching: return "Following ghost";
    case GhostHuntPhase::Placing: return "Placing jar";
    case GhostHuntPhase::Arming: return "Arming jar";
    case GhostHuntPhase::Capturing: return "Capturing";
    case GhostHuntPhase::Collecting: return "Collecting reward";
    case GhostHuntPhase::Completed: return "Completed";
    case GhostHuntPhase::Failed: return "Stopped with error";
    case GhostHuntPhase::Stopped: return "Stopped";
    }
    return "Unknown";
}

core::Status AutoGhostTask::validate(const BotConfig::AutoGhostSettings& s) {
    if (s.world.size()>32 || !std::ranges::all_of(s.world,[](unsigned char c) {
        return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9');
    })) return Error(ErrorCode::INVALID_ARGUMENT,"Use a world name with up to 32 letters/digits, or leave it empty.");
    if (!validSupplyWorld(s.pickupWorld) || !validSupplyWorld(s.storageWorld))
        return Error(ErrorCode::INVALID_ARGUMENT,"Use WORLD or WORLD|DOOR for pickup and storage worlds (up to 32 characters).");
    if (s.targetCount<0 || s.targetCount>100000 || s.maxMisses<1 || s.maxMisses>100 ||
        s.shotIntervalMs<150 || s.shotIntervalMs>2000 || s.idleTimeoutSeconds<10 || s.idleTimeoutSeconds>3600)
        return Error(ErrorCode::INVALID_ARGUMENT,"Invalid ghost target, retry, shot interval or search timeout.");
    return Status::ok();
}

bool AutoGhostTask::supportedSite(const game::World& world, int32_t x, int32_t jarY) {
    return world.inBounds(x,jarY-1) && world.inBounds(x,jarY+1) &&
        world.isWalkable(x,jarY-1) && world.tileAt(x,jarY).foreground==0 &&
        world.tileAt(x,jarY+1).foreground!=0 && !world.isWalkable(x,jarY+1);
}

std::optional<AutoGhostTask::Site> AutoGhostTask::captureSite(const game::World& world, const game::Npc& ghost, uint64_t now) {
    const auto position=ghost.positionAt(now);
    if (ghost.type!=game::npcType::kGhost || !position || position->first<0 || position->second<0 ||
        position->first>=world.width()*32.0f || position->second>=world.height()*32.0f) return {};
    const int32_t gx=static_cast<int32_t>(position->first/32.0f), gy=static_cast<int32_t>(position->second/32.0f);
    std::optional<Site> best;
    int64_t bestDistance=std::numeric_limits<int64_t>::max();
    const auto guard=world.readGuard();
    // Ghosts fly through terrain; only the player's stance and supported jar are grounded.
    for(int32_t y=std::max(1,gy+2);y+1<world.height();++y) {
        for(int32_t x=0;x<world.width();++x) {
            if(!supportedSite(world,x,y)) continue;
            const int64_t dx=x-gx,dy=y-(gy+2),distance=dx*dx+dy*dy;
            if(distance<bestDistance) {bestDistance=distance;best=Site{x,y};}
        }
    }
    return best;
}

bool AutoGhostTask::ghostClose(const game::Npc& ghost, const game::Player& player, uint64_t now) {
    const auto position=ghost.positionAt(now);
    if(!position) return false;
    const float dx=position->first-player.x*32.0f,dy=position->second-player.y*32.0f;
    // Operator-specified lure geometry: ghost above the player, player above the jar.
    return dx*dx+dy*dy<=48.0f*48.0f && dy<=16.0f;
}

std::optional<uint16_t> AutoGhostTask::item(const Bot& bot, std::string_view name) const {
    const auto* definition=bot.items()?bot.items()->find(name):nullptr;
    if (!definition || definition->id==0 || definition->id>=game::kEmptySlot) return {};
    return static_cast<uint16_t>(definition->id);
}
bool AutoGhostTask::wearing(const Bot& bot, uint16_t id) const {
    const auto clothing=bot.players().clothingSnapshot(bot.localPlayerNetId());
    return clothing && std::ranges::find(*clothing,id)!=clothing->end();
}
void AutoGhostTask::phase(Bot& bot, GhostHuntPhase phase, const char* detail) {
    const bool changed=state_.phase!=phase || state_.detail!=detail;
    state_.phase=phase; state_.detail=detail;
    bot.setGhostHuntSnapshot(state_);
    if (changed) bot.log(core::LogLevel::Info,"AutoGhost: %s",detail);
}
TaskState AutoGhostTask::fail(Bot& bot, const char* detail) {
    bot.stopWalk(); phase(bot,GhostHuntPhase::Failed,detail); return TaskState::Failed;
}
core::Status AutoGhostTask::start(Bot& bot) {
    const std::lock_guard lock(stateMutex_);
    const auto valid=validate(settings_); if (!valid.isOk()) return valid;
    if (!isOnline(bot.state()) || bot.configSnapshot().startPaused)
        return Error(ErrorCode::BOT_INVALID_STATE,"Connect and resume the bot before hunting ghosts.");
    const auto gun=item(bot,"Neutron Gun"), pack=item(bot,"Neutron Pack"), jar=item(bot,"Ghost Jar");
    if (!gun || !pack || !jar)
        return Error(ErrorCode::ITEM_NOT_FOUND,"The item database must contain Neutron Gun, Neutron Pack and Ghost Jar.");
    equipment_={*gun,*pack}; jar_=*jar;
    filled_=item(bot,"Ghost-In-A-Jar").value_or(0); seed_=item(bot,"Ghost Jar Seed").value_or(0);
    normalizeWorld(settings_.world); normalizeWorld(settings_.pickupWorld); normalizeWorld(settings_.storageWorld);
    huntWorld_=settings_.world.empty()?bot.world().name():settings_.world;
    if(huntWorld_.empty()) return Error(ErrorCode::BOT_NO_WORLD,"Enter a world or configure the hunt world first.");
    state_={}; stopped_=false; bot.stopWalk();
    phase(bot,GhostHuntPhase::Preparing,"Checking supplies and equipping the ghost hunting set.");
    return Status::ok();
}

TaskState AutoGhostTask::finishAttempt(Bot& bot, uint64_t now, bool captured) {
    bot.stopWalk();
    bot.log(core::LogLevel::Info,"AutoGhost attempt: target=%u jar=%d,%d shots=%u out_of_range=%u invalid_aim=%u reward=%s",
        state_.target ? static_cast<unsigned>(*state_.target) : 256u, state_.jarX, state_.jarY,
        state_.shots-shotsBefore_, outOfRange_, invalidAim_, captured ? "confirmed" : "unconfirmed");
    const auto npcs=bot.world().world().npcs();
    const auto target=std::ranges::find_if(npcs,[&](const auto& npc){return state_.target && npc.id==*state_.target;});
    if(target!=npcs.end()) {
        const auto position=target->positionAt(now);
        bot.log(core::LogLevel::Info,"AutoGhost target: anchor=%.1f,%.1f destination=%.1f,%.1f speed=%.1f age_ms=%llu predicted=%.1f,%.1f",
            target->x,target->y,target->destX,target->destY,target->variant,
            static_cast<unsigned long long>(now>=target->observedAtMs?now-target->observedAtMs:0),
            position?position->first:target->x,position?position->second:target->y);
    }
    if (state_.target) retryAfter_[*state_.target]=now+3000;
    const std::array<uint16_t,2> rewards{filled_,seed_};
    const std::array<uint32_t,2> baselines{rewardBefore_,seedBefore_};
    for(size_t i=0;i<rewards.size();++i) {
        const auto count=rewards[i]?bot.inventory().countOf(rewards[i]):0;
        const auto gained=count>baselines[i]?count-baselines[i]:0;
        earned_[i]+=gained; state_.rewards+=gained;
    }
    if (captured) { ++state_.captured; consecutiveMisses_=0; }
    else { ++state_.missed; ++consecutiveMisses_; }
    state_.target.reset(); state_.jarX=state_.jarY=-1;
    if (consecutiveMisses_>=static_cast<uint32_t>(settings_.maxMisses)) return fail(bot,"Consecutive capture limit reached; check jar placement, ghost movement and equipment.");
    if(!settings_.storageWorld.empty() && (earned_[0] || earned_[1])) {
        supplyDeadline_=now+60000; worldReady_=false;
        phase(bot,GhostHuntPhase::Storing,"Taking only this hunt's rewards to the storage world.");
        return TaskState::Waiting;
    }
    return resumeHunt(bot,now);
}

TaskState AutoGhostTask::resumeHunt(Bot& bot, uint64_t now) {
    if(settings_.targetCount>0 && state_.captured>=static_cast<uint32_t>(settings_.targetCount)) {
        phase(bot,GhostHuntPhase::Completed,"Requested ghost captures confirmed by inventory rewards.");
        return TaskState::Completed;
    }
    searchDeadline_=now+static_cast<uint64_t>(settings_.idleTimeoutSeconds)*1000;
    nextAction_=now+250;
    phase(bot,GhostHuntPhase::Searching,"Watching ghosts; lure one close before placing a supported jar.");
    return TaskState::Waiting;
}

TaskState AutoGhostTask::shoot(Bot& bot, const game::Npc& ghost, uint64_t now, uint64_t positionTime) {
    if (!wearing(bot,equipment_[0]) || !wearing(bot,equipment_[1])) return fail(bot,"Gun or pack was unequipped during the hunt.");
    const auto position = ghost.positionAt(positionTime);
    if (!position || position->first < 0 || position->second < 0 ||
        position->first >= bot.world().world().width()*32.0f || position->second >= bot.world().world().height()*32.0f) {
        ++invalidAim_; shotAt_=now+settings_.shotIntervalMs; return TaskState::Waiting;
    }
    if(now<shotAt_) return TaskState::Waiting;
    const auto* player=bot.localPlayer();
    if (!player) return fail(bot,"Local player disappeared while aiming.");
    const bool anchored=state_.phase==GhostHuntPhase::Placing || state_.phase==GhostHuntPhase::Arming || state_.phase==GhostHuntPhase::Capturing;
    if (anchored && (player->x!=state_.jarX || player->y!=state_.jarY-1)) {
        // A server position echo can correct the optimistic walk model right
        // after placement, and a contact slowing can nudge one tile. Walking
        // back is what a person does; quitting here threw away the jar (live log
        // 13:03:24: "Player moved away" 0.25 s after the jar was confirmed while
        // the model still stood on the stance). Only a genuine departure ends it.
        const int32_t offX=std::abs(player->x-state_.jarX);
        const int32_t offY=std::abs(player->y-(state_.jarY-1));
        if (offX+offY<=2 && now>=walkAt_) {
            walkAt_=now+250;
            static_cast<void>(bot.walkTo(state_.jarX,state_.jarY-1));
            return TaskState::Waiting;
        }
        bot.log(core::LogLevel::Info,"AutoGhost stance: player=%d,%d jar=%d,%d",player->x,player->y,state_.jarX,state_.jarY);
        return fail(bot,"Player moved away from the armed jar; stopping to avoid wasting more jars.");
    }
    const int32_t aimX=static_cast<int32_t>(position->first/32.0f);
    const int32_t aimY=static_cast<int32_t>(position->second/32.0f);
    // A punch beyond the server's reach is answered with a refusal and still
    // spends the shared tile pacer, so it buys nothing. The caller walks toward
    // the new stance; keep the shot clock free for when the ghost is in reach.
    // The live log showed 12-14 such wasted aims per attempt.
    if (!bot.inPunchReach(aimX,aimY)) {
        return TaskState::Waiting;
    }
    const auto result=bot.punch(aimX,aimY,false);
    shotAt_=now+settings_.shotIntervalMs;
    if (pacedOut(result)) return TaskState::Waiting;
    if (!result.isOk()) {
        // An escaped ghost can leave punch reach; let this jar expire without chasing away from it.
        if (result.error().code()==ErrorCode::INVALID_ARGUMENT) { ++outOfRange_; return TaskState::Waiting; }
        return fail(bot,"Could not fire the equipped Neutron Gun.");
    }
    ++state_.shots; bot.setGhostHuntSnapshot(state_); return TaskState::Waiting;
}

TaskState AutoGhostTask::collect(Bot& bot, uint64_t now) {
    const bool received=filled_!=0 && bot.inventory().countOf(filled_)>rewardBefore_;
    if (now>=deadline_) return finishAttempt(bot,now,received);
    // Only newly spawned hunting rewards beside this attempt's jar are eligible.
    for (const auto& drop:bot.world().world().droppedItems()) {
        if (drop.itemId==0 || drop.uid<=dropBefore_ || (drop.itemId!=filled_ && (seed_==0 || drop.itemId!=seed_)) ||
            !std::isfinite(drop.x)||!std::isfinite(drop.y) ||
            std::abs(drop.x/32.0f-state_.jarX)>2 || std::abs(drop.y/32.0f-state_.jarY)>2) continue;
        const auto result=bot.collectObject(drop.x,drop.y,drop.uid);
        nextAction_=now+250;
        if (!result.isOk() && !pacedOut(result)) return fail(bot,"Could not collect the ghost reward; check inventory capacity and pickup reach.");
        return TaskState::Waiting;
    }
    if (received) return finishAttempt(bot,now,true);
    return TaskState::Waiting;
}

TaskState AutoGhostTask::beginRestock(Bot& bot, uint64_t now) {
    if(settings_.pickupWorld.empty()) return fail(bot,"Missing ghost hunting equipment or empty jars; supply them or configure a pickup world.");
    bot.stopWalk(); worldReady_=false; pendingEquipment_.reset();
    supplyDeadline_=now+60000; travelTarget_.clear(); travelSent_=false;
    state_.target.reset(); state_.jarX=state_.jarY=-1;
    phase(bot,GhostHuntPhase::Restocking,"Retrieving only missing gun, pack or empty jars from the pickup world.");
    return TaskState::Waiting;
}

TaskState AutoGhostTask::travel(Bot& bot, std::string_view target, uint64_t now) {
    if(travelTarget_!=target) {
        travelTarget_=target; travelSent_=false; travelArrived_=false; travelGeneration_=bot.worldGeneration(); travelDeadline_=now+20000;
    }
    if(travelArrived_) {
        if(bot.state()!=BotState::InWorld || bot.worldGeneration()!=travelGeneration_ || bot.world().name()!=worldName(target))
            return fail(bot,"Left the supply world unexpectedly; stopping the transfer.");
        return bot.localPlayer() && bot.inventoryReceived()?TaskState::Running:TaskState::Waiting;
    }
    if(now>=travelDeadline_) return fail(bot,"Timed out travelling between hunt, pickup or storage worlds.");
    if(bot.state()==BotState::InWorld && bot.hasWorld() && bot.world().name()==worldName(target) &&
       (!travelSent_ || bot.worldGeneration()!=travelGeneration_)) {
        if(!bot.localPlayer() || !bot.inventoryReceived()) return TaskState::Waiting;
        // An explicit door is applied once even when its world is already loaded.
        if(travelSent_ || target.find('|')==std::string_view::npos) {
            travelGeneration_=bot.worldGeneration(); travelSent_=false; travelArrived_=true;
            // A completed trip stays recognized until the requested target changes.
            travelDeadline_=now+20000;
            return TaskState::Running;
        }
    }
    if(travelSent_) {
        if(bot.state()==BotState::InWorld && bot.worldGeneration()!=travelGeneration_ &&
           bot.world().name()!=worldName(target)) return fail(bot,"Joined an unexpected world while moving supplies.");
        return TaskState::Waiting;
    }
    if(bot.state()==BotState::EnteringWorld || bot.state()==BotState::ChangingSubserver) return TaskState::Waiting;
    const auto sent=bot.warpForAutomation(target);
    if(pacedOut(sent)) return TaskState::Waiting;
    if(!sent.isOk()) return fail(bot,"Could not join the configured pickup, storage or hunt world.");
    travelSent_=true;
    return TaskState::Waiting;
}

TaskState AutoGhostTask::supplies(Bot& bot, uint64_t now) {
    if(now>=supplyDeadline_) return fail(bot,"Supply operation timed out; check access, required drops and inventory capacity.");
    const auto target=state_.phase==GhostHuntPhase::Restocking?std::string_view(settings_.pickupWorld):
        state_.phase==GhostHuntPhase::Storing?std::string_view(settings_.storageWorld):std::string_view(huntWorld_);
    const auto arrived=travel(bot,target,now);
    if(arrived!=TaskState::Running) return arrived;
    if(state_.phase==GhostHuntPhase::Returning) {
        travelTarget_.clear(); worldReady_=false; warpSent_=false; deadline_=now+15000;
        phase(bot,GhostHuntPhase::Preparing,"Back in the hunt world; checking equipment before resuming.");
        return TaskState::Waiting;
    }
    if(state_.phase==GhostHuntPhase::Restocking) {
        std::array<uint16_t,3> missing{}; size_t count=0;
        for(const auto id:{equipment_[0],equipment_[1],jar_}) if(!bot.inventory().has(id)) missing[count++]=id;
        if(count) {
            const auto result=pickupMaterials(bot,std::span<const uint16_t>(missing.data(),count));
            if(result.hasError()) return fail(bot,"Could not retrieve the missing ghost hunting supplies.");
            nextAction_=now+(result.value()==MaterialPickup::Requested?750:250);
            return TaskState::Waiting;
        }
    } else {
        const std::array<uint16_t,2> rewards{filled_,seed_};
        if(depositCount_) {
            const auto count=bot.inventory().countOf(rewards[depositIndex_]);
            if(count>depositBefore_-depositCount_) {
                if(now>=deadline_) return fail(bot,"Storage drop was not confirmed; keeping the remaining items.");
                return TaskState::Waiting;
            }
            earned_[depositIndex_]-=std::min(earned_[depositIndex_],depositCount_);
            depositCount_=0;
        }
        for(size_t i=0;i<rewards.size();++i) {
            if(!rewards[i] || !earned_[i]) continue;
            const auto held=bot.inventory().countOf(rewards[i]);
            if(!held) return fail(bot,"A tracked ghost reward disappeared before storage; stopping to preserve accounting.");
            const auto amount=std::min(held,earned_[i]);
            const auto sent=bot.dropProtected(rewards[i],amount);
            if(pacedOut(sent) || (!sent.isOk() && sent.error().code()==ErrorCode::ALREADY_RUNNING)) return TaskState::Waiting;
            if(!sent.isOk()) return fail(bot,"Could not deposit the ghost rewards.");
            depositIndex_=i; depositBefore_=held; depositCount_=amount; deadline_=now+10000;
            return TaskState::Waiting;
        }
        if(settings_.targetCount>0 && state_.captured>=static_cast<uint32_t>(settings_.targetCount))
            return resumeHunt(bot,now);
    }
    travelTarget_.clear(); travelSent_=false; supplyDeadline_=now+30000;
    phase(bot,GhostHuntPhase::Returning,"Returning to the hunt world with the required supplies.");
    return TaskState::Waiting;
}

TaskState AutoGhostTask::update(Bot& bot, uint64_t now) {
    const std::lock_guard lock(stateMutex_);
    if (stopped_) return TaskState::Cancelled;
    if (!isOnline(bot.state())) return fail(bot,"Connection lost; reconnect and start a fresh ghost hunt.");
    if (now<nextAction_) return TaskState::Waiting;
    if (deadline_==0) deadline_=now+15000;
    if(state_.phase==GhostHuntPhase::Restocking || state_.phase==GhostHuntPhase::Storing || state_.phase==GhostHuntPhase::Returning)
        return supplies(bot,now);
    if (!bot.inventoryReceived()) {
        if (now>=deadline_) return fail(bot,"Timed out waiting for inventory or the local player.");
        return TaskState::Waiting;
    }
    if (state_.phase==GhostHuntPhase::Preparing) {
        if(!bot.inventory().has(equipment_[0]) || !bot.inventory().has(equipment_[1]) || !bot.inventory().has(jar_))
            return beginRestock(bot,now);
        if (bot.state()!=BotState::InWorld || !bot.hasWorld() || bot.world().name()!=huntWorld_) {
            if (settings_.world.empty()) return fail(bot,"Enter a world or configure the hunt world first.");
            if (now>=deadline_) return fail(bot,"Timed out joining the ghost hunt world.");
            if (!warpSent_) { const auto result=bot.warpForAutomation(settings_.world); if (pacedOut(result)) return TaskState::Waiting;
                if (!result.isOk()) return fail(bot,"Could not join the ghost hunt world."); warpSent_=true; }
            return TaskState::Waiting;
        }
        if (!bot.localPlayer()) {
            if (now>=deadline_) return fail(bot,"Timed out waiting for the local player in the hunt world.");
            return TaskState::Waiting;
        }
        for (const auto id:equipment_) {
            if (!bot.inventory().has(id)) return beginRestock(bot,now);
            if (wearing(bot,id)) { if(pendingEquipment_==id) pendingEquipment_.reset(); continue; }
            if (pendingEquipment_) {
                if (now>=equipmentDeadline_) {
                    const auto detail="The server did not confirm equipment: "+bot.items()->nameOf(*pendingEquipment_)+".";
                    return fail(bot,detail.c_str());
                }
                return TaskState::Waiting;
            }
            const auto* definition=bot.items()->find(id);
            if (!definition || definition->clothingType>=game::kEquipmentSlots) return fail(bot,"Unsupported equipment slot in the item database.");
            const auto result=bot.wear(id,definition->clothingType); if (pacedOut(result)) return TaskState::Waiting;
            if (!result.isOk()) return fail(bot,"Could not equip the ghost hunting set.");
            pendingEquipment_=id; equipmentDeadline_=now+5000;
            const auto detail="Waiting for the server to confirm "+definition->name+".";
            phase(bot,GhostHuntPhase::Preparing,detail.c_str());
            return TaskState::Waiting;
        }
        if (!bot.inventory().has(jar_)) return beginRestock(bot,now);
        generation_=bot.worldGeneration(); worldReady_=true;
        searchDeadline_=now+static_cast<uint64_t>(settings_.idleTimeoutSeconds)*1000;
        phase(bot,GhostHuntPhase::Searching,"Watching live standard ghost NPC positions.");
    }
    if (worldReady_ && (!bot.hasWorld() || bot.worldGeneration()!=generation_)) return fail(bot,"World changed; start a fresh hunt in the new world.");
    if (!bot.localPlayer()) return fail(bot,"Local player disappeared during the hunt.");
    const auto npcs=bot.world().world().npcs();
    // A network receipt can be newer than the caller's frame timestamp. Sample after copying.
    const auto positionTime=std::max(now,static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count()));
    if (state_.phase==GhostHuntPhase::Searching) {
        if (!bot.inventory().has(jar_)) return beginRestock(bot,now);
        if (now>=searchDeadline_) return fail(bot,"No reachable standard ghost found before the search timeout.");
        const auto* player=bot.localPlayer(); const game::Npc* nearest=nullptr; double best=std::numeric_limits<double>::max();
        for (const auto& npc:npcs) if (now>=retryAfter_[npc.id]) {
            const auto site=captureSite(bot.world().world(),npc,positionTime); if(!site) continue;
            if (std::ranges::any_of(npcs,[&](const auto& other){return other.type==game::npcType::kGhostJar &&
                std::isfinite(other.x)&&std::isfinite(other.y)&&std::abs(other.x/32.0f-site->x)<1 && std::abs(other.y/32.0f-site->y)<1;})) continue;
            const auto position=npc.positionAt(positionTime);
            if(!position) continue;
            const double dx=position->first-player->x*32.0f,dy=position->second-player->y*32.0f;
            const double distance=dx*dx+dy*dy;
            if(distance<best){best=distance;nearest=&npc;}
        }
        if (!nearest) {
            const bool seen=std::ranges::any_of(npcs,[](const auto& npc){return npc.type==game::npcType::kGhost;});
            phase(bot,GhostHuntPhase::Searching,seen?"Ghost detected; waiting for a fresh, reachable jar position.":"Waiting for standard ghost NPC data from this world.");
            nextAction_=now+250; return TaskState::Waiting;
        }
        state_.target=nearest->id; deadline_=now+30000; pursuitExtensions_=0;
        shotsBefore_=state_.shots; outOfRange_=invalidAim_=0; shotAt_=0; walkAt_=0;
        phase(bot,GhostHuntPhase::Approaching,"Following and shooting a ghost toward a supported jar position.");
    }
    const auto target=std::ranges::find_if(npcs,[&](const auto& npc){return state_.target && npc.id==*state_.target && npc.type==game::npcType::kGhost;});
    if (state_.phase==GhostHuntPhase::Approaching) {
        const auto site=target==npcs.end()?std::nullopt:captureSite(bot.world().world(),*target,positionTime);
        if (!site) {
            if(state_.target) retryAfter_[*state_.target]=now+3000;
            state_.target.reset(); bot.stopWalk(); phase(bot,GhostHuntPhase::Searching,"Ghost moved into inaccessible terrain; waiting for a reachable target.");
            return TaskState::Waiting;
        }
        if (now>=deadline_) {
            // A reachable site exists, so this is "the lure did not get the
            // ghost close in time", not inaccessible terrain. The first timer
            // used to abandon a target that was still being pulled (live log:
            // 30 s of landed shots followed by the misleading message); give a
            // working lure two bounded extensions, then reselect.
            if (state_.shots>shotsBefore_ && pursuitExtensions_<2) {
                ++pursuitExtensions_; deadline_=now+15000;
                phase(bot,GhostHuntPhase::Approaching,"Still luring the ghost toward a supported jar position.");
                return TaskState::Waiting;
            }
            if(state_.target) retryAfter_[*state_.target]=now+3000;
            state_.target.reset(); bot.stopWalk();
            phase(bot,GhostHuntPhase::Searching,"Could not lure the ghost into a supported jar position in time; waiting for another target.");
            return TaskState::Waiting;
        }
        state_.jarX=site->x; state_.jarY=site->y;
        const auto* player=bot.localPlayer();
        // Keep a usable stance once the ghost is close enough to lure toward it.
        const auto position=target->positionAt(positionTime);
        if(position && supportedSite(bot.world().world(),player->x,player->y+1) &&
           std::abs(position->first-player->x*32.0f)<=32.0f &&
           std::hypot(position->first-player->x*32.0f,position->second-player->y*32.0f)<=128.0f) {
            state_.jarX=player->x; state_.jarY=player->y+1;
        }
        const bool atStance=player->x==state_.jarX && player->y==state_.jarY-1;
        if(!atStance || !ghostClose(*target,*player,positionTime) || state_.shots==shotsBefore_) {
            const auto shot=shoot(bot,*target,now,positionTime);
            if(shot==TaskState::Failed) return shot;
            if(!atStance && now>=walkAt_) {
                const auto result=bot.walkTo(state_.jarX,state_.jarY-1); walkAt_=now+250;
                if(!result.isOk() && !pacedOut(result)) {
                    retryAfter_[*state_.target]=now+3000; state_.target.reset();
                    phase(bot,GhostHuntPhase::Searching,"No path to a supported jar position; selecting another ghost.");
                }
            } else if(atStance) bot.stopWalk();
            nextAction_=now+50; bot.setGhostHuntSnapshot(state_);
            return TaskState::Waiting;
        }
        bot.stopWalk();
        if(!supportedSite(bot.world().world(),state_.jarX,state_.jarY)) return TaskState::Waiting;
        rewardBefore_=bot.inventory().countOf(filled_); seedBefore_=seed_?bot.inventory().countOf(seed_):0; dropBefore_=0;
        for (const auto& drop:bot.world().world().droppedItems()) dropBefore_=std::max(dropBefore_,drop.uid);
        const auto result=bot.place(state_.jarX,state_.jarY,jar_,false); if(pacedOut(result)) return TaskState::Waiting;
        if (!result.isOk()) return fail(bot,"Could not place a Ghost Jar under the target.");
        const auto aim=target->positionAt(positionTime);
        bot.log(core::LogLevel::Info,"AutoGhost placement: player=%d,%d jar=%d,%d support_item=%u ghost=%.1f,%.1f anchor=%.1f,%.1f destination=%.1f,%.1f speed=%.1f",
            player->x,player->y,state_.jarX,state_.jarY,
            static_cast<unsigned>(bot.world().world().tileAt(state_.jarX,state_.jarY+1).foreground),
            aim?aim->first:target->x,aim?aim->second:target->y,
            target->x,target->y,target->destX,target->destY,target->variant);
        placedAt_=now; deadline_=now+3000;
        phase(bot,GhostHuntPhase::Placing,"Jar sent once; waiting for the server to confirm placement.");
        return TaskState::Waiting;
    }
    if (state_.phase==GhostHuntPhase::Placing) {
        const bool npcJar=std::ranges::any_of(npcs,[&](const auto& npc){return npc.type==game::npcType::kGhostJar &&
            npc.observedAtMs>=placedAt_ && std::isfinite(npc.x)&&std::isfinite(npc.y) &&
            std::abs(npc.x/32.0f-state_.jarX)<1 && std::abs(npc.y/32.0f-state_.jarY)<1;});
        const bool tileJar=bot.world().world().tileAt(state_.jarX,state_.jarY).foreground==jar_;
        if (!npcJar && !tileJar) {
            if(now>=deadline_) return finishAttempt(bot,now,false);
            if(target!=npcs.end()) return shoot(bot,*target,now,positionTime);
            return TaskState::Waiting;
        }
        ++state_.jarsUsed; activeAt_=now+2000; expiresAt_=activeAt_+5000;
        phase(bot,GhostHuntPhase::Arming,"Jar confirmed; holding the ghost during its two-second activation.");
    }
    if (state_.phase==GhostHuntPhase::Arming || state_.phase==GhostHuntPhase::Capturing) {
        if (now>=expiresAt_ || target==npcs.end() || (filled_!=0 && bot.inventory().countOf(filled_)>rewardBefore_)) {
            deadline_=now+5000; phase(bot,GhostHuntPhase::Collecting,"Checking nearby drops and inventory for the capture reward.");
            return TaskState::Waiting;
        }
        if(now>=activeAt_) phase(bot,GhostHuntPhase::Capturing,"Jar active; firing at the ghost from above the jar.");
        return shoot(bot,*target,now,positionTime);
    }
    if (state_.phase==GhostHuntPhase::Collecting) return collect(bot,now);
    return TaskState::Waiting;
}

void AutoGhostTask::stop(Bot& bot) {
    stopped_=true;
    const std::lock_guard lock(stateMutex_);
    bot.stopWalk(); bot.setActivity(ActivityState::Idle);
    if (state_.phase!=GhostHuntPhase::Completed && state_.phase!=GhostHuntPhase::Failed)
        phase(bot,GhostHuntPhase::Stopped,"Ghost hunt stopped.");
}
}
