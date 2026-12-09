#include "Bot/Automation/DirtFarmTask.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <unordered_map>

#include "Bot/Bot.hpp"
#include "Bot/BotActions.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"
#include "Core/Logger.hpp"

namespace zephyr::bot {

struct DirtFarmSharing {
    struct Transfer {
        size_t donor;
        size_t recipient;
        PathNode meeting;
        uint32_t amount;
        uint64_t deadline;
        bool requested = false;
    };

    explicit DirtFarmSharing(size_t workers) : offers(workers) {}

    std::mutex mutex;
    std::vector<uint32_t> offers;
    std::optional<Transfer> transfer;
};

DirtFarmTeam::DirtFarmTeam(size_t workers, std::function<void(Bot&)> completion)
    : workers_(workers), remainingBuild_(workers), remainingCleanup_(workers),
      completion_(std::move(completion)), sharing_(std::make_shared<DirtFarmSharing>(workers)) {}

struct DirtFarmCrew {
    std::mutex mutex;
    std::array<const DirtFarmTask*, 2> workers{};
    std::array<bool, 2> finished{};
    bool split = false;
    std::shared_ptr<DirtFarmSharing> sharing = std::make_shared<DirtFarmSharing>(workers.size());
};

namespace {
constexpr uint16_t kDirt = 2;
constexpr uint16_t kDirtSeed = 3;
constexpr uint16_t kLava = 4;
constexpr uint16_t kLavaSeed = 5;
constexpr uint16_t kMainDoor = 6;
constexpr uint16_t kBedrock = 8;
constexpr uint16_t kRock = 10;
constexpr uint16_t kCaveBackground = 14;
constexpr uint16_t kCaveBackgroundSeed = 15;
constexpr uint32_t kMaxStack = 200;
constexpr uint64_t kConfirmMs = 1500;
constexpr uint64_t kFirstHarvestDelayMs = 30000;
constexpr unsigned kDirtSeedsPerRestock = 20;
constexpr uint64_t kTrashRetryMs = 10000;
constexpr uint64_t kTrashDeadlineMs = 25000;
constexpr uint64_t kShareMeetMs = 30000;
constexpr uint64_t kSharePickupMs = 12000;
constexpr std::array kCleanupItems{kDirt, kDirtSeed, kCaveBackground, kCaveBackgroundSeed};
constexpr uint64_t kPunchIntervalMs = 150;
constexpr uint64_t kPunchNoProgressMs = 12000;
constexpr unsigned kMaxAttempts = 8;
constexpr unsigned kPlacementAttemptsPerPosition = 2;

bool farmBedrock(const game::World& world, int32_t x, int32_t y) {
    return world.tileAt(x, y).foreground == kBedrock || world.isBedrock(x, y);
}

bool editable(const game::World& world, int32_t x, int32_t y, uint32_t uid) {
    bool requiresAccess = false;
    int32_t lockIndex = -1;
    int32_t width = 0;
    {
        const auto guard = world.readGuard();
        const auto* tile = world.tile(x, y);
        if (tile == nullptr || tile->isLock() || tile->isDoor() || farmBedrock(world, x, y)) {
            return false;
        }
        requiresAccess = tile->hasParent();
        lockIndex = world.worldLockIndex();
        width = world.width();
    }
    if (requiresAccess) return world.hasLockAccess(x, y, uid);
    return lockIndex < 0 || world.hasLockAccess(lockIndex % width, lockIndex / width, uid);
}

bool lowerRowCell(const game::World& world, int32_t x, int32_t y, uint32_t uid) {
    const auto item = world.tileAt(x, y).foreground;
    return (item == 0 || item == kDirt || item == kRock || item == kDirtSeed || item == kLava) &&
           editable(world, x, y, uid);
}

std::shared_ptr<DirtFarmCrew> crewFor(const std::string& world) {
    static std::mutex mutex;
    static std::unordered_map<std::string, std::weak_ptr<DirtFarmCrew>> crews;
    std::lock_guard lock(mutex);
    std::erase_if(crews, [](const auto& entry) { return entry.second.expired(); });
    auto& entry = crews[world];
    auto crew = entry.lock();
    if (!crew) entry = crew = std::make_shared<DirtFarmCrew>();
    return crew;
}

} // namespace

DirtFarmTask::~DirtFarmTask() {
    releaseLane();
    if (team_ && !buildFinished_) {
        const std::lock_guard lock(team_->mutex_);
        team_->buildFailed_ = true;
    }
}

int DirtFarmTask::claimLane() {
    std::lock_guard lock(crew_->mutex);
    for (const int lane : {1, 0}) {
        if (crew_->workers[lane] == this) return lane;
    }
    for (const int lane : {1, 0}) {
        if (crew_->workers[lane] || crew_->finished[lane]) continue;
        crew_->workers[lane] = this;
        return lane;
    }
    return -1;
}

core::Status DirtFarmTask::start(Bot& bot) {
    if (!bot.hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "Dirt Farm needs a loaded world");
    }
    const auto* player = bot.localPlayer();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "Dirt Farm needs a local player");
    }
    if (phase_ == Phase::Cleanup && bot.world().name() == world_) {
        if (team_) sharing_ = team_->sharing_;
        else if (crew_) sharing_ = crew_->sharing;
        cleanupIndex_ = 0;
        cleanupDeadline_ = 0;
        cleanupFailed_ = false;
        nextActionAt_ = 0;
        return Status::ok();
    }
    const auto& world = bot.world().world();
    int32_t y = player->y;
    const int32_t width = world.width();
    if (layered_) {
        doorX_ = -1;
        for (int32_t row = 0; row < world.height() && doorX_ < 0; ++row) {
            for (int32_t x = 1; x < width - 1; ++x) {
                if (world.tileAt(x, row).foreground != kMainDoor) continue;
                doorX_ = x;
                y = row;
                break;
            }
        }
        if (doorX_ < 0) {
            return Error(ErrorCode::INVALID_ARGUMENT, "Dirt Farm could not find the White Door");
        }
    }
    if (width < 3 || y < 1 || y + 2 >= world.height()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Dirt Farm needs room above and below the bot");
    }

    const uint32_t uid = player->userId > 0 ? static_cast<uint32_t>(player->userId) : 0;
    for (int32_t x = 0; !layered_ && x < width; ++x) {
        uint16_t roof = 0;
        uint16_t trench = 0;
        {
            const auto guard = world.readGuard();
            if (!world.isWalkable(x, y) || world.isWalkable(x, y + 1)) {
                return Error(ErrorCode::INVALID_ARGUMENT, "Stand on a flat floor across the world")
                    .with("column", std::to_string(x));
            }
            roof = world.tileAt(x, y - 1).foreground;
            trench = world.tileAt(x, y + 2).foreground;
        }
        const bool edge = x == 0 || x == width - 1;
        if ((roof != 0 && roof != kDirt) ||
            (trench != 0 && trench != kDirt && trench != kRock)) {
            return Error(ErrorCode::INVALID_ARGUMENT, "Dirt Farm found an obstacle in its work rows")
                .with("column", std::to_string(x));
        }
        if (((edge ? roof != 0 : roof != kDirt) && !editable(world, x, y - 1, uid)) ||
            (trench != 0 && !editable(world, x, y + 2, uid))) {
            return Error(ErrorCode::INVALID_ARGUMENT, "Dirt Farm cannot edit a tile in its work rows")
                .with("column", std::to_string(x));
        }
    }

    world_ = bot.world().name();
    width_ = width;
    worldHeight_ = world.height();
    walkY_ = y;
    column_ = !layered_ && player->x < width - 1 - player->x ? 0 : width - 1;
    direction_ = column_ == 0 ? 1 : -1;
    if (layered_) {
        if (team_) {
            lane_ = (team_->workers_ >= 2 && worker_ >= (team_->workers_ + 1) / 2) ? 0 : 1;
            sharing_ = team_->sharing_;
            sharingSlot_ = worker_;
        } else {
            crew_ = crewFor(world_);
            lane_ = claimLane();
            sharing_ = crew_->sharing;
            if (lane_ >= 0) sharingSlot_ = static_cast<size_t>(lane_);
        }
        if (lane_ >= 0) {
            const auto plan = planLayers(bot);
            if (!plan.isOk()) {
                stop(bot);
                return plan;
            }
        }
    }
    bot.stopWalk();
    buildFinished_ = false;
    phase_ = layered_ ? Phase::Lower : Phase::Build;
    workingOnRoof_ = false;
    attempts_ = 0;
    nextActionAt_ = 0;
    punchProgressDeadline_ = 0;
    if (team_) return Status::ok();
    bot.logGame("Dirt Farm: " + std::to_string(width) + " x " +
                std::to_string(world.height()) +
                (!layered_ ? ". Starting at the nearest edge." :
                 lane_ == 1 ? ". Starting at the right edge." :
                 lane_ == 0 ? ". Starting at the left edge." : ". Waiting for a free farm lane."));
    return Status::ok();
}

TaskState DirtFarmTask::update(Bot& bot, uint64_t now) {
    const auto fail = [&](const std::string& reason) {
        bot.logGame("Dirt Farm stopped: " + reason);
        return TaskState::Failed;
    };
    if (!bot.hasWorld() || bot.world().name() != world_) return fail("the bot left the world");
    if (phase_ == Phase::Done) return TaskState::Completed;
    if (phase_ == Phase::Cleanup) return cleanupInventory(bot, now);
    if (layered_ && lane_ < 0) {
        lane_ = claimLane();
        if (lane_ < 0) {
            std::lock_guard lock(crew_->mutex);
            return crew_->finished[0] && crew_->finished[1] ? TaskState::Completed : TaskState::Waiting;
        }
        sharingSlot_ = static_cast<size_t>(lane_);
        const auto plan = planLayers(bot);
        if (!plan.isOk()) return fail(plan.error().toString());
        bot.logGame(lane_ == 0 ? "Dirt Farm: taking over the left lane." :
                                "Dirt Farm: taking over the right lane.");
    }
    if (layered_) {
        const auto result = updateLayers(bot, now);
        if (result == TaskState::Failed && team_ && !buildFinished_) {
            const std::lock_guard lock(team_->mutex_);
            team_->buildFailed_ = true;
        }
        return result;
    }
    const auto* player = bot.localPlayer();
    if (player == nullptr || player->y != walkY_) return fail("the bot left the walking row");
    if (player->x != column_) {
        const auto& world = bot.world().world();
        const int32_t step = player->x + (player->x < column_ ? 1 : -1);
        {
            const auto guard = world.readGuard();
            const bool edge = step == 0 || step == width_ - 1;
            if (!world.isWalkable(step, walkY_) ||
                ((!layered_ || !edge) && world.isWalkable(step, walkY_ + 1))) {
                return fail("the walking row is blocked or has a hole");
            }
        }
        const auto moved = bot.moveTo(step, walkY_);
        return moved.isOk() || pacedOut(moved) ? TaskState::Waiting : fail(moved.error().toString());
    }
    const bool edge = column_ == 0 || column_ == width_ - 1;
    const int32_t targetY = workingOnRoof_ ? walkY_ - 1 : walkY_ + 2;
    const uint16_t desired = workingOnRoof_ && !edge ? kDirt : 0;
    const auto& world = bot.world().world();
    uint16_t foreground = 0;
    {
        const auto guard = world.readGuard();
        foreground = world.tileAt(column_, targetY).foreground;
    }
    const uint32_t uid = player->userId > 0 ? static_cast<uint32_t>(player->userId) : 0;
    if (foreground == desired) {
        attempts_ = 0;
        nextActionAt_ = 0;
        punchProgressDeadline_ = 0;
        if (!workingOnRoof_) {
            workingOnRoof_ = true;
        } else {
            if (column_ + direction_ < 0 || column_ + direction_ >= width_) {
                bot.logGame("Dirt Farm complete. Both ends of the roof are open.");
                return finishBuild(bot, now);
            }
            workingOnRoof_ = false;
            column_ += direction_;
        }
        return TaskState::Waiting;
    }
    if (now < nextActionAt_) return TaskState::Waiting;
    if ((foreground != 0 && foreground != kDirt && (workingOnRoof_ || foreground != kRock)) ||
        !editable(world, column_, targetY, uid)) {
        return fail("tile " + std::to_string(column_) + "," + std::to_string(targetY) +
                    " changed or is protected");
    }

    const int32_t health = world.tileHealth(column_, targetY);
    if (desired == 0) {
        if (punchProgressDeadline_ != 0) {
            if (foreground != previousTile_ || health < previousHealth_) {
                punchProgressDeadline_ = now + kPunchNoProgressMs;
            } else if (now >= punchProgressDeadline_) {
                return fail("no punch progress at " + std::to_string(column_) + "," +
                            std::to_string(targetY));
            }
        }
        const auto sent = bot.punch(column_, targetY, false);
        if (pacedOut(sent)) return TaskState::Waiting;
        if (!sent.isOk()) return fail(sent.error().toString());
        if (punchProgressDeadline_ == 0) punchProgressDeadline_ = now + kPunchNoProgressMs;
        previousTile_ = foreground;
        previousHealth_ = health;
        nextActionAt_ = now + kPunchIntervalMs;
        return TaskState::Waiting;
    }
    if (attempts_ != 0 && (foreground != previousTile_ || health < previousHealth_)) {
        attempts_ = 0;
    }
    if (attempts_ >= kMaxAttempts) {
        return fail("no server confirmation at " + std::to_string(column_) + "," +
                    std::to_string(targetY));
    }
    const bool needsDirt = desired == kDirt && !bot.inventory().has(kDirt);
    if (needsDirt) {
        for (const auto& drop : world.droppedItems()) {
            if (drop.itemId != kDirt || std::abs(drop.tileX() - player->x) > 2 ||
                std::abs(drop.tileY() - player->y) > 2) continue;
            const auto collected = bot.collectObject(drop.x, drop.y, drop.uid);
            if (pacedOut(collected)) return TaskState::Waiting;
            if (!collected.isOk()) return fail(collected.error().toString());
            ++attempts_;
            nextActionAt_ = now + kConfirmMs;
            return TaskState::Waiting;
        }
        return fail("Dirt ran out. Restock and start again to finish the remaining tiles");
    }

    const auto sent = bot.place(column_, targetY, kDirt, false);
    if (pacedOut(sent)) return TaskState::Waiting;
    if (!sent.isOk()) return fail(sent.error().toString());
    previousTile_ = foreground;
    previousHealth_ = health;
    ++attempts_;
    nextActionAt_ = now + kConfirmMs;
    return TaskState::Waiting;
}

core::Status DirtFarmTask::planLayers(Bot& bot) {
    const auto& world = bot.world().world();
    lower_.clear();
    crops_.clear();
    harvestTargets_.clear();
    upper_.clear();
    growth_.clear();
    resetWork();
    skippedWork_ = 0;
    workIndex_ = upperIndex_ = cropIndex_ = 0;
    upperRowEnd_ = 0;
    respawnDeadline_ = 0;
    movementDeadline_ = 0;
    bestPathSize_ = 0;
    const auto userId = bot.localPlayer()->userId;
    const uint32_t uid = userId > 0 ? static_cast<uint32_t>(userId) : 0;
    const auto worldX = [&](int32_t x) { return lane_ == 0 ? width_ - 1 - x : x; };
    const auto canClear = [&](int32_t x, int32_t y) {
        x = worldX(x);
        const uint16_t foreground = world.tileAt(x, y).foreground;
        return foreground == 0 ||
               ((foreground == kDirt || foreground == kRock || foreground == kLava) &&
                editable(world, x, y, uid));
    };
    const auto shaftBottom = [&](int32_t x) {
        int32_t y = walkY_;
        // Leave the world's last row intact even if its blocks aren't marked as Bedrock.
        while (y + 1 < world.height() - 1 && canClear(x, y + 1)) ++y;
        return y;
    };
    const auto finishSection = [](std::vector<TileWork>& work, size_t start) {
        for (size_t i = start; i < work.size(); ++i) work[i].nextSection = work.size();
    };
    const auto addShaft = [&](int32_t x, int32_t entryY, int32_t endY, int32_t step, size_t start) {
        lower_.push_back({x, entryY, Work::Enter});
        for (int32_t y = entryY; y != endY;) {
            y += step;
            lower_.push_back({x, y, Work::Clear});
            lower_.push_back({x, y, Work::Enter});
        }
        finishSection(lower_, start);
    };
    const int32_t rightEdge = width_ - 1;
    const int32_t rightBottom = shaftBottom(rightEdge);
    const int32_t leftBottom = shaftBottom(0);
    const bool leftEntryClearable = canClear(0, walkY_);
    int32_t entryY = walkY_;
    while (entryY < rightBottom && world.tileAt(worldX(rightEdge), entryY + 1).foreground == 0) {
        ++entryY;
    }
    const auto* player = bot.localPlayer();
    const auto canReach = [&](int32_t x, int32_t y) {
        x = worldX(x);
        if (!world.isWalkable(x, y)) return false;
        const auto path = Pathfinder::findDirectional(world, player->x, player->y, x, y,
                                                       bot.config().pathfindingMaxNodes);
        return path.hasValue() && !path.value().nodes.empty() &&
               path.value().nodes.back().x == x && path.value().nodes.back().y == y;
    };
    if (!canReach(rightEdge, entryY)) {
        entryY = walkY_;
        if (!canReach(rightEdge, entryY)) {
            if (world.isWalkable(worldX(rightEdge), entryY) || !canClear(rightEdge, entryY) ||
                !canReach(rightEdge - 1, entryY)) {
                return Error(ErrorCode::INVALID_ARGUMENT, "Dirt Farm cannot reach its entry shaft")
                    .with("tile", std::to_string(worldX(rightEdge)) + "," + std::to_string(entryY));
            }
            lower_.push_back({rightEdge - 1, entryY, Work::Enter});
            lower_.push_back({rightEdge, entryY, Work::Clear});
        }
    }
    addShaft(rightEdge, entryY, rightBottom, 1, 0);
    shaftEnd_ = lower_.size();
    size_t planned = 0;
    size_t secondShaftOwner = 0;
    bool leftShaftPlanned = false;
    std::vector<TileWork> floorRepairs;
    const auto repairsFloor = [&](int32_t x, int32_t y) {
        x = worldX(x);
        if (y + 1 >= world.height() - 1) return false;
        const auto floor = world.tileAt(x, y + 1).foreground;
        return (floor == 0 || floor == kLava) && editable(world, x, y + 1, uid);
    };
    const auto addRow = [&](int32_t y, int32_t first, int32_t end, int32_t step) {
        if (first == end) return;
        const bool assigned = !team_ || teamRowOwner(y) == worker_;
        const size_t start = lower_.size();
        for (int32_t x = first; x != end; x += step) {
            ++planned;
            if (!assigned) continue;
            const auto tile = world.tileAt(worldX(x), y);
            if (tile.foreground != kDirtSeed) lower_.push_back({x, y, Work::Clear});
            if (tile.background == kCaveBackground) lower_.push_back({x, y, Work::ClearBackground});
            if (repairsFloor(x, y)) lower_.push_back({x, y + 1, Work::PrepareFloor});
            lower_.push_back({x, y, Work::RecordPlantSite});
        }
        finishSection(lower_, start);
        if (step == -1 && end == 0 && y <= leftBottom && !leftShaftPlanned) {
            leftShaftPlanned = true;
            // Open the shaft from the adjacent row before floor repairs can pause the sweep.
            if (assigned) {
                const size_t shaftStart = lower_.size();
                lower_.push_back({0, y, Work::Clear});
                addShaft(0, y, leftEntryClearable ? walkY_ : walkY_ + 1, -1, shaftStart);
                if (y < leftBottom) addShaft(0, y, leftBottom, 1, lower_.size());
            }
        }
        if (!assigned) return;
        for (int32_t x = first; x != end; x += step) {
            if (repairsFloor(x, y)) {
                floorRepairs.push_back({x, y + 1, Work::RepairFloor});
            }
        }
    };
    std::vector<int32_t> remaining;
    const auto firstSupportedRow = [&](int32_t x, int32_t bottom) {
        while (bottom >= walkY_ + 2 && !lowerRowCell(world, worldX(x), bottom, uid)) --bottom;
        return bottom;
    };
    int32_t firstRow = firstSupportedRow(rightEdge - 1, rightBottom);
    if (firstRow < walkY_ + 2) firstRow = firstSupportedRow(1, leftBottom);
    if (team_) {
        std::lock_guard lock(team_->mutex_);
        if (!team_->firstRow_) team_->firstRow_ = firstRow;
        firstRow = *team_->firstRow_;
        if (firstRow >= walkY_ + 2) secondShaftOwner = teamRowOwner(firstRow);
    }
    for (int32_t y = firstRow; y >= walkY_ + 2; y -= 2) {
        int32_t end = rightEdge - 1;
        if (y <= rightBottom) {
            while (end > 0 && lowerRowCell(world, worldX(end), y, uid)) --end;
            addRow(y, rightEdge - 1, end, -1);
        }
        remaining.push_back(end);
    }
    if (!leftShaftPlanned && (!team_ || worker_ == secondShaftOwner) && leftBottom > walkY_ &&
        (leftEntryClearable || world.isWalkable(worldX(0), walkY_))) {
        const size_t start = lower_.size();
        if (!world.isWalkable(worldX(0), walkY_)) lower_.push_back({0, walkY_, Work::Clear});
        addShaft(0, walkY_, leftBottom, 1, start);
    }
    for (size_t row = 0; row < remaining.size(); ++row) {
        const int32_t y = firstRow - static_cast<int32_t>(row) * 2;
        if (y > leftBottom) continue;
        int32_t end = 1;
        while (end <= remaining[row] && lowerRowCell(world, worldX(end), y, uid)) ++end;
        addRow(y, 1, end, 1);
    }
    // A floor repair without Dirt in the bag waits until the rows are clear.
    lower_.insert(lower_.end(), floorRepairs.begin(), floorRepairs.end());
    for (auto& work : lower_) work.x = worldX(work.x);
    if (planned == 0) {
        bot.logGame("Dirt Farm: no supported lower planting rows; continuing with the shafts.");
    }
    const size_t possible = remaining.size() * static_cast<size_t>(width_ - 2);
    if (possible > planned) {
        bot.logGame("Dirt Farm: skipping " + std::to_string(possible - planned) +
                    " lower tiles that are blocked, protected, or beyond an obstruction.");
    }
    for (const int32_t x : {column_, width_ - 1 - column_}) {
        if (!world.isWalkable(x, walkY_)) continue;
        const size_t start = upper_.size();
        for (int32_t y = walkY_ - 1; y >= 0 && canClear(worldX(x), y); --y) {
            if ((!team_ || teamRowOwner(y) == worker_) && world.tileAt(x, y).foreground != 0) {
                upper_.push_back({x, y, Work::Clear});
            }
        }
        finishSection(upper_, start);
    }
    for (int32_t y = walkY_ - 1; y >= 1; y -= 2) {
        if (team_ && teamRowOwner(y) != worker_) continue;
        const int32_t standY = y + 1;
        for (int32_t x = 1; x < width_ - 1; ++x) {
            const uint16_t foreground = world.tileAt(x, y).foreground;
            if ((foreground != 0 && foreground != kLava) ||
                !world.isWalkable(x, standY) || !editable(world, x, y, uid)) continue;
            upper_.push_back({x, y, Work::Build});
        }
    }
    if (crew_ && lane_ == 0) {
        std::lock_guard lock(crew_->mutex);
        if (crew_->workers[0] == this) crew_->split = true;
    }
    if (team_) {
        std::string rows;
        for (size_t i = 0; i < remaining.size(); ++i) {
            const int32_t y = firstRow - static_cast<int32_t>(i) * 2;
            if (teamRowOwner(y) != worker_) continue;
            if (!rows.empty()) rows += ", ";
            rows += std::to_string(y);
        }
        bot.logGame("Dirt Farm: worker " + std::to_string(worker_ + 1) + "/" +
                    std::to_string(team_->workers_) + " · lower rows: " +
                    (rows.empty() ? "none" : rows));
    }
    return Status::ok();
}

void DirtFarmTask::advanceWork(bool trackCrop) {
    if (phase_ == Phase::Sow || phase_ == Phase::Harvest) ++cropIndex_;
    else if (phase_ == Phase::Upper) ++upperIndex_;
    else {
        const auto& work = lower_[workIndex_++];
        if (trackCrop && work.kind == Work::RecordPlantSite) {
            crops_.push_back({work.x, work.y, Work::Harvest});
        }
    }
    resetWork();
}

void DirtFarmTask::resetWork() {
    attempts_ = 0;
    placementAttempts_ = 0;
    nextActionAt_ = 0;
    punchProgressDeadline_ = 0;
    waitingForHarvestDrop_ = false;
    waitingForLavaDrops_ = false;
    lavaDropUid_ = 0;
    movementDeadline_ = 0;
    bestPathSize_ = 0;
    stalledActionPosition_.reset();
}

TaskState DirtFarmTask::collectFloating(Bot& bot, uint16_t item, uint64_t now, bool split) {
    const auto* player = bot.localPlayer();
    if (player == nullptr) return TaskState::Waiting;
    const auto& world = bot.world().world();
    auto drops = world.droppedItems();
    if (pendingDropUid_ != 0) {
        const bool stillFloating = std::ranges::any_of(drops, [this](const auto& drop) {
            return drop.uid == pendingDropUid_;
        });
        if (stillFloating && now < dropWaitUntil_) return TaskState::Waiting;
        if (stillFloating) skippedDrops_.insert(pendingDropUid_);
        pendingDropUid_ = 0;
    }
    std::erase_if(drops, [&](const auto& drop) {
        return drop.itemId != item || skippedDrops_.contains(drop.uid) ||
               (split && (drop.tileX() < width_ / 2 ? 0 : 1) != lane_);
    });
    if (drops.empty()) return TaskState::Completed;
    const auto distance = [&](const auto& drop) {
        return std::abs(player->x - drop.tileX()) + std::abs(player->y - drop.tileY());
    };
    const auto& drop = *std::ranges::min_element(drops, std::less<>{}, distance);
    if (distance(drop) <= 1) {
        const auto sent = bot.collectObject(drop.x, drop.y, drop.uid);
        if (pacedOut(sent)) return TaskState::Waiting;
        if (!sent.isOk()) {
            bot.logGame("Dirt Farm: pickup failed: " + sent.error().toString());
            return TaskState::Failed;
        }
        pendingDropUid_ = drop.uid;
        dropWaitUntil_ = now + kConfirmMs;
        movementDeadline_ = 0;
        return TaskState::Waiting;
    }
    const int32_t x = drop.tileX(), y = drop.tileY();
    const std::array stances{PathNode{x, y}, PathNode{x - 1, y}, PathNode{x + 1, y},
                             PathNode{x, y - 1}, PathNode{x, y + 1}};
    PathResult best;
    for (const auto& stance : stances) {
        if (!world.isWalkable(stance.x, stance.y)) continue;
        auto path = Pathfinder::findDirectional(world, player->x, player->y, stance.x,
                                                 stance.y, bot.config().pathfindingMaxNodes);
        if (!path.hasValue() || path.value().nodes.size() < 2) continue;
        const auto& end = path.value().nodes.back();
        if (end.x != stance.x || end.y != stance.y) continue;
        if (best.empty() || path.value().nodes.size() < best.nodes.size()) {
            best = std::move(path.value());
        }
    }
    if (!best.empty()) {
        if (movementDeadline_ == 0 || best.nodes.size() < bestPathSize_) {
            movementDeadline_ = now + kPunchNoProgressMs;
            bestPathSize_ = best.nodes.size();
        }
        if (now < movementDeadline_) {
            const auto& step = best.nodes[1];
            const auto moved = bot.moveTo(step.x, step.y);
            if (moved.isOk() || pacedOut(moved)) return TaskState::Waiting;
        }
    }
    skippedDrops_.insert(drop.uid);
    movementDeadline_ = 0;
    return TaskState::Waiting;
}

void DirtFarmTask::orderUpperRow(const Bot& bot, bool afterRestock) {
    const auto* player = bot.localPlayer();
    if (player == nullptr || upperIndex_ >= upperRowEnd_) return;
    const auto first = upper_.begin() + static_cast<std::ptrdiff_t>(upperIndex_);
    const auto rowEnd = upper_.begin() + static_cast<std::ptrdiff_t>(upperRowEnd_);
    const auto& world = bot.world().world();
    const auto end = std::partition(first, rowEnd, [&](const auto& work) {
        const auto foreground = world.tileAt(work.x, work.y).foreground;
        return foreground == 0 || foreground == kLava;
    });
    if (first == end) return;
    std::sort(first, end, [](const auto& a, const auto& b) { return a.x < b.x; });
    const auto nearest = [player](const auto& a, const auto& b) {
        return std::abs(a.x - player->x) < std::abs(b.x - player->x);
    };
    if (!afterRestock) {
        if (nearest(*(end - 1), *first)) std::reverse(first, end);
        return;
    }
    const auto nearestX = std::min_element(first, end, nearest)->x;
    if (nearestX - first->x > (end - 1)->x - nearestX) std::reverse(first, end);
    const auto from = std::find_if(first, end, [nearestX](const auto& work) {
        return work.x == nearestX;
    });
    std::reverse(first, from + 1);
}

void DirtFarmTask::orderCropsByReach(const Bot& bot, std::vector<TileWork>& crops) {
    const auto* player = bot.localPlayer();
    if (player == nullptr || crops.size() < 2) return;
    const auto& world = bot.world().world();
    const int32_t width = world.width();
    const int32_t cells = width * world.height();
    const auto reachable = Pathfinder::reachable(world, player->x, player->y, cells);
    std::vector<size_t> rank(static_cast<size_t>(cells), reachable.size());
    for (size_t i = 0; i < reachable.size(); ++i) {
        const auto& tile = reachable[i];
        rank[tile.y * width + tile.x] = i;
    }
    std::ranges::stable_sort(crops, std::less<>{}, [&](const auto& crop) {
        return rank[crop.y * width + crop.x];
    });
}

TaskState DirtFarmTask::updateLayers(Bot& bot, uint64_t now) {
    bool split = false;
    if (crew_) {
        std::lock_guard lock(crew_->mutex);
        split = crew_->split;
    }
    if (team_ && workIndex_ <= shaftEnd_ && phase_ == Phase::Lower) {
        if (workIndex_ == shaftEnd_ && skippedWork_ != 0) {
            bot.logGame("Dirt Farm: could not open the shared entrance; another worker can retry.");
            {
                std::lock_guard lock(team_->mutex_);
                const size_t laneIdx = (lane_ >= 0 && lane_ < 2) ? static_cast<size_t>(lane_) : 1;
                if (team_->shaftOwner_[laneIdx] == this) team_->shaftOwner_[laneIdx] = nullptr;
            }
            return TaskState::Failed;
        }
        if (waitForShaft(bot)) return TaskState::Waiting;
    }
    const auto assigned = [&](int32_t x) { return !split || (x < width_ / 2 ? 0 : 1) == lane_; };
    const auto skipOtherLane = [&](const std::vector<TileWork>& work, size_t& index) {
        if (index >= work.size() || assigned(work[index].x)) return;
        do {
            ++index;
        } while (index < work.size() && !assigned(work[index].x));
        resetWork();
    };
    if (phase_ == Phase::Lower) skipOtherLane(lower_, workIndex_);
    if (phase_ == Phase::Upper) skipOtherLane(upper_, upperIndex_);
    if (phase_ == Phase::Lower && workIndex_ < lower_.size()) {
        return doWork(bot, lower_[workIndex_], now);
    }
    if (phase_ == Phase::Upper && upperIndex_ < upper_.size()) {
        if (upper_[upperIndex_].kind == Work::Build && upperIndex_ >= upperRowEnd_) {
            const int32_t row = upper_[upperIndex_].y;
            upperRowEnd_ = upperIndex_ + 1;
            while (upperRowEnd_ < upper_.size() && upper_[upperRowEnd_].y == row &&
                   assigned(upper_[upperRowEnd_].x)) ++upperRowEnd_;
            orderUpperRow(bot, false);
        }
        return doWork(bot, upper_[upperIndex_], now);
    }
    if (phase_ != Phase::Sow && now < nextActionAt_) return TaskState::Waiting;
    if (phase_ == Phase::Upper && upperIndex_ == upper_.size()) {
        if (skippedWork_ != 0) {
            bot.logGame("Dirt Farm: finished the reachable work; " +
                        std::to_string(skippedWork_) + " sections or tiles were skipped.");
            return TaskState::Failed;
        }
        bot.logGame("Dirt Farm: planned work finished.");
        return finishBuild(bot, now);
    }
    const auto finishRestock = [&] {
        phase_ = harvestReturn_;
        if (bot.inventory().has(kDirt)) {
            if (phase_ == Phase::Upper) orderUpperRow(bot, true);
            bot.logGame("Dirt Farm: resuming construction with " +
                        std::to_string(bot.inventory().countOf(kDirt)) + " Dirt.");
            resetWork();
        } else {
            bot.logGame("Dirt Farm: skipped a placement because no reachable Dirt or usable crop remains.");
            ++skippedWork_;
            advanceWork();
        }
        return TaskState::Waiting;
    };
    const bool restocking = phase_ == Phase::GatherDirt || phase_ == Phase::GatherSeed ||
                            phase_ == Phase::Sow || phase_ == Phase::Harvest ||
                            phase_ == Phase::GatherHarvest;
    if (restocking && sharing_) {
        bool receiving = false;
        {
            const std::lock_guard lock(sharing_->mutex);
            receiving = sharing_->transfer && sharing_->transfer->recipient == sharingSlot_;
        }
        if (receiving) {
            if (receiveSharedDirt(bot, now)) return TaskState::Waiting;
            if (bot.inventory().has(kDirt)) return finishRestock();
        }
    }
    if (restocking && bot.inventory().countOf(kDirt) >= kMaxStack) return finishRestock();

    const auto beginHarvest = [&] {
        const auto& world = bot.world().world();
        harvestTargets_.clear();
        {
            const auto guard = world.readGuard();
            for (int32_t y = 0; y < world.height(); ++y) {
                for (int32_t x = 0; x < width_; ++x) {
                    if (assigned(x) && (!team_ || teamRowOwner(y) == worker_) &&
                        world.tileAt(x, y).foreground == kDirtSeed) {
                        harvestTargets_.push_back({x, y, Work::Harvest});
                    }
                }
            }
        }
        orderCropsByReach(bot, harvestTargets_);
        phase_ = Phase::Harvest;
        cropIndex_ = 0;
        resetWork();
    };
    if (phase_ == Phase::GatherDirt || phase_ == Phase::GatherHarvest) {
        const auto state = collectFloating(bot, kDirt, now, split);
        if (state != TaskState::Completed) return state;
        if (phase_ == Phase::GatherDirt) {
            if (receiveSharedDirt(bot, now)) return TaskState::Waiting;
            beginHarvest();
        } else {
            if (bot.inventory().has(kDirt) || sowAttempted_) return finishRestock();
            phase_ = Phase::GatherSeed;
        }
    }
    if (phase_ == Phase::GatherSeed) {
        if (receiveSharedDirt(bot, now)) return TaskState::Waiting;
        if (bot.inventory().countOf(kDirtSeed) < kDirtSeedsPerRestock) {
            const auto state = collectFloating(bot, kDirtSeed, now, split);
            if (state != TaskState::Completed) return state;
        }
        if (!bot.inventory().has(kDirtSeed)) return finishRestock();
        phase_ = Phase::Sow;
        sowAttempted_ = true;
        firstPlantAt_ = 0;
        plantedForDirt_ = 0;
        orderCropsByReach(bot, crops_);
        cropIndex_ = 0;
        resetWork();
    }
    if (phase_ == Phase::Lower) {
        phase_ = Phase::Respawn;
        respawnDeadline_ = 0;
    }
    if (phase_ == Phase::Sow) {
        skipOtherLane(crops_, cropIndex_);
        const bool waitElapsed = firstPlantAt_ != 0 && now - firstPlantAt_ >= kFirstHarvestDelayMs;
        if (plantedForDirt_ < kDirtSeedsPerRestock && cropIndex_ < crops_.size() &&
            (bot.inventory().has(kDirtSeed) || placementAttempts_ != 0)) {
            TileWork plant = crops_[cropIndex_];
            plant.kind = Work::Plant;
            return doWork(bot, plant, now);
        }
        if (firstPlantAt_ != 0 && !waitElapsed) return TaskState::Waiting;
        beginHarvest();
    }
    if (phase_ == Phase::Respawn) {
        const auto* player = bot.localPlayer();
        if (respawnDeadline_ == 0) {
            const auto status = bot.respawn();
            if (pacedOut(status)) return TaskState::Waiting;
            if (!status.isOk()) {
                bot.logGame("Dirt Farm stopped: " + status.error().toString());
                return TaskState::Failed;
            }
            respawnDeadline_ = now + kPunchNoProgressMs;
            return TaskState::Waiting;
        }
        if (player != nullptr && player->x == doorX_ && player->y == walkY_) {
            phase_ = Phase::Upper;
        } else if (now >= respawnDeadline_) {
            bot.logGame("Dirt Farm stopped: respawn did not reach the White Door.");
            return TaskState::Failed;
        }
        return TaskState::Waiting;
    }
    skipOtherLane(harvestTargets_, cropIndex_);
    if (cropIndex_ >= harvestTargets_.size()) {
        const auto& world = bot.world().world();
        if (std::ranges::any_of(harvestTargets_, [&](const auto& crop) {
                return assigned(crop.x) && world.tileAt(crop.x, crop.y).foreground == kDirtSeed;
            })) {
            orderCropsByReach(bot, harvestTargets_);
            cropIndex_ = 0;
            nextActionAt_ = now + kConfirmMs;
        } else {
            phase_ = Phase::GatherHarvest;
            resetWork();
        }
        return TaskState::Waiting;
    }
    return doWork(bot, harvestTargets_[cropIndex_], now);
}

TaskState DirtFarmTask::doWork(Bot& bot, const TileWork& work, uint64_t now) {
    const auto fail = [&](const std::string& reason) {
        bot.logGame("Dirt Farm stopped at " + std::to_string(work.x) + "," +
                    std::to_string(work.y) + ": " + reason);
        return TaskState::Failed;
    };
    const auto skip = [&](const std::string& reason) {
        if (work.kind == Work::PrepareFloor) {
            advanceWork();
            return TaskState::Waiting;
        }
        const std::string message = "Dirt Farm skipped " + std::to_string(work.x) + "," +
                                    std::to_string(work.y) + ": " + reason;
        bot.logGame(message);
        LUM_WARN("bot.dirtfarm", "%s", message.c_str());
        if (phase_ == Phase::Harvest) {
            harvestTargets_.erase(harvestTargets_.begin() + static_cast<std::ptrdiff_t>(cropIndex_));
        } else if (phase_ == Phase::Sow) {
            ++cropIndex_;
        } else {
            ++skippedWork_;
            auto& index = phase_ == Phase::Upper ? upperIndex_ : workIndex_;
            index = work.kind == Work::ClearBackground ? index + 1 :
                    std::max(index + 1, work.nextSection);
        }
        resetWork();
        return TaskState::Waiting;
    };
    const auto* player = bot.localPlayer();
    if (player == nullptr) return fail("missing player position");
    const auto& world = bot.world().world();
    const game::Tile tile = world.tileAt(work.x, work.y);
    const bool repairsOnPass = work.kind == Work::PrepareFloor;
    const bool replacesFloor = repairsOnPass || work.kind == Work::RepairFloor;
    const bool buildsDirt = work.kind == Work::Build || replacesFloor;
    const bool clearsBackground = work.kind == Work::ClearBackground;
    const bool seedConfirmed = tile.foreground == kDirtSeed && work.kind == Work::Plant;
    const bool clearedLava = tile.foreground == 0 && (work.kind == Work::Clear || buildsDirt) &&
                             punchProgressDeadline_ != 0 && previousTile_ == kLava;
    if (clearedLava && !waitingForLavaDrops_) {
        // The tile update can arrive before the drop spawns.
        waitingForLavaDrops_ = true;
        nextActionAt_ = now + kConfirmMs;
        return TaskState::Waiting;
    }
    const auto collectLavaDrops = [&]() -> std::optional<TaskState> {
        if (now < nextActionAt_) return TaskState::Waiting;
        for (const auto& drop : world.droppedItems()) {
            if ((drop.itemId != kLava && drop.itemId != kLavaSeed) ||
                drop.tileX() != work.x || std::abs(drop.tileY() - work.y) > 1) continue;
            if (lavaDropUid_ != drop.uid) {
                lavaDropUid_ = drop.uid;
                attempts_ = 0;
            }
            if (attempts_ >= kMaxAttempts) return skip("Lava pickup was not confirmed");
            const auto sent = bot.collectObject(drop.x, drop.y, drop.uid);
            if (pacedOut(sent)) return TaskState::Waiting;
            if (!sent.isOk()) return fail(sent.error().toString());
            ++attempts_;
            nextActionAt_ = now + kConfirmMs;
            return TaskState::Waiting;
        }
        return std::nullopt;
    };
    if (clearedLava && work.kind == Work::Clear) {
        if (const auto state = collectLavaDrops()) return *state;
    }
    if (seedConfirmed || (buildsDirt && tile.foreground == kDirt) ||
        (work.kind == Work::Clear && tile.foreground == 0) ||
        (clearsBackground && (tile.foreground != 0 || tile.background != kCaveBackground))) {
        if (seedConfirmed && placementAttempts_ > 0) {
            ++plantedForDirt_;
            growth_.markPlanted(work.x, work.y, now);
            if (firstPlantAt_ == 0) {
                firstPlantAt_ = now;
                bot.logGame("Dirt Farm: waiting 30 seconds from the first Dirt Seed before harvesting.");
            }
        }
        advanceWork();
        return TaskState::Waiting;
    }
    if (now < nextActionAt_) return TaskState::Waiting;
    if (farmBedrock(world, work.x, work.y)) return skip("Bedrock blocks the planned route");
    if (work.kind == Work::RecordPlantSite || work.kind == Work::Plant) {
        const bool hasFloor = !world.isWalkable(work.x, work.y + 1) ||
                              farmBedrock(world, work.x, work.y + 1);
        if (work.kind == Work::RecordPlantSite || !hasFloor || tile.foreground != 0) {
            advanceWork(hasFloor);
            return TaskState::Waiting;
        }
    }
    if (work.kind == Work::Harvest &&
        ((tile.foreground != kDirtSeed && tile.foreground != 0) ||
         (tile.foreground == 0 && punchProgressDeadline_ == 0 && !waitingForHarvestDrop_) ||
         (tile.foreground == kDirtSeed && !growth_.cropReady(tile, bot.items(), work.x, work.y, now)))) {
        advanceWork();
        return TaskState::Waiting;
    }
    if (buildsDirt && !bot.inventory().has(kDirt)) {
        if (repairsOnPass) {
            advanceWork();
            return TaskState::Waiting;
        }
        harvestReturn_ = phase_;
        phase_ = Phase::GatherDirt;
        bot.logGame("Dirt Farm: out of Dirt; looking for dropped Dirt.");
        sowAttempted_ = false;
        shareTried_ = false;
        skippedDrops_.clear();
        pendingDropUid_ = 0;
        resetWork();
        return TaskState::Waiting;
    }
    const auto reposition = [&] {
        stalledActionPosition_ = std::pair{player->x, player->y};
        movementDeadline_ = 0;
    };
    if (placementAttempts_ >= kPlacementAttemptsPerPosition) {
        if (stalledActionPosition_ || repairsOnPass) {
            return skip(buildsDirt ? "placement was not confirmed (Dirt)" :
                                     "placement was not confirmed (Dirt Seed)");
        }
        reposition();
        placementAttempts_ = 0;
    }
    const bool exactWork = work.kind == Work::Enter || work.kind == Work::Plant ||
                           work.kind == Work::Harvest;
    const auto stance = [&](int32_t x, int32_t y) {
        if (!world.isWalkable(x, y) || stalledActionPosition_ == std::pair{x, y}) return false;
        if (work.kind == Work::Build && !stalledActionPosition_) return x == work.x && y == work.y + 1;
        if (exactWork && !stalledActionPosition_) return x == work.x && y == work.y;
        if (!replacesFloor) return std::abs(x - work.x) + std::abs(y - work.y) == 1;
        if (y == work.y + 1 && x == work.x && world.inBounds(x, y + 1)) {
            return farmBedrock(world, x, y + 1) || !world.isWalkable(x, y + 1);
        }
        return y == work.y - 1 && x > 0 && x < width_ - 1 && std::abs(x - work.x) == 1 &&
               (tile.foreground == 0 || !world.isWalkable(x, work.y));
    };
    if (!stance(player->x, player->y)) {
        const int32_t x = work.x, y = work.y;
        const std::array candidates{
            PathNode{x, y}, PathNode{x, y + 1}, PathNode{x, y - 1}, PathNode{x + 1, y},
            PathNode{x - 1, y}, PathNode{x + 1, y - 1}, PathNode{x - 1, y - 1},
        };
        PathResult best;
        for (const auto& target : candidates) {
            if (!stance(target.x, target.y)) continue;
            auto path = Pathfinder::findDirectional(world, player->x, player->y, target.x, target.y,
                                                    bot.config().pathfindingMaxNodes);
            if (!path.hasValue() || path.value().nodes.size() < 2) continue;
            const auto& end = path.value().nodes.back();
            if (end.x != target.x || end.y != target.y) continue;
            if (best.empty() || path.value().nodes.size() < best.nodes.size()) {
                best = std::move(path.value());
            }
        }
        if (best.empty()) {
            if (stalledActionPosition_ && tile.foreground == 0) {
                return skip(buildsDirt ? "Dirt placement unconfirmed and no alternate position reachable" :
                                         "Dirt Seed placement unconfirmed and no alternate position reachable");
            }
            return skip("no reachable position for the work tile");
        }
        const size_t pathSize = best.nodes.size();
        if (movementDeadline_ == 0 || pathSize < bestPathSize_) {
            bestPathSize_ = pathSize;
            movementDeadline_ = now + kPunchNoProgressMs;
        } else if (now >= movementDeadline_) {
            return skip("the bot could not reach the work tile");
        }
        const auto& step = best.nodes[1];
        const auto moved = bot.moveTo(step.x, step.y);
        return moved.isOk() || pacedOut(moved) ? TaskState::Waiting : fail(moved.error().toString());
    }

    if (work.kind == Work::Enter) {
        advanceWork();
        return TaskState::Waiting;
    }
    if (work.kind == Work::Harvest && (tile.foreground == 0 || tile.foreground == kDirtSeed)) {
        const bool harvested = tile.foreground == 0;
        if (harvested && punchProgressDeadline_ != 0) {
            punchProgressDeadline_ = 0;
            waitingForHarvestDrop_ = true;
            nextActionAt_ = now + kConfirmMs;
            return TaskState::Waiting;
        }
        for (const auto& drop : world.droppedItems()) {
            if ((drop.itemId != kDirt && drop.itemId != kDirtSeed) ||
                std::abs(drop.tileX() - work.x) + std::abs(drop.tileY() - work.y) > 2 ||
                bot.inventory().countOf(drop.itemId) >= kMaxStack) continue;
            if (attempts_ >= kMaxAttempts) return skip("drop pickup was not confirmed");
            const auto collected = bot.collectObject(drop.x, drop.y, drop.uid);
            if (pacedOut(collected)) return TaskState::Waiting;
            if (!collected.isOk()) return fail(collected.error().toString());
            ++attempts_;
            nextActionAt_ = now + kConfirmMs;
            return TaskState::Waiting;
        }
        if (harvested) {
            advanceWork();
            return TaskState::Waiting;
        }
    }
    if (!editable(world, work.x, work.y, player->userId)) return skip("tile is protected");
    const bool breaking = work.kind == Work::Clear || clearsBackground ||
                          (buildsDirt && tile.foreground == kLava) ||
                          (work.kind == Work::Harvest && tile.foreground == kDirtSeed);
    if (breaking) {
        if (work.kind == Work::Clear && tile.foreground != kDirt && tile.foreground != kRock &&
            tile.foreground != kLava) {
            return skip("unexpected block in the work row");
        }
        const auto health = world.tileHealth(work.x, work.y);
        if (punchProgressDeadline_ == 0 || health < previousHealth_) {
            punchProgressDeadline_ = now + kPunchNoProgressMs;
        } else if (now >= punchProgressDeadline_) {
            if (exactWork || stalledActionPosition_) return skip("no punch progress");
            reposition();
            punchProgressDeadline_ = 0;
            return TaskState::Waiting;
        }
        const auto sent = bot.punch(work.x, work.y, false);
        if (pacedOut(sent)) return TaskState::Waiting;
        if (!sent.isOk()) return fail(sent.error().toString());
        previousTile_ = tile.foreground;
        previousHealth_ = health;
        nextActionAt_ = now + (work.kind == Work::Harvest ? kConfirmMs : kPunchIntervalMs);
        return TaskState::Waiting;
    }
    if (tile.foreground != 0) return skip("tile is occupied");
    if (buildsDirt) {
        if (const auto state = collectLavaDrops()) return *state;
    }
    const auto item = buildsDirt ? kDirt : kDirtSeed;
    if (!bot.inventory().has(item)) {
        for (const auto& drop : world.droppedItems()) {
            if (drop.itemId != item ||
                std::abs(drop.tileX() - work.x) + std::abs(drop.tileY() - work.y) > 2) continue;
            if (attempts_ >= kMaxAttempts) return skip("material pickup was not confirmed");
            const auto collected = bot.collectObject(drop.x, drop.y, drop.uid);
            if (pacedOut(collected)) return TaskState::Waiting;
            if (!collected.isOk()) return fail(collected.error().toString());
            ++attempts_;
            nextActionAt_ = now + kConfirmMs;
            return TaskState::Waiting;
        }
        advanceWork();
        return TaskState::Waiting;
    }
    const auto sent = bot.place(work.x, work.y, item, false);
    if (pacedOut(sent)) return TaskState::Waiting;
    if (!sent.isOk()) return fail(sent.error().toString());
    ++placementAttempts_;
    nextActionAt_ = now + kConfirmMs;
    return TaskState::Waiting;
}

void DirtFarmTask::releaseLane() {
    if (const auto sharing = std::exchange(sharing_, nullptr); sharing && lane_ >= 0) {
        const std::lock_guard lock(sharing->mutex);
        sharing->offers[sharingSlot_] = 0;
        const auto& transfer = sharing->transfer;
        if (transfer && (transfer->recipient == sharingSlot_ || transfer->donor == sharingSlot_)) {
            sharing->transfer.reset();
        }
    }
    if (team_) {
        std::lock_guard lock(team_->mutex_);
        if (lane_ >= 0 && lane_ < 2 && team_->shaftOwner_[lane_] == this) {
            team_->shaftOwner_[lane_] = nullptr;
        }
    }
    if (crew_) {
        std::lock_guard lock(crew_->mutex);
        for (auto& worker : crew_->workers) {
            if (worker == this) worker = nullptr;
        }
    }
}

size_t DirtFarmTask::teamRowOwner(int32_t y) const {
    const int32_t row = y > walkY_ ? (y - walkY_ - 1) / 2 :
        (worldHeight_ - walkY_ - 1) / 2 + (walkY_ - y) / 2;
    return static_cast<size_t>(row) % team_->workers_;
}

bool DirtFarmTask::waitForShaft(Bot& bot) {
    std::lock_guard lock(team_->mutex_);
    const size_t laneIdx = (lane_ >= 0 && lane_ < 2) ? static_cast<size_t>(lane_) : 1;
    if (team_->shaftReady_[laneIdx]) {
        workIndex_ = shaftEnd_;
        return false;
    }
    if (team_->shaftOwner_[laneIdx] == nullptr) {
        team_->shaftOwner_[laneIdx] = this;
        bot.logGame("Dirt Farm: opening the shared entrance.");
    }
    if (team_->shaftOwner_[laneIdx] != this) return true;
    if (workIndex_ == shaftEnd_) team_->shaftReady_[laneIdx] = true;
    return false;
}

void DirtFarmTask::finishTeamWork(Bot& bot) {
    Completion completion;
    {
        std::lock_guard lock(team_->mutex_);
        if (--team_->remainingCleanup_ != 0) return;
        completion = std::move(team_->completion_);
    }
    bot.logGame("Dirt Farm: all workers finished.");
    if (completion) completion(bot);
}

TaskState DirtFarmTask::finishBuild(Bot& bot, uint64_t now) {
    buildFinished_ = true;
    phase_ = Phase::Cleanup;
    cleanupIndex_ = 0;
    cleanupDeadline_ = 0;
    cleanupFailed_ = false;
    nextActionAt_ = 0;
    if (team_) {
        const std::lock_guard lock(team_->mutex_);
        --team_->remainingBuild_;
    } else if (crew_) {
        const std::lock_guard lock(crew_->mutex);
        crew_->finished[lane_] = true;
        if (!crew_->split) crew_->finished[0] = true;
    }
    return cleanupInventory(bot, now);
}

bool DirtFarmTask::receiveSharedDirt(Bot& bot, uint64_t now) {
    if (!sharing_) return false;
    const auto* player = bot.localPlayer();
    if (!player) return false;
    const auto& world = bot.world().world();
    std::optional<DirtFarmSharing::Transfer> transfer;
    {
        const std::lock_guard lock(sharing_->mutex);
        auto& active = sharing_->transfer;
        if (active && now >= active->deadline) active.reset();
        if (active && active->recipient == sharingSlot_) {
            if (bot.inventory().has(kDirt)) {
                active.reset();
                bot.logGame("Dirt Farm: received shared Dirt.");
                return false;
            }
            if (player->x != active->meeting.x || player->y != active->meeting.y) {
                active.reset();
                return false;
            }
        } else {
            if (shareTried_ || bot.inventory().has(kDirt)) return false;
            const auto offer = std::ranges::max_element(sharing_->offers);
            if (offer == sharing_->offers.end() || *offer == 0) return false;
            if (active) return true;
            const auto donor = static_cast<size_t>(offer - sharing_->offers.begin());
            active = DirtFarmSharing::Transfer{donor, sharingSlot_, {player->x, player->y},
                                               *offer, now + kShareMeetMs};
            existingShareDrops_.clear();
            for (const auto& drop : world.droppedItems()) {
                if (drop.itemId == kDirt) existingShareDrops_.insert(drop.uid);
            }
            nextSharePickup_ = 0;
            shareTried_ = true;
            bot.logGame("Dirt Farm: waiting for Dirt from a finished bot.");
        }
        transfer = active;
    }
    if (!transfer->requested || now < nextSharePickup_) return true;
    for (const auto& drop : world.droppedItems()) {
        if (drop.itemId != kDirt || existingShareDrops_.contains(drop.uid) ||
            std::abs(drop.tileX() - player->x) > 1 || std::abs(drop.tileY() - player->y) > 1) continue;
        const auto status = bot.collectObject(drop.x, drop.y, drop.uid);
        if (!pacedOut(status)) nextSharePickup_ = now + kConfirmMs;
        break;
    }
    return true;
}

void DirtFarmTask::offerSharedDirt(Bot& bot, uint64_t now, size_t unfinished) {
    const auto held = bot.inventory().countOf(kDirt);
    const auto* player = bot.localPlayer();
    if (!player) return;
    std::optional<DirtFarmSharing::Transfer> transfer;
    {
        const std::lock_guard lock(sharing_->mutex);
        sharing_->offers[sharingSlot_] = held == 0 ? 0 :
            std::max(1u, held / static_cast<uint32_t>(unfinished));
        auto& active = sharing_->transfer;
        if (active && now >= active->deadline) active.reset();
        const bool donating = active && active->donor == sharingSlot_;
        bot.setDirtFarmDonating(donating);
        if (!donating || active->requested) return;
        transfer = active;
    }
    const auto cancel = [&] {
        const std::lock_guard lock(sharing_->mutex);
        auto& active = sharing_->transfer;
        if (active && active->donor == sharingSlot_ && active->recipient == transfer->recipient) {
            active.reset();
        }
    };
    if (held == 0) { cancel(); return; }
    const auto [x, y] = transfer->meeting;
    if (player->x != x || player->y != y) {
        const auto& world = bot.world().world();
        const auto route = Pathfinder::findDirectional(world, player->x, player->y, x, y,
                                                      bot.config().pathfindingMaxNodes);
        if (!route.hasValue() || route.value().nodes.size() < 2 ||
            route.value().nodes.back().x != x || route.value().nodes.back().y != y) {
            cancel();
            return;
        }
        const auto& step = route.value().nodes[1];
        const auto status = bot.moveTo(step.x, step.y);
        if (!status.isOk() && !pacedOut(status)) cancel();
        return;
    }
    const std::lock_guard lock(sharing_->mutex);
    auto& active = sharing_->transfer;
    if (!active || active->donor != sharingSlot_ || active->recipient != transfer->recipient ||
        active->deadline != transfer->deadline) return;
    const auto amount = std::min(held, transfer->amount);
    const auto status = bot.drop(kDirt, amount);
    if (status.isOk()) {
        active->requested = true;
        active->deadline = now + kSharePickupMs;
        bot.logGame("Dirt Farm: sharing " + std::to_string(amount) + " Dirt.");
    } else if (!pacedOut(status) && status.error().code() != ErrorCode::ALREADY_RUNNING) {
        active.reset();
    }
}

TaskState DirtFarmTask::cleanupInventory(Bot& bot, uint64_t now) {
    bool buildFailed = false;
    size_t unfinished = 0;
    if (team_) {
        const std::lock_guard lock(team_->mutex_);
        buildFailed = team_->buildFailed_;
        unfinished = team_->remainingBuild_;
    } else if (crew_) {
        const std::lock_guard lock(crew_->mutex);
        if (crew_->split && !crew_->finished[1 - lane_]) {
            buildFailed = crew_->workers[1 - lane_] == nullptr;
            unfinished = 1;
        }
    }
    if (buildFailed) {
        bot.logGame("Dirt Farm: team build incomplete; keeping the remaining materials.");
        return TaskState::Failed;
    }
    if (unfinished != 0) {
        offerSharedDirt(bot, now, unfinished);
        return TaskState::Waiting;
    }
    bot.setDirtFarmDonating(false);

    while (cleanupIndex_ < kCleanupItems.size()) {
        const uint16_t item = kCleanupItems[cleanupIndex_];
        if (bot.inventory().has(item)) {
            if (cleanupDeadline_ == 0) cleanupDeadline_ = now + kTrashDeadlineMs;
            if (now < cleanupDeadline_) {
                if (now < nextActionAt_) return TaskState::Waiting;
                const auto status = bot.trash(item);
                if (status.isOk()) {
                    nextActionAt_ = now + kTrashRetryMs;
                    return TaskState::Waiting;
                }
                if (pacedOut(status) || status.error().code() == ErrorCode::ALREADY_RUNNING ||
                    status.error().code() == ErrorCode::ITEM_NOT_FOUND) return TaskState::Waiting;
            }
            cleanupFailed_ = true;
            bot.logGame("Dirt Farm: trash was not confirmed for item #" + std::to_string(item) + ".");
        }
        ++cleanupIndex_;
        cleanupDeadline_ = 0;
        nextActionAt_ = 0;
    }
    if (cleanupFailed_) return TaskState::Failed;
    bot.stopWalk();
    const auto respawned = bot.respawn();
    if (pacedOut(respawned)) return TaskState::Waiting;
    if (!respawned.isOk()) {
        bot.logGame("Dirt Farm: final respawn failed: " + respawned.error().toString());
        return TaskState::Failed;
    }
    phase_ = Phase::Done;
    if (team_) finishTeamWork(bot);
    else if (completion_) completion_(bot);
    return TaskState::Completed;
}

void DirtFarmTask::stop(Bot& bot) {
    releaseLane();
    bot.setDirtFarmDonating(false);
    if (!bot.walking()) bot.setActivity(ActivityState::Idle);
}

} // namespace zephyr::bot
