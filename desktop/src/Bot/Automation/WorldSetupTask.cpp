#include "Bot/Automation/WorldSetupTask.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <random>

#include "Bot/Bot.hpp"
#include "Bot/BotActions.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"

namespace zephyr::bot {
namespace {

constexpr uint64_t kSetupTimeout = 45000;
constexpr uint64_t kTeamAccessTimeout = 120000;
constexpr uint64_t kActionConfirmMs = 1500;
constexpr uint64_t kCandidateJoinMs = 14000;
constexpr uint64_t kClaimConfirmMs = 8000;
constexpr uint16_t kWhiteDoor = 6;

std::string worldName(std::string_view target) {
    std::string name(target.substr(0, target.find('|')));
    std::ranges::transform(name, name.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return name;
}

bool validStorage(std::string_view target) {
    const auto split = target.find('|');
    return !target.empty() && target.size() <= 32 && split != 0 &&
        (split == std::string_view::npos || (split + 1 < target.size() &&
            target.find('|', split + 1) == std::string_view::npos)) &&
        std::ranges::all_of(target, [](unsigned char c) { return c > 32 && c < 127 && c != ':'; });
}

std::shared_ptr<int> trySetupLease() {
    static std::mutex mutex;
    static std::weak_ptr<int> active;
    std::lock_guard lock(mutex);
    if (!active.expired()) return {};
    auto lease = std::make_shared<int>(0);
    active = lease;
    return lease;
}

TaskState fail(Bot& bot, const std::string& message) {
    bot.logGame("World setup: " + message);
    return TaskState::Failed;
}

PathResult routeNear(const Bot& bot, int32_t x, int32_t y) {
    const auto& world = bot.world().world();
    const auto* player = bot.localPlayer();
    PathResult best;
    const std::array positions{PathNode{x, y - 1}, PathNode{x, y + 1},
                               PathNode{x - 1, y}, PathNode{x + 1, y}};
    for (const auto& position : positions) {
        if (!world.isWalkable(position.x, position.y)) continue;
        auto path = Pathfinder::findDirectional(world, player->x, player->y, position.x,
                                                 position.y, bot.config().pathfindingMaxNodes);
        if (!path.hasValue() || path.value().nodes.size() < 2) continue;
        const auto& end = path.value().nodes.back();
        if (end.x != position.x || end.y != position.y) continue;
        if (best.empty() || path.value().nodes.size() < best.nodes.size()) best = std::move(path.value());
    }
    return best;
}

TaskState moveNear(Bot& bot, const PathResult& route) {
    const auto& step = route.nodes[1];
    const auto status = bot.moveTo(step.x, step.y);
    return status.isOk() || pacedOut(status) ? TaskState::Waiting : fail(bot, status.error().toString());
}

bool ownsLock(const game::Tile& tile, uint16_t item, int32_t userId) {
    return userId > 0 && tile.isLock() && tile.foreground == item &&
           tile.objectData == static_cast<uint32_t>(userId);
}

/// The local bot may edit an occupied setup tile when the lock covering it
/// (its own or the one it points at through `parent`) grants it access.
/// A tile with no lock above it answers for nobody: the caller then fails
/// with the clear "clear the setup tiles" message.
bool botMayEdit(const game::World& world, int32_t x, int32_t y, uint32_t accessUid) {
    if (accessUid == 0) return false;
    return world.hasLockAccess(x, y, accessUid);
}

/// A non-team player standing on or next to a setup tile is never broken:
/// wait for them to move instead.
bool strangerNear(const game::PlayerManager& players, int32_t x, int32_t y,
                  uint32_t localUid, const std::vector<uint32_t>& teamBotIds) {
    for (const auto* player : players.snapshot()) {
        if (player == nullptr || player->isLocal) continue;
        if (player->userId > 0 &&
            (player->userId == static_cast<int32_t>(localUid) ||
             std::find(teamBotIds.begin(), teamBotIds.end(),
                       static_cast<uint32_t>(player->userId)) != teamBotIds.end())) {
            continue;
        }
        if (std::max(std::abs(player->x - x), std::abs(player->y - y)) <= 1) return true;
    }
    return false;
}

game::Tile tileSnapshot(const game::World& world, int32_t x, int32_t y) {
    const auto guard = world.readGuard();
    return world.tileAt(x, y);
}

} // namespace

const char* setupLockName(SetupLock lock) {
    switch (lock) {
    case SetupLock::Small: return "Small Lock";
    case SetupLock::Big: return "Big Lock";
    case SetupLock::Huge: return "Huge Lock";
    case SetupLock::World: return "World Lock";
    case SetupLock::FirstWorld: return "My First World Lock";
    }
    return "";
}

core::Status WorldSetupTask::start(Bot& bot) {
    std::lock_guard lock(mutex_);
    if (leader_) {
        if (!isOnline(bot.state())) return Error(ErrorCode::BOT_INVALID_STATE, "Connect the team bot first");
        phase_ = destination_.empty() ? Phase::WaitForLeader : Phase::JoinTeam;
        deadline_ = 0;
        stopped_ = false;
        if (!destination_.empty()) bot.setWorldSearchActive(true);
        return Status::ok();
    }
    if ((!plan_.randomWorld || !destination_.empty()) &&
        (!bot.hasWorld() || bot.localPlayer() == nullptr)) {
        return Error(ErrorCode::BOT_NO_WORLD, "Join the destination world before enabling world setup");
    }
    // A bot that already carries the supplies does not need a storage world.
    // Refusing the start anyway is what made a jammer sitting in the bag look
    // like the setup "refusing to place it".
    const bool carriesSupplies =
        (!plan_.placeSmallLock() || bot.inventory().has(kSetupSmallLock)) &&
        (!plan_.jammer || bot.inventory().countOf(kSetupSignalJammer) == 1);
    if (plan_.needsStorage() && !carriesSupplies &&
        (!validStorage(plan_.storage) || (!plan_.randomWorld &&
         worldName(plan_.storage) == worldName(bot.world().name())))) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Enter a different Storage World as WORLD or WORLD|DOORID");
    }
    if (plan_.canStockLock() && !bot.inventory().has(plan_.lockItem()) && destination_.empty() &&
        candidate_.empty() && !validStorage(plan_.storage)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Enter the Supplies World for the selected lock");
    }
    if (plan_.randomWorld && (!isOnline(bot.state()) || plan_.nameLength < 5 || plan_.nameLength > 20 ||
                              plan_.maxAttempts < 1 || plan_.maxAttempts > 50)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Connect first and set 5–20 letters and 1–50 attempts");
    }
    if (plan_.randomWorld && plan_.lock == SetupLock::FirstWorld && !plan_.reclaimWorld.empty() &&
        !validStorage(plan_.reclaimWorld)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Enter a valid source world as WORLD or WORLD|DOORID");
    }
    if (!plan_.randomWorld) destination_ = worldName(bot.world().name());
    phase_ = !destination_.empty() ? Phase::Acquire :
             !candidate_.empty() ? Phase::Search : Phase::Prepare;
    supplies_.clear();
    supplyIndex_ = 0;
    generation_ = 0;
    deadline_ = 0;
    retryAt_ = 0;
    searchDeadline_ = 0;
    candidateReadyAt_ = 0;
    dropSent_ = false;
    placeSent_ = false;
    stopped_ = false;
    clearPunches_ = 0;
    strangerLogged_ = false;
    jammerPunchStage_ = 0;
    jammerPunchRetries_ = 0;
    bot.setWorldSearchActive(plan_.randomWorld && destination_.empty());
    return Status::ok();
}

std::string WorldSetupTask::reconnectWorld() const {
    std::lock_guard lock(mutex_);
    if (!destination_.empty()) return destination_;
    if (!candidate_.empty()) return candidate_;
    if (phase_ == Phase::ToReclaim || phase_ == Phase::Reclaim) return worldName(plan_.reclaimWorld);
    if (phase_ == Phase::ToStorage || phase_ == Phase::Stock) return worldName(plan_.storage);
    return {};
}

TaskState WorldSetupTask::prepare(Bot& bot, uint64_t now) {
    if (!bot.inventoryReceived()) return TaskState::Waiting;
    const bool missingLock = !bot.inventory().has(plan_.lockItem());
    if (missingLock && plan_.lock == SetupLock::FirstWorld) {
        if (plan_.reclaimWorld.empty()) return fail(bot, "enter the source world for My First World Lock");
        phase_ = Phase::ToReclaim;
        deadline_ = 0;
        return TaskState::Waiting;
    }
    const bool stockJammer = plan_.jammer && bot.inventory().countOf(kSetupSignalJammer) != 1;
    if (!missingLock && !stockJammer) {
        phase_ = Phase::Search;
        return search(bot, now);
    }
    lease_ = trySetupLease();
    if (!lease_) return TaskState::Waiting;
    if (missingLock) supplies_.push_back({plan_.lockItem(), 0, 0});
    if (stockJammer) supplies_.push_back({kSetupSignalJammer, 0, 0});
    bot.setWorldSetupSupplyFilter(true);
    phase_ = Phase::ToStorage;
    deadline_ = 0;
    bot.logGame("World setup: fetching supplies from " + worldName(plan_.storage) + ".");
    return TaskState::Waiting;
}

TaskState WorldSetupTask::reclaim(Bot& bot, uint64_t now) {
    if (worldName(bot.world().name()) != worldName(plan_.reclaimWorld)) {
        return fail(bot, "left the lock source world");
    }
    const auto* player = bot.localPlayer();
    if (now >= deadline_) return fail(bot, "could not recover My First World Lock");
    if (!player || !bot.inventoryReceived() || now < retryAt_) return TaskState::Waiting;
    if (bot.inventory().has(kSetupUntradeableWorldLock)) {
        reclaimTarget_.reset();
        retryAt_ = 0;
        phase_ = Phase::Prepare;
        return TaskState::Waiting;
    }
    const auto& world = bot.world().world();
    if (!reclaimTarget_) {
        for (const auto index : world.findItemPositions(kSetupUntradeableWorldLock)) {
            const int x = index % world.width(), y = index / world.width();
            if (!ownsLock(tileSnapshot(world, x, y), kSetupUntradeableWorldLock, player->userId)) continue;
            reclaimTarget_ = Supply{kSetupUntradeableWorldLock, x, y};
            bot.logGame("World setup: recovering My First World Lock from " + worldName(plan_.reclaimWorld) + ".");
            break;
        }
        if (!reclaimTarget_) return fail(bot, "no My First World Lock owned by this bot in the source world");
    }
    const auto [id, x, y] = *reclaimTarget_;
    const auto tile = tileSnapshot(world, x, y);
    if (tile.foreground == 0) {
        for (const auto& drop : world.droppedItems()) {
            if (drop.itemId != id || std::abs(drop.tileX() - x) + std::abs(drop.tileY() - y) > 1) continue;
            if (std::abs(player->x - drop.tileX()) + std::abs(player->y - drop.tileY()) > 1) {
                const auto route = routeNear(bot, drop.tileX(), drop.tileY());
                return route.empty() ? TaskState::Waiting : moveNear(bot, route);
            }
            const auto status = bot.collectObject(drop.x, drop.y, drop.uid);
            if (pacedOut(status)) return TaskState::Waiting;
            if (!status.isOk()) return fail(bot, status.error().toString());
            retryAt_ = now + kActionConfirmMs;
            break;
        }
        return TaskState::Waiting;
    }
    if (!ownsLock(tile, id, player->userId)) return fail(bot, "the source lock changed owner or type");
    if (std::abs(player->x - x) + std::abs(player->y - y) != 1) {
        const auto route = routeNear(bot, x, y);
        return route.empty() ? fail(bot, "could not reach the source lock") : moveNear(bot, route);
    }
    const auto status = bot.punch(x, y, false);
    if (pacedOut(status)) return TaskState::Waiting;
    if (!status.isOk()) return fail(bot, status.error().toString());
    retryAt_ = now + 200;
    return TaskState::Waiting;
}

TaskState WorldSetupTask::runWork(Bot& bot) {
    const auto status = work_->start(bot);
    if (!status.isOk()) return fail(bot, status.error().toString());
    phase_ = Phase::Work;
    lease_.reset();
    bot.setWorldSetupSupplyFilter(false);
    bot.setWorldSearchActive(false);
    return TaskState::Waiting;
}

TaskState WorldSetupTask::waitForLeader(Bot& bot) {
    const auto leader = leader_->lock();
    if (!leader) return fail(bot, "the team leader stopped before the team could join");
    const std::lock_guard lock(leader->mutex_);
    if (leader->stopped_ || leader->phase_ != Phase::Work) return TaskState::Waiting;
    destination_ = leader->destination_;
    phase_ = Phase::JoinTeam;
    bot.setWorldSearchActive(true);
    bot.logGame("Team: joining " + destination_ + ". Grant this bot lock access if needed.");
    return TaskState::Waiting;
}

TaskState WorldSetupTask::waitForAccess(Bot& bot, uint64_t now) {
    const auto* player = bot.localPlayer();
    if (!player || !bot.hasWorld() || bot.state() != BotState::InWorld ||
        worldName(bot.world().name()) != destination_) {
        return fail(bot, "the team bot left the destination");
    }
    const auto& world = bot.world().world();
    int lockIndex;
    {
        const auto guard = world.readGuard();
        lockIndex = world.worldLockIndex();
    }
    if (bot.inventoryReceived() && (lockIndex < 0 || (player->userId > 0 &&
        world.hasLockAccess(lockIndex % world.width(), lockIndex / world.width(), player->userId)))) {
        return runWork(bot);
    }
    if (now >= deadline_) return fail(bot, "the team bot did not receive lock access");
    return TaskState::Waiting;
}

TaskState WorldSetupTask::search(Bot& bot, uint64_t now) {
    const auto skip = [&] {
        bot.stopRetryingAutomationWarp(candidate_);
        candidate_.clear();
        searchDeadline_ = 0;
        candidateReadyAt_ = 0;
        retryAt_ = now + kActionConfirmMs;
        return TaskState::Waiting;
    };
    if (now < retryAt_) return TaskState::Waiting;
    if (!candidate_.empty()) {
        const auto* player = bot.localPlayer();
        const bool arrived = bot.state() == BotState::InWorld && player &&
                             worldName(bot.world().name()) == candidate_;
        if (!arrived) {
            if (searchDeadline_ == 0) searchDeadline_ = now + kCandidateJoinMs;
            if (now < searchDeadline_ || bot.state() == BotState::ChangingSubserver) {
                return TaskState::Waiting;
            }
            return claimSent_ ? fail(bot, "World Lock placement could not be verified") : skip();
        }
        const auto& world = bot.world().world();
        if (claimSent_ && claim_) {
            if (ownsLock(tileSnapshot(world, claim_->x, claim_->y), claim_->id, player->userId)) {
                destination_ = std::move(candidate_);
                bot.setWorldSearchActive(false);
                bot.logGame("World search: secured " + destination_ + ".");
                if (!plan_.jammer) return runWork(bot);
                phase_ = Phase::Acquire;
                return TaskState::Waiting;
            }
        }
        if (!claimSent_) {
            bool locked;
            {
                const auto guard = world.readGuard();
                locked = world.worldLockIndex() >= 0;
            }
            if (locked) return skip();
        }
        if (claimSent_) {
            if (searchDeadline_ == 0) searchDeadline_ = now + kClaimConfirmMs;
            return now < searchDeadline_ ? TaskState::Waiting :
                fail(bot, std::string(setupLockName(plan_.lock)) + " placement was not confirmed in " + candidate_);
        }
        if (candidateReadyAt_ == 0) candidateReadyAt_ = now + 500;
        if (now < candidateReadyAt_ || !bot.inventoryReceived()) return TaskState::Waiting;
        if (world.width() != 100 || world.height() != 60 || bot.players().size() != 1) return skip();
        if (player->userId <= 0) return fail(bot, "the account owner ID was not received");
        const auto id = plan_.lockItem();
        if (!bot.inventory().has(id)) return fail(bot, std::string("missing ") + setupLockName(plan_.lock));
        const std::array spots{PathNode{player->x + 1, player->y}, PathNode{player->x - 1, player->y},
                               PathNode{player->x, player->y - 1}};
        constexpr std::array offsets{PathNode{1, 0}, PathNode{-1, 0},
                                     PathNode{0, -1}, PathNode{0, 1}};
        const auto buildable = [&](int x, int y) {
            if (!world.inBounds(x, y) || (x == player->x && y == player->y)) return false;
            const auto tile = tileSnapshot(world, x, y);
            return tile.foreground == 0 && !tile.hasParent();
        };
        for (const auto [x, y] : spots) {
            if (!buildable(x, y)) continue;
            std::optional<Supply> jammer;
            if (plan_.jammer) {
                for (const auto [dx, dy] : offsets) {
                    const auto jx = x + dx, jy = y + dy;
                    if (!buildable(jx, jy) ||
                        std::max(std::abs(player->x - jx), std::abs(player->y - jy)) > 1) continue;
                    jammer = Supply{kSetupSignalJammer, jx, jy};
                    break;
                }
                if (!jammer) continue;
            }
            const auto status = bot.place(x, y, id, false);
            if (pacedOut(status)) return TaskState::Waiting;
            if (!status.isOk()) return fail(bot, status.error().toString());
            claim_ = Supply{id, x, y};
            randomJammer_ = jammer;
            claimSent_ = true;
            searchDeadline_ = now + kClaimConfirmMs;
            return TaskState::Waiting;
        }
        return skip();
    }
    if (attemptedWorlds_.size() >= static_cast<size_t>(plan_.maxAttempts)) {
        return fail(bot, "no suitable world found after " + std::to_string(plan_.maxAttempts) + " attempts");
    }
    if (!bot.inventoryReceived() || bot.state() == BotState::ChangingSubserver) return TaskState::Waiting;
    if (!bot.inventory().has(plan_.lockItem())) {
        return fail(bot, std::string("missing ") + setupLockName(plan_.lock));
    }
    thread_local std::mt19937 generator(std::random_device{}());
    std::uniform_int_distribution<int> letter('A', 'Z');
    std::string next(static_cast<size_t>(plan_.nameLength), 'A');
    do {
        for (char& ch : next) ch = static_cast<char>(letter(generator));
    } while (attemptedWorlds_.contains(next) || next == worldName(bot.world().name()) ||
             next == worldName(plan_.storage) || next == worldName(plan_.reclaimWorld));
    const auto status = bot.warpForAutomation(next);
    if (pacedOut(status)) return TaskState::Waiting;
    if (!status.isOk()) return fail(bot, status.error().toString());
    attemptedWorlds_.insert(next);
    candidate_ = std::move(next);
    searchDeadline_ = now + kCandidateJoinMs;
    bot.logGame("World search: trying " + candidate_ + " (" + std::to_string(attemptedWorlds_.size()) +
                "/" + std::to_string(plan_.maxAttempts) + ").");
    return TaskState::Waiting;
}

TaskState WorldSetupTask::travel(Bot& bot, std::string_view target, Phase next, uint64_t now) {
    const bool arrived = bot.state() == BotState::InWorld && bot.hasWorld() && bot.localPlayer() &&
                         worldName(bot.world().name()) == worldName(target);
    if (arrived && (deadline_ == 0 || bot.worldGeneration() != generation_)) {
        phase_ = next;
        deadline_ = now + (next == Phase::WaitForAccess ? kTeamAccessTimeout : kSetupTimeout);
        return TaskState::Waiting;
    }
    if (deadline_ != 0) {
        return now >= deadline_ ? fail(bot, "entry timed out for " + std::string(target)) : TaskState::Waiting;
    }
    const auto generation = bot.worldGeneration();
    const auto status = bot.warpForAutomation(target);
    if (pacedOut(status)) return TaskState::Waiting;
    if (!status.isOk()) return fail(bot, status.error().toString());
    generation_ = generation;
    deadline_ = now + kSetupTimeout;
    return TaskState::Waiting;
}

TaskState WorldSetupTask::stock(Bot& bot, uint64_t now) {
    if (!bot.hasWorld() || worldName(bot.world().name()) != worldName(plan_.storage)) {
        return fail(bot, "left the storage world");
    }
    if (supplyIndex_ == supplies_.size()) {
        supplyIndex_ = 0;
        if (plan_.randomWorld && destination_.empty()) {
            supplies_.clear();
            lease_.reset();
            bot.setWorldSetupSupplyFilter(false);
            phase_ = Phase::Search;
        } else {
            phase_ = Phase::Return;
        }
        deadline_ = 0;
        return TaskState::Waiting;
    }
    const auto id = supplies_[supplyIndex_].id;
    const auto count = bot.inventory().countOf(id);
    const auto* item = bot.items() != nullptr ? bot.items()->find(id) : nullptr;
    const std::string label = item != nullptr ? item->name : std::to_string(id);
    if (count == 1) {
        ++supplyIndex_;
        dropSent_ = false;
        retryAt_ = 0;
        deadline_ = now + kSetupTimeout;
        return TaskState::Waiting;
    }
    if (now >= deadline_) return fail(bot, "could not keep exactly one " + label + " in storage");
    if (now < retryAt_ || !bot.inventoryReceived()) return TaskState::Waiting;
    if (count > 1) {
        if (dropSent_) return TaskState::Waiting;
        const auto status = bot.drop(id, count - 1);
        if (pacedOut(status) || (!status.isOk() && status.error().code() == ErrorCode::ALREADY_RUNNING)) {
            return TaskState::Waiting;
        }
        if (!status.isOk()) return fail(bot, status.error().toString());
        dropSent_ = true;
        return TaskState::Waiting;
    }
    const auto result=pickupMaterials(bot,std::span{&id,1});
    if(result.hasError()) return fail(bot,result.error().toString());
    retryAt_=now+(result.value()==MaterialPickup::Requested?kActionConfirmMs:250);
    return TaskState::Waiting;
}

TaskState WorldSetupTask::install(Bot& bot, uint64_t now) {
    if (worldName(bot.world().name()) != destination_) return fail(bot, "left the destination world");
    if (supplyIndex_ == supplies_.size()) return runWork(bot);
    const auto [id, x, y] = supplies_[supplyIndex_];
    const auto& world = bot.world().world();
    const auto existing = world.tileAt(x, y).foreground;
    // The jammer needs one punch after placement to be "idupin" (activated).
    // A tile that already carries the jammer is either this pass's placement
    // echoing back or one the plan placed before the task started; either way
    // the block exists, so the only step left is the activation punch. The
    // echo is also what clears `placeSent_`: leaving it set here is what made
    // the task wait for a confirmation that had already arrived.
    if (id == kSetupSignalJammer && existing == id) {
        const auto tile = tileSnapshot(world, x, y);
        if (tile.isOn()) {
            jammerPunchStage_ = 2;
            retryAt_ = 0;
            placeSent_ = false;
            ++supplyIndex_;
            deadline_ = now + kSetupTimeout;
            return TaskState::Waiting;
        }
        placeSent_ = false;
        if (jammerPunchStage_ >= 2) {
            // Given up on activation: the tile stays placed.
            ++supplyIndex_;
            deadline_ = now + kSetupTimeout;
            return TaskState::Waiting;
        }
        if (now < retryAt_) return TaskState::Waiting;
        const auto* player = bot.localPlayer();
        if (!player) return TaskState::Waiting;
        const int32_t dx = std::abs(player->x - x), dy = std::abs(player->y - y);
        if (std::max(dx, dy) != 1) {
            const auto route = routeNear(bot, x, y);
            return route.empty() ? TaskState::Waiting : moveNear(bot, route);
        }
        const auto punched = bot.punch(x, y, false);
        if (pacedOut(punched)) {
            if (++jammerPunchRetries_ <= 3) return TaskState::Waiting;
            jammerPunchStage_ = 2;
            return TaskState::Waiting;
        }
        if (!punched.isOk()) {
            jammerPunchStage_ = 2;
            return TaskState::Waiting;
        }
        if (++jammerPunchRetries_ > 2) {
            // The activation flag never echoed back. The block is already
            // placed, so this is not a failure: stop punching it and move on
            // rather than hammering it every few seconds.
            jammerPunchStage_ = 2;
            return TaskState::Waiting;
        }
        jammerPunchStage_ = 1;
        retryAt_ = now + kActionConfirmMs;
        return TaskState::Waiting;
    }
    if (existing == id) {
        ++supplyIndex_;
        placeSent_ = false;
        deadline_ = now + kSetupTimeout;
        return TaskState::Waiting;
    }
    if (existing != 0) return fail(bot, "setup tile became occupied");
    if (now >= deadline_) return fail(bot, "placement was not confirmed");
    if (placeSent_) return TaskState::Waiting;
    const auto* player = bot.localPlayer();
    if (!player || !bot.inventoryReceived()) return TaskState::Waiting;
    const int dx = std::abs(player->x - x), dy = std::abs(player->y - y);
    if (plan_.randomWorld ? std::max(dx, dy) != 1 : dx + dy != 1) {
        const auto route = routeNear(bot, x, y);
        return route.empty() ? fail(bot, "could not reach the setup tile") : moveNear(bot, route);
    }
    const auto status = bot.place(x, y, id, false);
    if (pacedOut(status)) return TaskState::Waiting;
    if (!status.isOk()) return fail(bot, status.error().toString());
    placeSent_ = true;
    return TaskState::Waiting;
}

TaskState WorldSetupTask::update(Bot& bot, uint64_t now) {
    std::lock_guard lock(mutex_);
    if (stopped_) return TaskState::Cancelled;
    switch (phase_) {
    case Phase::WaitForLeader: return waitForLeader(bot);
    case Phase::JoinTeam: return travel(bot, destination_, Phase::WaitForAccess, now);
    case Phase::WaitForAccess: return waitForAccess(bot, now);
    case Phase::Prepare: return prepare(bot, now);
    case Phase::ToReclaim: return travel(bot, plan_.reclaimWorld, Phase::Reclaim, now);
    case Phase::Reclaim: return reclaim(bot, now);
    case Phase::Search: return search(bot, now);
    case Phase::Acquire: {
        if (!bot.hasWorld() || worldName(bot.world().name()) != destination_) {
            return fail(bot, "left the destination world");
        }
        if (!plan_.randomWorld && !plan_.needsStorage()) return runWork(bot);
        const auto& world = bot.world().world();
        if (plan_.randomWorld) {
            const auto* player = bot.localPlayer();
            if (!player || !claim_) return fail(bot, "could not verify the destination lock");
            if (!ownsLock(tileSnapshot(world, claim_->x, claim_->y), claim_->id, player->userId)) {
                return fail(bot, "the destination lock changed owner or type");
            }
            if (!randomJammer_) return runWork(bot);
            const auto [id, x, y] = *randomJammer_;
            if (world.tileAt(x, y).foreground == id) return runWork(bot);
            if (!bot.inventory().has(id)) return fail(bot, "Signal Jammer missing from the backpack");
            supplies_.push_back(*randomJammer_);
            phase_ = Phase::Install;
            deadline_ = now + kSetupTimeout;
            return TaskState::Waiting;
        }
        lease_ = trySetupLease();
        if (!lease_) return TaskState::Waiting;
        int32_t doorX = -1, doorY = -1;
        for (int32_t y = 0; y < world.height() && doorX < 0; ++y) {
            for (int32_t x = 0; x < world.width(); ++x) {
                if (world.tileAt(x, y).foreground != kWhiteDoor) continue;
                doorX = x;
                doorY = y;
                break;
            }
        }
        if (doorX < 0) return fail(bot, "White Door not found");
        // The owner's layout, in the order it is installed: the Small Lock sits
        // directly above the White Door, the Signal Jammer beside the lock, and
        // the jammer is punched afterwards to switch it on. A lock or jammer
        // already standing on a neighbouring tile is ADOPTED rather than
        // duplicated — placing them by hand before enabling the task is the
        // normal way to run it, and the old fixed diagonal looked past them.
        int32_t lockX = doorX, lockY = doorY - 1;
        if (!(world.inBounds(lockX, lockY) &&
              world.tileAt(lockX, lockY).foreground == kSetupSmallLock)) {
            const std::array candidates{PathNode{doorX - 1, doorY - 1},
                                        PathNode{doorX + 1, doorY - 1},
                                        PathNode{doorX - 1, doorY},
                                        PathNode{doorX + 1, doorY}};
            for (const auto& candidate : candidates) {
                if (!world.inBounds(candidate.x, candidate.y) ||
                    world.tileAt(candidate.x, candidate.y).foreground != kSetupSmallLock) {
                    continue;
                }
                lockX = candidate.x;
                lockY = candidate.y;
                break;
            }
        }
        const auto sideUsable = [&](int32_t x, int32_t y) {
            if (!world.inBounds(x, y)) return false;
            const auto foreground = world.tileAt(x, y).foreground;
            return foreground == 0 || foreground == kSetupSignalJammer;
        };
        const int32_t jammerX = sideUsable(lockX - 1, lockY) ? lockX - 1
                                : sideUsable(lockX + 1, lockY) ? lockX + 1
                                                               : lockX - 1;
        const std::array wanted{Supply{kSetupSmallLock, lockX, lockY},
                                Supply{kSetupSignalJammer, jammerX, lockY}};
        const auto* player = bot.localPlayer();
        const uint32_t accessUid = player != nullptr && player->userId > 0
            ? static_cast<uint32_t>(player->userId) : 0;
        for (const auto& supply : wanted) {
            if (!(supply.id == kSetupSmallLock ? plan_.placeSmallLock() : plan_.jammer)) continue;
            if (!world.inBounds(supply.x, supply.y)) return fail(bot, "setup tile is outside the world");
            const auto existing = world.tileAt(supply.x, supply.y).foreground;
            if (existing == supply.id) {
                if (supply.id == kSetupSignalJammer && !world.tileAt(supply.x, supply.y).isOn()) {
                    // Placed but not activated: punch it once ("idupin jammer").
                    supplies_.push_back(supply);
                    phase_ = Phase::Install;
                    deadline_ = now + kSetupTimeout;
                    return TaskState::Waiting;
                }
                continue;
            }
            if (existing != 0) {
                // Team-aware obstacle handling: punch the block only when the
                // local bot's lock access says it may edit the tile. A stranger
                // standing on or next to the tile is never broken.
                if (strangerNear(bot.players(), supply.x, supply.y, accessUid, plan_.teamBotIds)) {
                    if (!strangerLogged_) {
                        bot.logGame("World setup: a non-team player is on the setup tiles; "
                                    "waiting for them to move.");
                        strangerLogged_ = true;
                    }
                    if (now >= deadline_) return fail(bot, "clear the setup tiles by the White Door first");
                    return TaskState::Waiting;
                }
                const bool mayEdit = botMayEdit(world, supply.x, supply.y, accessUid);
                if (!mayEdit || clearPunches_ >= 8) {
                    return fail(bot, "clear the setup tiles by the White Door first");
                }
                ++clearPunches_;
                const auto punched = bot.punch(supply.x, supply.y, false);
                if (pacedOut(punched)) return TaskState::Waiting;
                if (!punched.isOk()) return fail(bot, punched.error().toString());
                retryAt_ = now + kActionConfirmMs;
                return TaskState::Waiting;
            }
            supplies_.push_back(supply);
        }
        if (supplies_.empty()) return runWork(bot);
        if (std::ranges::all_of(supplies_, [&](const auto& supply) {
                return bot.inventory().countOf(supply.id) == 1;
            })) {
            phase_ = Phase::Install;
            deadline_ = now + kSetupTimeout;
        } else {
            bot.setWorldSetupSupplyFilter(true);
            phase_ = Phase::ToStorage;
            bot.logGame("World setup: fetching supplies from " + worldName(plan_.storage) + ".");
        }
        return TaskState::Waiting;
    }
    case Phase::ToStorage: return travel(bot, plan_.storage, Phase::Stock, now);
    case Phase::Stock: return stock(bot, now);
    case Phase::Return: return travel(bot, destination_, Phase::Install, now);
    case Phase::Install: return install(bot, now);
    case Phase::Work: return work_->update(bot, now);
    }
    return TaskState::Failed;
}

void WorldSetupTask::stop(Bot& bot) {
    std::lock_guard lock(mutex_);
    if (phase_ == Phase::Work) work_->stop(bot);
    if (phase_ == Phase::Search && !candidate_.empty()) bot.stopRetryingAutomationWarp(candidate_);
    if (phase_ == Phase::ToReclaim) bot.stopRetryingAutomationWarp(plan_.reclaimWorld);
    if (phase_ == Phase::ToStorage) bot.stopRetryingAutomationWarp(plan_.storage);
    if (phase_ == Phase::JoinTeam) bot.stopRetryingAutomationWarp(destination_);
    stopped_ = true;
    lease_.reset();
    clearPunches_ = 0;
    strangerLogged_ = false;
    jammerPunchStage_ = 0;
    jammerPunchRetries_ = 0;
    bot.setWorldSetupSupplyFilter(false);
    bot.setWorldSearchActive(false);
}

} // namespace zephyr::bot
