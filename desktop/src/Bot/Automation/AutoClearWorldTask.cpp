#include "Bot/Automation/AutoClearWorldTask.hpp"

#include <algorithm>
#include <array>
#include <unordered_map>

#include "Bot/Bot.hpp"
#include "Bot/BotActions.hpp"
#include "Bot/Automation/WorldSetupTask.hpp"

namespace zephyr::bot {

struct ClearWorldCrew {
    std::mutex mutex;
    std::unordered_set<int32_t> claimed;
    std::unordered_map<int32_t, uint64_t> recent;
};

namespace {

constexpr uint64_t kNoProgressMs = 10000;
constexpr uint64_t kHitIntervalMs = 150;
constexpr uint16_t kLava = 4;
constexpr std::array kOffsets{PathNode{1, 0}, PathNode{-1, 0}, PathNode{0, 1}, PathNode{0, -1}};

std::shared_ptr<ClearWorldCrew> crewFor(const std::string& world) {
    static std::mutex mutex;
    static std::unordered_map<std::string, std::weak_ptr<ClearWorldCrew>> crews;
    std::lock_guard lock(mutex);
    std::erase_if(crews, [](const auto& entry) { return entry.second.expired(); });
    auto& entry = crews[world];
    auto crew = entry.lock();
    if (!crew) entry = crew = std::make_shared<ClearWorldCrew>();
    return crew;
}

bool clearable(const Bot& bot, const game::World& world, int32_t x, int32_t y, uint32_t uid) {
    const auto& tile = world.tileAt(x, y);
    if (tile.isLock() || tile.isDoor() || tile.foreground == 8 || tile.foreground == kSetupSmallLock ||
        tile.foreground == kSetupSignalJammer || world.isBedrock(x, y)) return false;
    const uint16_t id = tile.foreground ? tile.foreground : tile.background;
    if (id == 0) return false;
    const auto* item = bot.items()->find(id);
    if (!item || item->blockHealth == 0) return false;
    // Lava uses action type 0x10 in items.dat.
    const bool supported = tile.foreground ?
        (item->actionType == game::itemType::kForegroundBlock || tile.foreground == kLava) :
        item->actionType == game::itemType::kBackgroundBlock;
    if (!supported) return false;
    if (tile.hasParent()) return world.hasLockAccess(x, y, uid);
    const auto lock = world.worldLockIndex();
    return lock < 0 || world.hasLockAccess(lock % world.width(), lock / world.width(), uid);
}

} // namespace

AutoClearWorldTask::~AutoClearWorldTask() {
    releaseTarget();
}

core::Status AutoClearWorldTask::start(Bot& bot) {
    if (!bot.hasWorld() || bot.localPlayer() == nullptr) {
        return Error(ErrorCode::BOT_NO_WORLD, "Join a world before enabling Auto Clear World");
    }
    if (bot.items() == nullptr) return Error(ErrorCode::INVALID_ARGUMENT, "Item data is unavailable");
    std::lock_guard lock(mutex_);
    releaseTarget();
    stalled_.clear();
    cleared_ = 0;
    retryAt_ = 0;
    generation_ = bot.worldGeneration();
    const auto& world = bot.world().world();
    crew_ = crewFor(bot.world().name() + ":" + std::to_string(world.width()) + "x" +
                    std::to_string(world.height()));
    bot.stopWalk();
    bot.logGame("Auto Clear World: clearing reachable blocks from the top down.");
    return Status::ok();
}

void AutoClearWorldTask::releaseTarget(uint64_t clearedAt) {
    if (!target_ || !crew_) return;
    std::lock_guard lock(crew_->mutex);
    crew_->claimed.erase(target_->index);
    if (clearedAt != 0) crew_->recent[target_->index] = clearedAt + 750;
    target_.reset();
}

void AutoClearWorldTask::stop(Bot&) {
    std::lock_guard lock(mutex_);
    releaseTarget();
    crew_.reset();
}

TaskState AutoClearWorldTask::chooseTarget(Bot& bot, uint64_t now) {
    const auto* player = bot.localPlayer();
    const auto& world = bot.world().world();
    const int32_t width = world.width();
    if (!world.inBounds(player->x, player->y)) return TaskState::Waiting;
    auto unavailable = stalled_;
    bool crewBusy;
    {
        std::lock_guard lock(crew_->mutex);
        std::erase_if(crew_->recent, [now](const auto& entry) { return entry.second <= now; });
        unavailable.insert(crew_->claimed.begin(), crew_->claimed.end());
        for (const auto& entry : crew_->recent) unavailable.insert(entry.first);
        crewBusy = !crew_->claimed.empty() || !crew_->recent.empty();
    }
    std::optional<Target> best;
    std::vector<PathNode> reachable{{player->x, player->y}};
    std::vector<bool> visited(static_cast<size_t>(width) * world.height());
    visited[player->y * width + player->x] = true;
    const auto consider = [&](PathNode tile, PathNode stand) {
        if (!world.inBounds(tile.x, tile.y) || (best && tile.y >= best->tile.y)) return;
        const int32_t index = tile.y * width + tile.x;
        if (unavailable.contains(index) || !clearable(bot, world, tile.x, tile.y, player->userId)) return;
        const auto& found = world.tileAt(tile.x, tile.y);
        best = Target{index, tile, stand, found.foreground, found.background};
    };
    for (size_t i = 0; i < reachable.size(); ++i) {
        const auto stand = reachable[i];
        consider(stand, stand);
        for (const auto& offset : kOffsets) {
            const PathNode next{stand.x + offset.x, stand.y + offset.y};
            if (!world.inBounds(next.x, next.y)) continue;
            consider(next, stand);
            const int32_t index = next.y * width + next.x;
            if (!visited[index] && world.canTraverse(stand.x, stand.y, next.x, next.y)) {
                visited[index] = true;
                reachable.push_back(next);
            }
        }
        if (best && best->tile.y == 0) break;
    }
    if (!best) {
        if (crewBusy) {
            retryAt_ = now + 250;
            return TaskState::Waiting;
        }
        if (!stalled_.empty()) {
            bot.logGame("Auto Clear World: cleared " + std::to_string(cleared_) + " layers; " +
                        std::to_string(stalled_.size()) + " targets did not respond.");
            return TaskState::Failed;
        }
        bot.stopWalk();
        const auto respawned = bot.respawn();
        if (pacedOut(respawned)) return TaskState::Waiting;
        if (!respawned.isOk()) {
            bot.logGame("Auto Clear World: final respawn failed: " + respawned.error().toString());
            return TaskState::Failed;
        }
        bot.logGame("Auto Clear World: cleared " + std::to_string(cleared_) + " layers.");
        return TaskState::Completed;
    }
    std::lock_guard lock(crew_->mutex);
    if (crew_->recent.contains(best->index) || !crew_->claimed.insert(best->index).second) {
        return TaskState::Waiting;
    }
    target_ = best;
    pathSize_ = 0;
    health_ = -1;
    deadline_ = now + kNoProgressMs;
    nextPunchAt_ = 0;
    return TaskState::Waiting;
}

TaskState AutoClearWorldTask::update(Bot& bot, uint64_t now) {
    std::lock_guard lock(mutex_);
    if (!crew_ || !bot.hasWorld() || bot.worldGeneration() != generation_) return TaskState::Failed;
    const auto* player = bot.localPlayer();
    if (!player || now < retryAt_) return TaskState::Waiting;
    if (!target_) return chooseTarget(bot, now);
    const auto& world = bot.world().world();
    const auto [x, y] = target_->tile;
    const auto skip = [&] {
        stalled_.insert(target_->index);
        releaseTarget();
        return TaskState::Waiting;
    };
    const auto& tile = world.tileAt(x, y);
    if (tile.foreground != target_->foreground ||
        (target_->foreground == 0 && tile.background != target_->background)) {
        const bool removed = target_->foreground != 0 ? tile.foreground == 0 :
                             tile.foreground == 0 && tile.background == 0;
        if (removed) ++cleared_;
        releaseTarget(removed ? now : 0);
        return TaskState::Waiting;
    }
    if (!clearable(bot, world, x, y, player->userId)) return skip();
    if (std::abs(player->x - x) + std::abs(player->y - y) > 1) {
        const auto [sx, sy] = target_->stand;
        const auto route = Pathfinder::findDirectional(world, player->x, player->y, sx, sy,
                                                        bot.config().pathfindingMaxNodes);
        if (!route.hasValue() || route.value().nodes.size() < 2 ||
            route.value().nodes.back().x != sx || route.value().nodes.back().y != sy) {
            return skip();
        }
        if (pathSize_ == 0 || route.value().nodes.size() < pathSize_) {
            pathSize_ = route.value().nodes.size();
            deadline_ = now + kNoProgressMs;
        }
        if (now >= deadline_) return skip();
        const auto& step = route.value().nodes[1];
        const auto moved = bot.moveTo(step.x, step.y);
        if (!moved.isOk() && !pacedOut(moved)) return TaskState::Failed;
        return TaskState::Waiting;
    }
    const auto health = world.tileHealth(x, y);
    if (health_ < 0 || health < health_) deadline_ = now + kNoProgressMs;
    if (now >= deadline_) return skip();
    if (now < nextPunchAt_) return TaskState::Waiting;
    const auto punched = bot.punch(x, y, false);
    if (pacedOut(punched)) return TaskState::Waiting;
    if (!punched.isOk()) return TaskState::Failed;
    health_ = health;
    nextPunchAt_ = now + kHitIntervalMs;
    return TaskState::Waiting;
}

} // namespace zephyr::bot
