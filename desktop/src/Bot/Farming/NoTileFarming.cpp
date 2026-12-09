#include "Bot/Farming/NoTileFarming.hpp"

#include <algorithm>
#include <cmath>
#include <string>

#include "Bot/Bot.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"
#include "Core/Logger.hpp"
#include "Game/Inventory/Inventory.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "Game/World/World.hpp"

namespace zephyr::bot {

namespace {

/// Manhattan distance, matching how the game's reach works: you hit the four
/// tiles around you, not a disc.
int32_t tileDistance(int32_t ax, int32_t ay, int32_t bx, int32_t by) {
    return std::abs(ax - bx) + std::abs(ay - by);
}

} // namespace

// ---------------------------------------------------------------------------
// Profile
// ---------------------------------------------------------------------------

core::JsonValue NoTileProfile::toJson() const {
    core::JsonValue value = core::JsonValue::object();
    value.set("name", name);
    value.set("world", world);
    value.set("targetItem", static_cast<int64_t>(targetItem));
    value.set("punchItem", static_cast<int64_t>(punchItem));
    value.set("searchRadius", static_cast<int64_t>(searchRadius));
    value.set("reach", static_cast<int64_t>(reach));
    value.set("actionDelayMs", static_cast<int64_t>(actionDelayMs));
    value.set("cycleDelayMs", static_cast<int64_t>(cycleDelayMs));
    value.set("maxCycles", static_cast<int64_t>(maxCycles));
    value.set("stopWhenFull", stopWhenFull);
    value.set("dropTarget", static_cast<int64_t>(dropTarget));
    value.set("returnToOrigin", returnToOrigin);
    return value;
}

Result<NoTileProfile> NoTileProfile::fromJson(const core::JsonValue& value) {
    NoTileProfile profile;
    profile.name = value.getString("name", profile.name);
    profile.world = value.getString("world", profile.world);
    profile.targetItem = static_cast<uint16_t>(value.getInt("targetItem", profile.targetItem));
    profile.punchItem = static_cast<uint16_t>(value.getInt("punchItem", profile.punchItem));
    profile.searchRadius = static_cast<int32_t>(value.getInt("searchRadius", profile.searchRadius));
    profile.reach = static_cast<int32_t>(value.getInt("reach", profile.reach));
    profile.actionDelayMs = static_cast<uint32_t>(value.getInt("actionDelayMs", profile.actionDelayMs));
    profile.cycleDelayMs = static_cast<uint32_t>(value.getInt("cycleDelayMs", profile.cycleDelayMs));
    profile.maxCycles = static_cast<uint32_t>(value.getInt("maxCycles", profile.maxCycles));
    profile.stopWhenFull = value.getBool("stopWhenFull", profile.stopWhenFull);
    profile.dropTarget = static_cast<uint16_t>(value.getInt("dropTarget", profile.dropTarget));
    profile.returnToOrigin = value.getBool("returnToOrigin", profile.returnToOrigin);
    return profile;
}

// ---------------------------------------------------------------------------
// Task
// ---------------------------------------------------------------------------

core::Status NoTileFarmingTask::start(Bot& bot) {
    if (!bot.hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "the bot is not in a world");
    }
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "the bot has no local player");
    }
    // The origin is where a pass begins and ends. Anchoring it here is what
    // keeps a long queue from walking the bot out of its own search radius.
    origin_ = Target{player->x, player->y};
    queue_.clear();
    growth_.clear();
    returning_ = false;
    warnedFull_ = false;
    passIndex_ = 0;
    nextActionAtMs_ = 0;
    nextScanAtMs_ = 0;
    return Status::ok();
}

void NoTileFarmingTask::stop(Bot& bot) {
    static_cast<void>(bot);
    queue_.clear();
    growth_.clear();
    returning_ = false;
}

void NoTileFarmingTask::scan(Bot& bot, uint64_t nowMs) {
    queue_.clear();
    const game::World& world = bot.world().world();
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return;
    }

    const int32_t radius = std::max(1, profile_.searchRadius);
    // findHarvestable() already excludes anything the real collision type says
    // is not breakable: doors, locks and permission items never enter the
    // queue. That check is the point of reading collisionType from items.dat.
    for (int32_t y = player->y - radius; y <= player->y + radius; ++y) {
        for (int32_t x = player->x - radius; x <= player->x + radius; ++x) {
            if (tileDistance(player->x, player->y, x, y) > radius * 2) {
                continue; // keep the search a square, not a diamond
            }
            if (!world.inBounds(x, y)) {
                continue;
            }
            const game::Tile* tile = world.tile(x, y);
            if (tile == nullptr) {
                continue;
            }
            if (profile_.targetItem != 0) {
                if (tile->foreground != profile_.targetItem &&
                    tile->background != profile_.targetItem) {
                    continue;
                }
            } else if (tile->foreground == 0 && tile->background == 0) {
                continue; // nothing to break here
            }
            if (!growth_.cropReady(*tile, bot.items(), x, y, nowMs)) {
                continue; // a crop that is still growing: leave it alone
            }
            queue_.push_back(Target{x, y});
        }
    }

    // Nearest first, so the bot harvests what it can reach before spending a
    // long walk on something at the far edge of the radius.
    const int32_t fromX = player->x;
    const int32_t fromY = player->y;
    std::stable_sort(queue_.begin(), queue_.end(),
                     [fromX, fromY](const Target& a, const Target& b) {
                         return tileDistance(fromX, fromY, a.x, a.y) <
                                tileDistance(fromX, fromY, b.x, b.y);
                     });
}

TaskState NoTileFarmingTask::returnToOriginTile(Bot& bot, uint64_t nowMs) {
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return TaskState::Failed;
    }
    if (player->x == origin_.x && player->y == origin_.y) {
        returning_ = false;
        nextScanAtMs_ = nowMs;
        return TaskState::Running;
    }
    if (nowMs < nextActionAtMs_) {
        return TaskState::Waiting;
    }
    const core::Status status = bot.moveTo(origin_.x, origin_.y);
    if (!status.isOk()) {
        ++stats_.failed;
        // An unreachable origin is not fatal: harvest from wherever the bot is.
        returning_ = false;
        nextScanAtMs_ = nowMs;
        return TaskState::Running;
    }
    nextActionAtMs_ = nowMs + profile_.actionDelayMs;
    return TaskState::Waiting;
}

TaskState NoTileFarmingTask::update(Bot& bot, uint64_t nowMs) {
    if (!bot.hasWorld()) {
        return TaskState::Failed;
    }
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return TaskState::Failed;
    }

    if (profile_.stopWhenFull && bot.inventory().isFull()) {
        // Said once, not every tick: a full bag is a normal end state, and a
        // message on every automation tick would flood the console.
        if (!warnedFull_) {
            warnedFull_ = true;
            LUM_INFO("bot.farming", "no-tile farming paused: the bag is full");
        }
        return TaskState::Waiting;
    }
    warnedFull_ = false;

    if (profile_.maxCycles != 0 && stats_.cycles >= profile_.maxCycles) {
        return TaskState::Completed;
    }

    if (returning_) {
        return returnToOriginTile(bot, nowMs);
    }

    if (queue_.empty()) {
        if (nowMs < nextScanAtMs_) {
            return TaskState::Waiting;
        }
        scan(bot, nowMs);
        if (queue_.empty()) {
            // Nothing in range this pass. Count the cycle and look again after
            // the cycle delay rather than spinning on an empty scan.
            ++stats_.cycles;
            nextScanAtMs_ = nowMs + profile_.cycleDelayMs;
            if (profile_.maxCycles != 0 && stats_.cycles >= profile_.maxCycles) {
                return TaskState::Completed;
            }
            return TaskState::Waiting;
        }
        passIndex_ = 0;
    }

    if (nowMs < nextActionAtMs_) {
        return TaskState::Waiting;
    }

    const Target target = queue_.front();
    const int32_t distance = tileDistance(player->x, player->y, target.x, target.y);
    if (distance > profile_.reach) {
        // Too far to hit. punch() would walk first, but only to the tile's edge;
        // walking deliberately keeps the pathfinder in charge of long moves and
        // lets a blocked route fail here where it can be counted.
        const core::Status status = bot.walkTo(target.x, target.y);
        if (pacedOut(status)) {
            return TaskState::Waiting; // the pacer refused; keep the target
        }
        if (!status.isOk()) {
            ++stats_.failed;
            queue_.pop_front(); // unreachable: do not retry it forever
            nextActionAtMs_ = nowMs + profile_.actionDelayMs;
            return TaskState::Waiting;
        }
        nextActionAtMs_ = nowMs + profile_.actionDelayMs;
        return TaskState::Waiting;
    }

    const core::Status status = bot.punch(target.x, target.y);
    if (pacedOut(status)) {
        return TaskState::Waiting; // nothing sent; retry this target next tick
    }
    if (!status.isOk()) {
        ++stats_.failed;
        // Keep the target: a punch can fail because the bot is mid-swing, and
        // the next pass should try it again. Walking past it is handled by the
        // distance check on the following tick.
        nextActionAtMs_ = nowMs + profile_.actionDelayMs;
        return TaskState::Waiting;
    }

    ++stats_.harvested;
    queue_.pop_front();

    // Dropping into a chest or hopper keeps the bag free, which is what makes
    // an unattended no-tile run possible.
    if (profile_.dropTarget != 0) {
        const uint32_t held = bot.inventory().countOf(profile_.dropTarget);
        if (held > 0) {
            const core::Status dropped = bot.drop(profile_.dropTarget);
            if (dropped.isOk()) {
                stats_.itemsCollected += held;
            }
        }
    }

    nextActionAtMs_ = nowMs + profile_.actionDelayMs;

    if (queue_.empty()) {
        ++stats_.cycles;
        if (profile_.returnToOrigin) {
            returning_ = true;
        } else {
            nextScanAtMs_ = nowMs + profile_.cycleDelayMs;
        }
    }
    return TaskState::Running;
}

core::JsonValue NoTileFarmingTask::toJson() const {
    core::JsonValue value = profile_.toJson();
    value.set("kind", "no-tile-farming");
    value.set("cycles", static_cast<int64_t>(stats_.cycles));
    value.set("harvested", static_cast<int64_t>(stats_.harvested));
    value.set("failed", static_cast<int64_t>(stats_.failed));
    value.set("itemsCollected", static_cast<int64_t>(stats_.itemsCollected));
    return value;
}

} // namespace zephyr::bot
