#include "Bot/Farming/FarmingEngine.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>

#include "Bot/Automation/PlaceBreakTask.hpp"
#include "Bot/Automation/Presets.hpp"
#include "Bot/Bot.hpp"
#include "Bot/Pathfinding/Pathfinder.hpp"
#include "Core/Logger.hpp"

namespace zephyr::bot {

namespace {

/// Gems and essences are currency: a drop on or beside the factory row is worth
/// picking up even with a full bag, and leaving one there blocks the seed and
/// crop drops next to it (the owner's "gem ngeblock drop" report). Same ids the
/// standalone collector uses in Automation/Presets.cpp.
bool isCurrencyDrop(uint16_t itemId, bool collectGems, bool collectEssences) {
    if (collectGems && itemId == 112) return true;
    return collectEssences &&
           (itemId == 5024 || itemId == 5026 || itemId == 5028 || itemId == 5030);
}

} // namespace

namespace {

constexpr const char* kSubsystem = "bot.farming";

/// Whether the catalogue says this id is a seed, which is the only thing worth
/// putting in the ground: a seed grows back into what is being farmed, while any
/// other id is a block, a piece of clothing or a tool that gets *placed* and then
/// never harvested. The rule itself lives in `ItemDefinition::isSeedItem()` (odd
/// id, `actionType == kSeed`) so there is one definition of "seed" in the tree.
///
/// This replaced a hand written eight id whitelist that held 16 (Grass, a
/// foreground block) and 130/138/144 (Hot Head, Cyclopean Visor, X-Ray Specs --
/// clothing) next to five real seeds. Auto-farm planted item 16, so it put Grass
/// blocks in the ground and farmed nothing.
bool isSeed(const game::ItemDatabase* items, uint16_t itemId) {
    const game::ItemDefinition* item = items != nullptr ? items->find(itemId) : nullptr;
    return item != nullptr && item->isSeedItem();
}

/// The first seed in the bot's bag, or 0 when it is carrying none. This is the
/// only source of a *real* item id for the farm: the built-in catalogue is a stub
/// whose ids disagree with the shipped items.dat (16 is Fist there and Grass
/// here), so a constant would be planting a guess.
uint16_t firstSeedInBag(const Bot& bot) {
    const game::ItemDatabase* catalogue = bot.items();
    if (catalogue == nullptr) {
        return 0;
    }
    for (const game::Inventory::Entry& entry : bot.inventory().entries()) {
        const game::ItemDefinition* definition = catalogue->find(entry.id);
        if (definition != nullptr && definition->isSeedItem()) {
            return entry.id;
        }
    }
    return 0;
}

/// How long an unknown seed is taken to grow. `ItemDefinition::growTime` comes
/// from items.dat and is real for a real seed; the built-in catalogue is a stub
/// that leaves it 0, so a minute stands in. It is a deliberate timeout, not a
/// measurement: long enough to skip a fresh seedling, short enough that a wrong
/// guess cannot stall a farm.
constexpr uint32_t kUnknownGrowSeconds = 60;

uint64_t growWindowMs(const game::ItemDatabase* items, uint16_t itemId) {
    const game::ItemDefinition* item = items != nullptr ? items->find(itemId) : nullptr;
    const uint32_t seconds =
        item != nullptr && item->growTime != 0 ? item->growTime : kUnknownGrowSeconds;
    return static_cast<uint64_t>(seconds) * 1000ULL;
}

uint32_t tileKey(int32_t x, int32_t y) {
    return (static_cast<uint32_t>(y) & 0xFFFFu) << 16 | (static_cast<uint32_t>(x) & 0xFFFFu);
}

} // namespace

bool GrowthClock::cropReady(const game::Tile& tile, const game::ItemDatabase* items, int32_t x,
                            int32_t y, uint64_t nowMs) {
    const uint32_t key = tileKey(x, y);
    const auto tracked = since_.find(key);
    if (tracked == since_.end()) {
        if (!tile.isSeedling()) {
            return true; // nothing on the tile says it is still growing
        }
        since_.emplace(key, nowMs);
        return false;
    }
    // The entry exists because the tile is a crop that started growing; the flag
    // may or may not have cleared since, and only the seed's own grow time ends
    // the wait.
    return nowMs >= tracked->second + growWindowMs(items, tile.foreground);
}

void GrowthClock::markPlanted(int32_t x, int32_t y, uint64_t nowMs) {
    since_[tileKey(x, y)] = nowMs;
}

core::JsonValue FarmProfile::toJson() const {
    core::JsonValue root = core::JsonValue::object();
    root.set("name", name);
    root.set("world", world);
    root.set("target_item", static_cast<int64_t>(targetItem));
    root.set("plant_item", static_cast<int64_t>(plantItem));
    root.set("harvest_tool", static_cast<int64_t>(harvestTool));
    root.set("drop_item", static_cast<int64_t>(dropItem));
    root.set("search_radius", static_cast<int64_t>(searchRadius));
    root.set("max_targets", static_cast<int64_t>(maxTargetsPerCycle));
    root.set("action_delay_ms", static_cast<int64_t>(actionDelayMs));
    root.set("cycle_delay_ms", static_cast<int64_t>(cycleDelayMs));
    root.set("replant", replant);
    root.set("drop_collected", dropCollected);
    root.set("diagonal", followDiagonally);
    root.set("max_cycles", static_cast<int64_t>(maxCycles));
    root.set("stop_when_full", stopWhenFull);
    return root;
}

Result<FarmProfile> FarmProfile::fromJson(const core::JsonValue& value) {
    if (!value.isObject()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "farm profile must be a JSON object");
    }
    FarmProfile profile;
    profile.name = value.getString("name", "default");
    profile.world = value.getString("world", "FARM");
    profile.targetItem = static_cast<uint16_t>(value.getInt("target_item", 0));
    profile.plantItem = static_cast<uint16_t>(value.getInt("plant_item", 0));
    profile.harvestTool = static_cast<uint16_t>(value.getInt("harvest_tool", 0));
    profile.dropItem = static_cast<uint16_t>(value.getInt("drop_item", 0));
    profile.searchRadius = static_cast<int32_t>(value.getInt("search_radius", 12));
    profile.maxTargetsPerCycle = static_cast<int32_t>(value.getInt("max_targets", 4));
    profile.actionDelayMs = static_cast<uint32_t>(value.getInt("action_delay_ms", 110));
    profile.cycleDelayMs = static_cast<uint32_t>(value.getInt("cycle_delay_ms", 600));
    profile.replant = value.getBool("replant", true);
    profile.dropCollected = value.getBool("drop_collected", false);
    profile.followDiagonally = value.getBool("diagonal", true);
    profile.maxCycles = static_cast<uint32_t>(value.getInt("max_cycles", 0));
    profile.stopWhenFull = value.getBool("stop_when_full", true);
    return profile;
}

// ---------------------------------------------------------------------------
// FarmingTask
// ---------------------------------------------------------------------------

core::Status FarmingTask::start(Bot& bot) {
    // The seed is resolved once, here, before a single tile is looked at.
    //
    //  * an unset id (0) takes the first seed in the bag. Resolved at start
    //    rather than when the profile is built, so auto-farm can be queued before
    //    the bot has logged in and received its inventory.
    //  * an id that the catalogue does not call a seed is refused. The profile
    //    comes from config, and a block here would be placed on every empty tile
    //    in range and then never harvested: the farm would look like it worked
    //    while farming nothing. Refusing rather than substituting keeps a caller's
    //    explicit choice from being silently ignored.
    //  * nothing to plant is said out loud instead of farming air.
    if (profile_.replant) {
        if (profile_.plantItem == 0) {
            profile_.plantItem = firstSeedInBag(bot);
        }
        if (!isSeed(bot.items(), profile_.plantItem)) {
            return Error(ErrorCode::INVALID_ARGUMENT,
                         profile_.plantItem == 0
                             ? std::string("farming needs a seed in the bag")
                             : "farming replants seeds only; item " +
                                   std::to_string(profile_.plantItem) + " is not a seed")
                .with("item", std::to_string(profile_.plantItem));
        }
        if (profile_.targetItem == 0) {
            // A planted tile keeps the seed in `foreground` while it grows -- that
            // is what the world renderer draws the tree from -- so the thing to
            // harvest is the seed that was planted.
            profile_.targetItem = profile_.plantItem;
        }
    }
    if (!bot.hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "farming needs a loaded world");
    }
    if (!bot.world().name().empty() && !profile_.world.empty() &&
        bot.world().name() != profile_.world) {
        LUM_INFO(kSubsystem, "farming profile expects world '%s' but the bot is in '%s'",
                 profile_.world.c_str(), bot.world().name().c_str());
    }
    queue_.clear();
    currentPass_.clear();
    growth_.clear();
    passIndex_ = 0;
    stats_ = FarmStats{};
    planting_ = false;
    waiting_ = false;
    nextActionAtMs_ = 0;
    currentItem_ = profile_.targetItem;
    return Status::ok();
}

void FarmingTask::stop(Bot& bot) {
    static_cast<void>(bot);
    queue_.clear();
    currentPass_.clear();
    growth_.clear();
    passIndex_ = 0;
}

TaskState FarmingTask::update(Bot& bot, uint64_t now) {
    if (!bot.hasWorld()) {
        return TaskState::Waiting;
    }
    if (profile_.stopWhenFull && bot.inventory().isFull()) {
        return TaskState::Completed;
    }
    if (now < nextActionAtMs_) {
        return TaskState::Waiting;
    }

    if (currentPass_.empty() || passIndex_ >= currentPass_.size()) {
        // Build a new pass: collect everything worth harvesting, then replant.
        currentPass_.clear();
        const game::Player* player = bot.localPlayer();
        if (player == nullptr) {
            return TaskState::Waiting;
        }
        const game::World& world = bot.world().world();
        // Whether a seed is available to plant at all, asked once per pass rather
        // than once per tile in it.
        const bool canPlant = isSeed(bot.items(), profile_.plantItem);
        for (int32_t dy = -profile_.searchRadius; dy <= profile_.searchRadius; ++dy) {
            for (int32_t dx = -profile_.searchRadius; dx <= profile_.searchRadius; ++dx) {
                if (!profile_.followDiagonally && dx != 0 && dy != 0) {
                    continue;
                }
                const int32_t x = player->x + dx;
                const int32_t y = player->y + dy;
                const game::Tile* tile = world.tile(x, y);
                if (tile == nullptr) {
                    continue;
                }
                const bool isTarget =
                    profile_.targetItem != 0 && tile->foreground == profile_.targetItem &&
                    growth_.cropReady(*tile, bot.items(), x, y, now);
                const bool needsPlant = profile_.replant && canPlant && canPlantAt(bot, x, y, *tile);
                if (isTarget || needsPlant) {
                    currentPass_.push_back(Target{x, y});
                }
                if (currentPass_.size() >= static_cast<size_t>(profile_.maxTargetsPerCycle) * 2) {
                    break;
                }
            }
        }
        passIndex_ = 0;
        ++stats_.cycles;
        if (currentPass_.empty()) {
            nextActionAtMs_ = now + profile_.cycleDelayMs;
            if (profile_.maxCycles != 0 && stats_.cycles >= profile_.maxCycles) {
                return TaskState::Completed;
            }
            return TaskState::Waiting;
        }
    }

    const Target target = currentPass_[passIndex_];
    const game::Tile* tile = bot.world().world().tile(target.x, target.y);
    if (tile == nullptr) {
        ++passIndex_;
        return TaskState::Waiting;
    }

    planting_ = tile->foreground == 0;
    currentItem_ = planting_ ? profile_.plantItem : profile_.targetItem;

    // The pass was built from the map, and the map moves: another player can
    // break or replace the crop before this tile's turn arrives. Acting on what
    // the pass *remembered* punches a tile that no longer holds the target, so
    // the live tile decides (auto_break re-reads the block before every action
    // for the same reason).
    if (!planting_ && profile_.targetItem != 0 && tile->foreground != profile_.targetItem) {
        ++passIndex_;
        return TaskState::Waiting;
    }
    if (plantAboveSupport_ && (planting_ ? !canPlantAt(bot, target.x, target.y, *tile)
        : !growth_.cropReady(*tile, bot.items(), target.x, target.y, now))) {
        ++passIndex_;
        return TaskState::Waiting;
    }

    const TaskState state = planting_ ? plant(bot, target, now) : collectOrHarvest(bot, target, now);
    if (isTerminal(state)) {
        ++passIndex_;
    }
    // Completing one tile is a step in a farm, not the end of the task. A
    // terminal result only ends the farm when there are no seeds or the bag is
    // full; otherwise the next tick advances to the next target.
    if (state == TaskState::Completed &&
        !(planting_ && !bot.inventory().has(profile_.plantItem)) &&
        !bot.inventory().isFull()) {
        return TaskState::Waiting;
    }
    return state;
}

bool FarmingTask::canPlantAt(const Bot& bot, int32_t x, int32_t y, const game::Tile& tile) const {
    if (tile.foreground != 0) return false;
    if (!plantAboveSupport_) return tile.background != 0;
    const auto& world = bot.world().world();
    const auto* support = world.tile(x, y + 1);
    return support != nullptr && support->foreground != 0 && !world.canTraverse(x, y, x, y + 1);
}

[[clang::annotate("obf: mba(prob=40)")]]
TaskState FarmingTask::collectOrHarvest(Bot& bot, const Target& target, uint64_t now) {
    static_cast<void>(now);
    if (bot.inventory().isFull()) {
        if (!profile_.dropCollected || profile_.dropItem == 0) {
            return TaskState::Completed;
        }
        if (bot.localPlayer() != nullptr) {
            // `pacedOut` is true for a refusal, so the old `!pacedOut(...)` test
            // counted a *successful* drop as a failure and never counted a
            // refused one -- the two cases were exactly inverted.
            const core::Status dropped = bot.drop(profile_.dropItem);
            if (!pacedOut(dropped) && !dropped.isOk()) {
                ++stats_.failed;
            }
        }
    }

    // A crop is a foreground tile. Walking onto it neither harvests nor
    // collects it; punch through the normal tile pacer and reach checks.
    bot.setActivity(ActivityState::Farming);
    core::Status status = bot.punch(target.x, target.y);
    if (pacedOut(status)) {
        // The pacer refused: nothing was sent and the target is still valid.
        return TaskState::Waiting;
    }
    if (!status.isOk()) {
        ++stats_.failed;
        LUM_DEBUG(kSubsystem, "punch at %d,%d failed: %s", target.x, target.y,
                  status.error().toString().c_str());
        return TaskState::Failed;
    }
    ++stats_.collected;
    nextActionAtMs_ = now + profile_.actionDelayMs;
    return TaskState::Completed;
}

TaskState FarmingTask::plant(Bot& bot, const Target& target, uint64_t now) {
    if (!bot.inventory().has(profile_.plantItem)) {
        return TaskState::Completed; // nothing to plant with: end the pass
    }
    if (!bot.world().isWalkable(target.x, target.y)) {
        ++passIndex_;
        return TaskState::Waiting;
    }

    bot.setActivity(ActivityState::Replanting);
    core::Status status = bot.place(target.x, target.y, profile_.plantItem);
    if (pacedOut(status)) {
        return TaskState::Waiting;
    }
    if (!status.isOk()) {
        ++stats_.failed;
        return TaskState::Failed;
    }
    ++stats_.planted;
    growth_.markPlanted(target.x, target.y, now);
    nextActionAtMs_ = now + profile_.actionDelayMs;
    return TaskState::Completed;
}

core::JsonValue FarmingTask::toJson() const {
    core::JsonValue root = profile_.toJson();
    root.set("cycles", static_cast<int64_t>(stats_.cycles));
    root.set("collected", static_cast<int64_t>(stats_.collected));
    root.set("planted", static_cast<int64_t>(stats_.planted));
    root.set("failed", static_cast<int64_t>(stats_.failed));
    root.set("current_item", static_cast<int64_t>(currentItem_));
    root.set("pass", static_cast<int64_t>(currentPass_.size()));
    root.set("index", static_cast<int64_t>(passIndex_));
    return root;
}

// ---------------------------------------------------------------------------
// WorldRotationTask
// ---------------------------------------------------------------------------

WorldRotationTask::WorldRotationTask(std::vector<std::string> worlds, uint32_t dwellMs)
    : worlds_(std::move(worlds)), dwellMs_(dwellMs == 0 ? 30000 : dwellMs) {}

core::Status WorldRotationTask::start(Bot& bot) {
    if (worlds_.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "world rotation has no worlds");
    }
    // The index is positioned on the world the bot is already heading to, and
    // nothing is sent.
    //
    // The old code sent a join for worlds_[0] unconditionally. That was wrong
    // in two ways: the bot has just launched and is already joining its
    // configured world, so this asked for a second world load on top of the
    // first; and if that configured world *was* worlds_[0] the request was a
    // no-op the server would answer with a full world load anyway.
    //
    // Positioning instead of sending means the first rotation happens one dwell
    // after the bot settles, which is what "rotate every 30s" means.
    index_ = 0;
    const std::string current = bot.world().name();
    if (!current.empty()) {
        for (size_t i = 0; i < worlds_.size(); ++i) {
            if (worlds_[i] == current) {
                index_ = i;
                break;
            }
        }
    }
    joinedAtMs_ = 0;
    return Status::ok();
}

TaskState WorldRotationTask::update(Bot& bot, uint64_t now) {
    if (joinedAtMs_ == 0) {
        joinedAtMs_ = now;
        return TaskState::Waiting;
    }
    if (now - joinedAtMs_ < dwellMs_) {
        return TaskState::Waiting;
    }

    const size_t next = (index_ + 1) % worlds_.size();
    // Through warp(), not joinWorld(): a rotation is a stream of world changes
    // and has to ride the Warp pacer clock. dwellMs_ is the *intended* spacing,
    // and dwellMs_ shorter than the pacer allows would otherwise turn into a
    // join every single tick.
    //
    // remember = false: the rotation owns this list, and writing the target into
    // the bot's saved config would make a later reconnect land on whichever
    // world happened to be visited last.
    const core::Status status = bot.warpForAutomation(worlds_[next]);

    // A paced-out warp is not a failure and the index must not move: nothing was
    // sent and the bot is still where it was, so the next tick asks for the same
    // world. Advancing here is what the old code did, and it silently skipped
    // every world that was refused.
    if (pacedOut(status)) {
        return TaskState::Waiting;
    }
    if (!status.isOk()) {
        return TaskState::Failed;
    }
    // Only now, after the request is known to be out.
    index_ = next;
    joinedAtMs_ = 0;
    return TaskState::Waiting;
}

// ---------------------------------------------------------------------------
// FarmRotationTask
// ---------------------------------------------------------------------------

RotationPlan rotationPlanFromConfig(const BotConfig& config) {
    RotationPlan plan;
    plan.farms = config.rotationWorlds;
    if (config.rotationPnbInHome) plan.homeWorld = config.rotationHomeWorld;
    plan.seedStorageWorld = config.rotationSeedStorageWorld;
    plan.blockId = config.rotationBlockId;
    plan.seedId = config.rotationSeedId;
    plan.farmSeconds = config.rotationFarmSeconds;
    plan.homeSeconds = config.rotationHomeSeconds;
    plan.seedDropAmount = config.rotationSeedDropAmount;
    plan.seedStorageThreshold = config.rotationSeedStorageThreshold;
    plan.restSeconds = config.rotationRestSeconds;
    plan.gemLimit = config.rotationGemLimit;
    plan.replant = !config.rotationIgnorePlant;
    return plan;
}

namespace {
std::string worldPart(std::string_view name) {
    const size_t door = name.find_first_of("|:");
    std::string world(name.substr(0, door));
    std::transform(world.begin(), world.end(), world.begin(), [](unsigned char ch) {
        return static_cast<char>(std::toupper(ch));
    });
    return world;
}

bool validWorldTarget(std::string_view target) {
    const auto door = target.find_first_of("|:");
    return !target.empty() && target.size() <= 32 && door != 0 &&
        (door == std::string_view::npos || (door + 1 < target.size() &&
            target.find_first_of("|:", door + 1) == std::string_view::npos)) &&
        std::all_of(target.begin(), target.end(), [](unsigned char c) { return c > 0x20 && c < 0x7F; });
}

std::vector<PathNode> spliceStances(const game::World& world, const game::Player& player) {
    const auto guard = world.readGuard();
    return Pathfinder::reachable(world, player.x, player.y, world.width() * world.height());
}
} // namespace

core::Status PlantHarvestTask::validate(const Bot& bot) const {
    if (!validWorldTarget(plan_.storage)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Enter a Storage world.");
    }
    const auto storage = worldPart(plan_.storage);
    bool hasFarm = false;
    for (const auto& target : plan_.farms) {
        if (target.empty()) continue;
        if (!validWorldTarget(target)) {
            return Error(ErrorCode::INVALID_ARGUMENT, "Enter each Farm World as WORLD or WORLD|DOORID.");
        }
        const auto farm = worldPart(target);
        if (farm == storage) {
            return Error(ErrorCode::INVALID_ARGUMENT, "A Farm World cannot also be Storage.");
        }
        hasFarm = true;
    }
    if (!hasFarm) return Error(ErrorCode::INVALID_ARGUMENT, "Enter at least one Farm World.");
    const auto* items = bot.items();
    if (plan_.splice) {
        if (plan_.seed == plan_.spliceSeed || !isSeed(items, plan_.seed) || !isSeed(items, plan_.spliceSeed)) {
            return Error(ErrorCode::INVALID_ARGUMENT, "Enter two different valid Seed IDs.");
        }
    } else if (plan_.seed <= 1 || !isSeed(items, plan_.seed) || items->find(plan_.seed - 1) == nullptr) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Enter a valid Seed ID with a matching harvest item.");
    }
    return Status::ok();
}

core::Status PlantHarvestTask::start(Bot& bot) {
    const auto status = validate(bot);
    if (!status.isOk()) return status;
    std::erase_if(plan_.farms, [](const auto& target) { return target.empty(); });
    farmIndex_ = 0;
    spliceCount_ = 0;
    crop_ = plan_.splice ? 0 : plan_.seed - 1;
    const bool needsSeeds = bot.inventoryReceived() && !bot.inventory().has(plan_.seed);
    enter(bot, plan_.splice || needsSeeds ? Phase::Storage : Phase::Farm);
    return Status::ok();
}

void PlantHarvestTask::enter(Bot& bot, Phase phase) {
    bot.stopWalk();
    phase_ = phase;
    arrived_ = false;
    warpAt_ = 0;
    phaseAt_ = 0;
    storageSeed_ = 0;
    collectAgainAt_ = 0;
    spliceTarget_.reset();
    farmer_.reset();
    collector_.reset();
}

TaskState PlantHarvestTask::fail(Bot& bot, std::string_view reason) {
    bot.log(core::LogLevel::Warn, "Plant: %.*s", static_cast<int>(reason.size()), reason.data());
    if (plan_.splice) bot.logGame("Splice: " + std::string(reason));
    return TaskState::Failed;
}

TaskState PlantHarvestTask::update(Bot& bot, uint64_t now) {
    if (!isOnline(bot.state())) return TaskState::Waiting;

    const auto& target = phase_ == Phase::Farm ? plan_.farms[farmIndex_] : plan_.storage;
    if (arrived_ && bot.worldGeneration() != worldGeneration_) {
        return fail(bot, "world changed during a run");
    }
    const bool sameWorld = bot.state() == BotState::InWorld && bot.hasWorld() &&
        worldPart(bot.world().name()) == worldPart(target);
    if (!arrived_) {
        const bool entered = warpAt_ != 0 ? bot.worldGeneration() != worldGeneration_
                                         : target.find_first_of("|:") == std::string::npos;
        if (sameWorld && entered && bot.localPlayer() != nullptr) {
            arrived_ = true;
            worldGeneration_ = bot.worldGeneration();
            phaseAt_ = now;
        } else if (warpAt_ != 0) {
            return now - warpAt_ >= 45000 ? fail(bot, "world entry timed out: " + target)
                                         : TaskState::Waiting;
        } else if (sameWorld && entered) {
            return TaskState::Waiting;
        } else if (bot.state() != BotState::EnteringWorld && bot.state() != BotState::ChangingSubserver) {
            const auto generation = bot.worldGeneration();
            std::string request = target;
            std::replace(request.begin(), request.end(), ':', '|');
            const auto status = bot.warpForAutomation(request);
            if (pacedOut(status)) return TaskState::Waiting;
            if (!status.isOk()) return fail(bot, status.error().message());
            worldGeneration_ = generation;
            warpAt_ = now;
            return TaskState::Waiting;
        } else {
            return TaskState::Waiting;
        }
    }
    if (!sameWorld) return fail(bot, "left the selected world");
    if (!bot.inventoryReceived() || bot.localPlayer() == nullptr) return TaskState::Waiting;

    if (plan_.splice) {
        return phase_ == Phase::Storage ? collectSpliceSeeds(bot, now) : splice(bot, now);
    }

    if (phase_ == Phase::Storage && bot.inventory().has(plan_.seed)) {
        enter(bot, Phase::Farm);
        return TaskState::Waiting;
    }
    if (phase_ == Phase::Storage && (bot.inventory().isFull() || now - phaseAt_ >= 30000)) {
        return fail(bot, "could not collect the selected seed in Storage");
    }
    if (phase_==Phase::Storage) {
        if(now<collectAgainAt_) return TaskState::Waiting;
        const auto result=pickupMaterials(bot,std::span{&plan_.seed,1});
        if(result.hasError()) return fail(bot,result.error().message());
        collectAgainAt_=now+(result.value()==MaterialPickup::Requested?1500:250);
        return TaskState::Waiting;
    }
    if (collector_ == nullptr) {
        CollectProfile profile;
        profile.range = bot.configSnapshot().collectRangeTiles;
        profile.collectGems = false;
        profile.collectEssences = false;
        std::vector<uint16_t> allowed{plan_.seed};
        if (phase_ == Phase::Farm) allowed.push_back(crop_);
        collector_ = std::make_unique<AutoCollectTask>(std::move(profile), std::move(allowed));
        const auto status = collector_->start(bot);
        if (!status.isOk()) return fail(bot, status.error().message());
    }
    static_cast<void>(collector_->update(bot, now));
    return phase_ == Phase::Farm ? farm(bot, now) : TaskState::Waiting;
}

TaskState PlantHarvestTask::collectSpliceSeeds(Bot& bot, uint64_t now) {
    const auto& inventory = bot.inventory();
    const uint16_t missing = !inventory.has(plan_.seed) ? plan_.seed :
        !inventory.has(plan_.spliceSeed) ? plan_.spliceSeed : 0;
    if (missing == 0) {
        splicePairLimit_ = std::min(inventory.countOf(plan_.seed), inventory.countOf(plan_.spliceSeed));
        enter(bot, Phase::Farm);
        return TaskState::Waiting;
    }
    if (storageSeed_ != missing) {
        storageSeed_ = missing;
        phaseAt_ = now;
        collectAgainAt_ = 0;
    }
    if (inventory.isFull() || now - phaseAt_ >= 60000) {
        return fail(bot, "could not collect Seed #" + std::to_string(missing) + " in Storage World");
    }
    if (bot.walking() || now < collectAgainAt_) return TaskState::Waiting;

    const auto result=pickupMaterials(bot,std::span{&missing,1});
    if(result.hasError()) return fail(bot,result.error().message());
    if(result.value()==MaterialPickup::Requested) collectAgainAt_=now+1500;
    return TaskState::Waiting;
}

TaskState PlantHarvestTask::splice(Bot& bot, uint64_t now) {
    constexpr uint64_t kConfirmMs = 6000;
    const auto& world = bot.world().world();
    if (spliceTarget_) {
        auto& target = *spliceTarget_;
        const auto tile = [&] {
            const auto guard = world.readGuard();
            return world.tileAt(target.x, target.y);
        }();
        if (target.stage == SpliceStage::SecondSent) {
            const bool newSeed = tile.foreground != 0 && tile.foreground != plan_.seed &&
                tile.foreground != plan_.spliceSeed && (tile.isSeed() || isSeed(bot.items(), tile.foreground));
            if (tile.has(game::tileFlags::kWasSpliced) || newSeed) {
                ++spliceCount_;
                spliceTarget_.reset();
                return TaskState::Waiting;
            }
        } else if (tile.foreground == plan_.seed) {
            const auto status = bot.place(target.x, target.y, plan_.spliceSeed, false);
            if (!status.isOk() && !pacedOut(status)) return fail(bot, status.error().message());
            if (status.isOk()) {
                target.stage = SpliceStage::SecondSent;
                target.deadline = now + kConfirmMs;
                return TaskState::Waiting;
            }
        }
        if (now >= target.deadline) {
            return fail(bot, target.stage == SpliceStage::FirstSent ? "first seed was not confirmed" :
                "splice was not confirmed; check whether the seed pair can be spliced");
        }
        return TaskState::Waiting;
    }

    if (spliceCount_ >= splicePairLimit_ ||
        !bot.inventory().has(plan_.seed) || !bot.inventory().has(plan_.spliceSeed)) {
        bot.logGame("Splice complete: " + std::to_string(spliceCount_) + " tile(s). A seed stack ran out.");
        return TaskState::Completed;
    }
    if (bot.walking()) return TaskState::Waiting;

    const auto* player = bot.localPlayer();
    const uint32_t userId = player->userId > 0 ? static_cast<uint32_t>(player->userId) : 0;
    constexpr std::array offsets{PathNode{-1, 0}, PathNode{1, 0}, PathNode{0, -1}, PathNode{0, 1}};
    const auto plantableNear = [&](const PathNode& stance) -> std::optional<PathNode> {
        for (const auto& offset : offsets) {
            const int32_t x = stance.x + offset.x, y = stance.y + offset.y;
            bool hasParent;
            int32_t lock;
            {
                const auto guard = world.readGuard();
                if (!world.inBounds(x, y + 1) || !world.inBounds(x, y)) continue;
                const auto& tile = world.tileAt(x, y);
                if (tile.foreground != 0 || tile.has(game::tileFlags::kWasSpliced) ||
                    world.tileAt(x, y + 1).foreground == 0 ||
                    world.canTraverse(x, y, x, y + 1)) continue;
                hasParent = tile.hasParent();
                lock = world.worldLockIndex();
            }
            if (hasParent && !world.hasLockAccess(x, y, userId)) continue;
            if (!hasParent && lock >= 0 &&
                !world.hasLockAccess(lock % world.width(), lock / world.width(), userId)) continue;
            return PathNode{x, y};
        }
        return std::nullopt;
    };
    if (const auto tile = plantableNear({player->x, player->y})) {
        const auto status = bot.place(tile->x, tile->y, plan_.seed, false);
        if (pacedOut(status)) return TaskState::Waiting;
        if (!status.isOk()) return fail(bot, status.error().message());
        spliceTarget_ = SpliceTarget{tile->x, tile->y, SpliceStage::FirstSent, now + kConfirmMs};
        return TaskState::Waiting;
    }
    for (const auto& stance : spliceStances(world, *player)) {
        if (!plantableNear(stance)) continue;
        const auto status = bot.walkPath(stance.x, stance.y);
        return status.isOk() ? TaskState::Waiting : fail(bot, status.error().message());
    }

    if (farmIndex_ + 1 == plan_.farms.size()) {
        return fail(bot, "no more reachable empty planting tiles in the selected Farm Worlds");
    }
    ++farmIndex_;
    enter(bot, Phase::Farm);
    return TaskState::Waiting;
}

TaskState PlantHarvestTask::farm(Bot& bot, uint64_t now) {
    constexpr uint64_t kFarmVisitMs = 120000;
    const bool outOfSeeds = !bot.inventory().has(plan_.seed);
    if (bot.inventory().isFull()) return fail(bot, "bag is full");
    if (now - phaseAt_ >= kFarmVisitMs && plan_.farms.size() > 1) {
        farmIndex_ = (farmIndex_ + 1) % plan_.farms.size();
        enter(bot, outOfSeeds ? Phase::Storage : Phase::Farm);
        return TaskState::Waiting;
    }
    if (outOfSeeds) {
        // Let a pickup reach the bag before leaving for Storage.
        if (now - phaseAt_ >= 3000) enter(bot, Phase::Storage);
        return TaskState::Waiting;
    }
    if (bot.walking()) return TaskState::Waiting;
    if (farmer_ == nullptr) {
        FarmProfile profile;
        profile.world = worldPart(plan_.farms[farmIndex_]);
        profile.targetItem = plan_.seed;
        profile.plantItem = plan_.seed;
        farmer_ = std::make_unique<FarmingTask>(std::move(profile), true);
        const auto status = farmer_->start(bot);
        if (!status.isOk()) return fail(bot, status.error().message());
    }
    if (farmer_->update(bot, now) == TaskState::Failed) return fail(bot, "a farm action failed");
    return TaskState::Waiting;
}

void PlantHarvestTask::stop(Bot& bot) {
    bot.stopWalk();
    farmer_.reset();
    collector_.reset();
}

core::Status FactoryTask::validate(const Bot& bot) const {
    if (!validWorldTarget(plan_.world)) return Error(ErrorCode::INVALID_ARGUMENT, "Enter a Farm world as WORLD or WORLD|DOORID (step 1)");
    if (!validWorldTarget(plan_.storage)) return Error(ErrorCode::INVALID_ARGUMENT, "Enter a Storage world as WORLD or WORLD|DOORID (step 4)");
    if (plan_.left < 0 || plan_.right < plan_.left || plan_.right > 65535 ||
        plan_.right - plan_.left >= 200 || plan_.floorY < 1 || plan_.floorY > 65535 ||
        plan_.breakX < 0 || plan_.breakX > 65535 || plan_.breakY < 0 || plan_.breakY > 65535 ||
        plan_.dropX < 0 || plan_.dropX > 65535 || plan_.dropY < 0 || plan_.dropY > 65535 ||
        plan_.grinderX < 0 || plan_.grinderX > 65535 || plan_.grinderY < 0 || plan_.grinderY > 65535) {
        return Error(ErrorCode::INVALID_ARGUMENT, "factory needs a valid row, separate PnB tile and storage");
    }
    const auto* crop = plan_.seed != 0 && bot.items() != nullptr
        ? bot.items()->find(plan_.seed - 1) : nullptr;
    if ((crop == nullptr || crop->name != "Wheat") &&
        (plan_.breakY == plan_.floorY - 1 || plan_.breakY == plan_.floorY) &&
        plan_.breakX >= plan_.left && plan_.breakX <= plan_.right) {
        return Error(ErrorCode::INVALID_ARGUMENT, "factory needs a separate PnB tile");
    }
    if (!isSeed(bot.items(), plan_.seed)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "factory needs a valid seed ID");
    }
    const auto* block = crop;
    if (block != nullptr && block->name == "Wheat") {
        const auto* flour = bot.items()->find("Flour");
        const auto* grinder = bot.items()->find("Food Grinder");
        if (flour == nullptr || grinder == nullptr || flour->id > 65535 || grinder->id > 65535) {
            return Error(ErrorCode::ITEM_NOT_FOUND, "Wheat factory requires Flour and Food Grinder in the item catalogue");
        }
    } else if (block == nullptr || block->actionType != game::itemType::kForegroundBlock) {
        return Error(ErrorCode::INVALID_ARGUMENT, "factory requires Wheat or a crop producing a placeable foreground block");
    }
    if (worldPart(plan_.world) == worldPart(plan_.storage) &&
        ((plan_.dropX >= plan_.left && plan_.dropX <= plan_.right &&
          std::abs(plan_.dropY - (plan_.floorY - 1)) <= 1) ||
         (crop->name != "Wheat" && std::abs(plan_.dropX - plan_.breakX) <= 1 &&
          std::abs(plan_.dropY - plan_.breakY) <= 1))) {
        return Error(ErrorCode::INVALID_ARGUMENT, "storage must be outside factory collection range");
    }
    if (static_cast<uint32_t>(plan_.right - plan_.left + 1) >= std::clamp(plan_.threshold, 180u, 200u)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "factory row must leave room for surplus seeds");
    }
    return Status::ok();
}

core::Status FactoryTask::start(Bot& bot) {
    const auto status = validate(bot);
    if (!status.isOk()) return status;
    block_ = plan_.seed - 1;
    flour_ = grinder_ = 0;
    if (bot.items()->find(block_)->name == "Wheat") {
        flour_ = static_cast<uint16_t>(bot.items()->find("Flour")->id);
        grinder_ = static_cast<uint16_t>(bot.items()->find("Food Grinder")->id);
    }
    plan_.threshold = std::clamp(plan_.threshold, 180u, 200u);
    activeTarget_.clear();
    arrived_ = false;
    growth_.clear();
    enter(Phase::Harvest);
    return Status::ok();
}

void FactoryTask::enter(Phase phase) {
    phase_ = phase;
    warpAt_ = 0;
    deadline_ = 0;
    pendingX_ = -1;
    pendingForeground_ = 0;
    requestedDrop_ = 0;
    collectingUid_ = 0;
    collectUntil_ = 0;
    grindSubmitted_ = false;
    breaking_ = false;
}

TaskState FactoryTask::fail(std::string_view reason) {
    LUM_WARN(kSubsystem, "factory paused: %.*s", static_cast<int>(reason.size()), reason.data());
    return TaskState::Failed;
}

TaskState FactoryTask::step(const core::Status& status) {
    if (status.isOk() || pacedOut(status)) return TaskState::Waiting;
    return fail(status.error().message());
}

TaskState FactoryTask::update(Bot& bot, uint64_t now) {
    if (!isOnline(bot.state())) {
        enter(Phase::Harvest);
        growth_.clear();
        return TaskState::Waiting;
    }
    const std::string& target = phase_ == Phase::Store ? plan_.storage : plan_.world;
    if (target != activeTarget_) {
        activeTarget_ = target;
        arrived_ = false;
        warpAt_ = 0;
    }
    const bool sameWorld = bot.state() == BotState::InWorld && bot.hasWorld() &&
        worldPart(bot.world().name()) == worldPart(target);
    if (arrived_ && (!sameWorld || worldGeneration_ != bot.worldGeneration())) {
        return fail("world changed during factory work; start a new run");
    }
    if (!arrived_ && sameWorld && (warpAt_ != 0 ? bot.worldGeneration() != worldGeneration_
                                  : target.find_first_of("|:") == std::string::npos)) {
        arrived_ = true;
        worldGeneration_ = bot.worldGeneration();
        warpAt_ = 0;
    }
    if (!arrived_) {
        if (warpAt_ != 0) {
            return now - warpAt_ > 45000 ? fail("world entry timed out") : TaskState::Waiting;
        }
        if (bot.state() == BotState::EnteringWorld || bot.state() == BotState::ChangingSubserver) return TaskState::Waiting;
        std::string request = target;
        std::replace(request.begin(), request.end(), ':', '|');
        const auto generation = bot.worldGeneration();
        const auto status = bot.warpForAutomation(request);
        if (status.isOk()) { warpAt_ = now; worldGeneration_ = generation; }
        return step(status);
    }
    warpAt_ = 0;
    if (!bot.inventoryReceived() || bot.localPlayer() == nullptr) return TaskState::Waiting;
    if (phase_ == Phase::Store) {
        if (plan_.dropX >= bot.world().width() || plan_.dropY >= bot.world().height())
            return fail("storage drop coordinates are outside this world");
    } else if (plan_.right >= bot.world().width() || plan_.floorY >= bot.world().height() ||
               (flour_ == 0 && (plan_.breakX >= bot.world().width() || plan_.breakY >= bot.world().height()))) {
        return fail("factory row or PnB coordinates are outside this world");
    }

    const uint32_t seeds = bot.inventory().countOf(plan_.seed);
    const auto reserve = static_cast<uint32_t>(plan_.right - plan_.left + 1);
    if (phase_ == Phase::Store) {
        if (requestedDrop_ != 0) {
            // `beforeDrop_ - requestedDrop_` is unsigned: the guard keeps a
            // shorter-than-expected bag from wrapping to a huge number and
            // reading as "confirmed" for the rest of the session.
            const uint32_t have = bot.inventory().countOf(dropItem_);
            if (beforeDrop_ >= requestedDrop_ && have == beforeDrop_ - requestedDrop_) {
                requestedDrop_ = 0;
                deadline_ = 0;
            } else if (now >= deadline_) {
                return fail("storage drop was not confirmed");
            }
            return TaskState::Waiting;
        }
        const uint32_t flour = flour_ != 0 ? bot.inventory().countOf(flour_) : 0;
        if (seeds <= reserve && flour == 0) {
            enter(Phase::Harvest);
            return TaskState::Waiting;
        }
        const auto* player = bot.localPlayer();
        if (player == nullptr) return TaskState::Waiting;
        if (player->x != plan_.dropX || player->y != plan_.dropY) {
            if (deadline_ == 0) deadline_ = now + 30000;
            if (now >= deadline_) {
                bot.stopWalk();
                return fail("storage tile could not be reached");
            }
            if (bot.walking()) return TaskState::Waiting;
            return step(bot.walkPath(plan_.dropX, plan_.dropY));
        }
        dropItem_ = seeds > reserve ? plan_.seed : flour_;
        const uint32_t amount = seeds > reserve ? seeds - reserve : flour;
        const uint32_t before = bot.inventory().countOf(dropItem_);
        const auto status = bot.drop(dropItem_, amount);
        if (status.isOk()) {
            beforeDrop_ = before;
            requestedDrop_ = amount;
            deadline_ = now + 10000;
        }
        return step(status);
    }

    if (phase_ == Phase::Grind) return grindWheat(bot, now);

    const int32_t y = plan_.floorY - 1;
    int32_t selected = -1;
    bool growing = false;
    uint16_t breakTile = 0;
    {
        const auto lock = bot.world().world().readGuard();
        const auto* pnb = bot.world().world().tile(plan_.breakX, plan_.breakY);
        if (flour_ == 0) {
            if (pnb == nullptr || (pnb->foreground != 0 && pnb->foreground != block_)) {
                return fail("PnB tile must be empty or contain the selected crop block");
            }
            breakTile = pnb->foreground;
        }
        for (int32_t x = plan_.left; x <= plan_.right; ++x) {
            const auto* floor = bot.world().world().tile(x, plan_.floorY);
            const auto* crop = bot.world().world().tile(x, y);
            const auto* floorItem = floor != nullptr ? bot.items()->find(floor->foreground) : nullptr;
            if (floorItem == nullptr || floorItem->name != "Dirt" || crop == nullptr ||
                (crop->foreground != 0 && crop->foreground != plan_.seed)) {
                return fail("row requires dirt and room for the selected seed");
            }
            if (x == pendingX_) pendingForeground_ = crop->foreground;
            if (crop->foreground == 0) {
                if (phase_ == Phase::Plant && selected < 0) selected = x;
            } else {
                if (phase_ == Phase::Harvest) {
                    const bool ready = growth_.cropReady(*crop, bot.items(), x, y, now);
                    growing |= !ready;
                    if (ready && selected < 0) selected = x;
                }
            }
        }
    }

    if (pendingX_ >= 0) {
        const uint16_t expected = phase_ == Phase::Plant ? plan_.seed : 0;
        if (pendingForeground_ == expected) {
            if (phase_ == Phase::Plant) growth_.markPlanted(pendingX_, y, now);
            pendingX_ = -1;
            deadline_ = 0;
            return TaskState::Waiting;
        }
        if (now >= deadline_) return fail("row update was not confirmed");
        return TaskState::Waiting;
    }

    if (phase_ == Phase::Harvest || phase_ == Phase::Break) {
        const auto autoFarm = bot.autoFarmSettings();
        for (const auto& item : bot.world().world().droppedItems()) {
            const bool currency =
                isCurrencyDrop(item.itemId, !autoFarm.ignoreGems, !autoFarm.ignoreEssences);
            if (item.itemId != block_ && item.itemId != plan_.seed && !currency) {
                continue;
            }
            const bool onRow = item.tileX() >= plan_.left && item.tileX() <= plan_.right &&
                               std::abs(item.tileY() - y) <= 1;
            const bool byBreakTile = flour_ == 0 && std::abs(item.tileX() - plan_.breakX) <= 1 &&
                                     std::abs(item.tileY() - plan_.breakY) <= 1;
            if (!onRow && !byBreakTile) continue;
            if (collectUntil_ == 0 || collectingUid_ != item.uid) {
                collectingUid_ = item.uid;
                collectUntil_ = now + 15000;
            } else if (now >= collectUntil_) {
                bot.stopWalk();
                return fail("pickup was not confirmed");
            }
            const auto* player = bot.localPlayer();
            if (player == nullptr) return TaskState::Waiting;
            const bool nearby = std::abs(player->x - item.tileX()) <= 2 &&
                                std::abs(player->y - item.tileY()) <= 2;
            if (nearby) {
                const auto status = bot.collectObject(item.x, item.y, item.uid);
                if (status.isOk() || pacedOut(status)) return TaskState::Waiting;
                return fail(status.error().message());
            }
            if (bot.walking()) return TaskState::Waiting;
            return step(bot.walkPath(item.tileX(), item.tileY()));
        }
    }

    if (phase_ == Phase::Break) {
        if (breakTile != 0) {
            if (!breaking_) deadline_ = now + 20000;
            if (now >= deadline_) return fail("PnB block did not break");
            breaking_ = true;
            return step(bot.punch(plan_.breakX, plan_.breakY));
        }
        if (breaking_) {
            breaking_ = false;
            deadline_ = 0;
        } else if (deadline_ != 0) {
            return now >= deadline_ ? fail("PnB placement was not confirmed") : TaskState::Waiting;
        }
        if (bot.inventory().countOf(block_) == 0) {
            enter(Phase::Plant);
            return TaskState::Waiting;
        }
        const auto status = bot.place(plan_.breakX, plan_.breakY, block_);
        if (status.isOk()) deadline_ = now + 8000;
        return step(status);
    }

    if (selected >= 0) {
        if (phase_ == Phase::Plant && seeds == 0) return fail("not enough seeds to replant the row");
        const auto status = phase_ == Phase::Plant ? bot.place(selected, y, plan_.seed)
                                                  : bot.punch(selected, y);
        if (status.isOk()) {
            pendingX_ = selected;
            deadline_ = now + 8000;
        }
        return step(status);
    }
    if (phase_ == Phase::Harvest) {
        if (!growing) enter(flour_ != 0 ? Phase::Plant : Phase::Break);
    } else {
        if (flour_ != 0) enter(Phase::Grind);
        else enter(seeds >= plan_.threshold && seeds > reserve ? Phase::Store : Phase::Harvest);
    }
    return TaskState::Waiting;
}

TaskState FactoryTask::grindWheat(Bot& bot, uint64_t now) {
    const uint32_t wheat = bot.inventory().countOf(block_);
    const uint32_t flour = bot.inventory().countOf(flour_);
    if (grindSubmitted_) {
        if (wheat <= wheatBefore_ - 50 && flour > flourBefore_) {
            grindSubmitted_ = false;
            deadline_ = 0;
        } else if (now >= deadline_) {
            return fail("Wheat grind was not confirmed");
        }
        return TaskState::Waiting;
    }
    if (wheat < 50) {
        const auto seeds = bot.inventory().countOf(plan_.seed);
        enter(seeds >= plan_.threshold || flour > 0 ? Phase::Store : Phase::Harvest);
        return TaskState::Waiting;
    }
    if (deadline_ == 0) {
        {
            const auto lock = bot.world().world().readGuard();
            const auto* tile = bot.world().world().tile(plan_.grinderX, plan_.grinderY);
            if (tile == nullptr || tile->foreground != grinder_) return fail("Food Grinder tile not found");
        }
        grinderDialog_ = bot.lastDialog().sequence;
        const auto status = bot.place(plan_.grinderX, plan_.grinderY, block_);
        if (status.isOk()) deadline_ = now + 10000;
        return step(status);
    }
    if (now >= deadline_) return fail("Food Grinder dialog did not arrive");
    const auto dialog = bot.lastDialog();
    if (dialog.sequence == grinderDialog_ || dialog.name != "grinder") return TaskState::Waiting;
    const std::string x = std::to_string(plan_.grinderX);
    const std::string y = std::to_string(plan_.grinderY);
    const std::string item = std::to_string(block_);
    const auto hasValue = [&](const std::string& name, const std::string& value) {
        return std::find(dialog.embedded.begin(), dialog.embedded.end(), std::pair{name, value}) !=
               dialog.embedded.end();
    };
    if (!hasValue("x", x) || !hasValue("y", y) || !hasValue("itemID", item) ||
        std::none_of(dialog.inputs.begin(), dialog.inputs.end(),
                     [](const auto& input) { return input.callback == "amount"; })) {
        return fail("Food Grinder dialog did not match Wheat and the preset");
    }
    const auto status = bot.dialogReturn("grinder", "x|" + x + "\ny|" + y +
                                                    "\nitemID|" + item + "\namount|1\n");
    if (status.isOk()) {
        wheatBefore_ = wheat;
        flourBefore_ = flour;
        grindSubmitted_ = true;
        deadline_ = now + 10000;
    }
    return step(status);
}

void FactoryTask::stop(Bot& bot) {
    bot.stopWalk();
}
core::Status FarmRotationTask::start(Bot& bot) {
    if (plan_.farms.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "rotation needs at least one farm world");
    }
    for (const std::string& world : plan_.farms) {
        if (!validWorldTarget(world)) {
            return Error(ErrorCode::INVALID_ARGUMENT, "Enter farm worlds as WORLD or WORLD|DOORID");
        }
    }
    if ((!plan_.homeWorld.empty() && !validWorldTarget(plan_.homeWorld)) ||
        (!plan_.seedStorageWorld.empty() && !validWorldTarget(plan_.seedStorageWorld))) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Enter Home and Storage as WORLD or WORLD|DOORID");
    }
    const game::ItemDefinition* seed = bot.items() != nullptr ? bot.items()->find(plan_.seedId) : nullptr;
    if (seed == nullptr || !seed->isSeedItem()) {
        return Error(ErrorCode::INVALID_ARGUMENT, "rotation needs a valid seed item ID");
    }
    if (!plan_.homeWorld.empty()) {
        const auto* block = bot.items()->find(plan_.blockId);
        if (block == nullptr || block->actionType != game::itemType::kForegroundBlock ||
            plan_.blockId + 1 != plan_.seedId) {
            return Error(ErrorCode::INVALID_ARGUMENT, "Home PnB needs the foreground block matching the selected seed");
        }
    }
    plan_.farmSeconds = std::clamp(plan_.farmSeconds, 30u, 3600u);
    plan_.homeSeconds = std::clamp(plan_.homeSeconds, 10u, 3600u);
    plan_.seedDropAmount = std::clamp(plan_.seedDropAmount, 1u, 200u);
    plan_.seedStorageThreshold = std::min(plan_.seedStorageThreshold, 200u);
    plan_.restSeconds = std::min(plan_.restSeconds, 3600u);
    farmIndex_ = 0;
    restUntilMs_ = 0;
    enter(Phase::Farm, 0);
    LUM_INFO(kSubsystem, "%s started farm rotation across %llu world(s)", bot.name().c_str(),
             static_cast<unsigned long long>(plan_.farms.size()));
    return Status::ok();
}

void FarmRotationTask::enter(Phase phase, uint64_t) {
    phase_ = phase;
    phaseAtMs_ = 0;
    warpRequestedAtMs_ = 0;
    warpFailed_ = false;
    arrived_ = false;
    dropRequested_ = false;
    worker_.reset();
    collector_.reset();
}

void FarmRotationTask::nextFarm(uint64_t now) {
    farmIndex_ = (farmIndex_ + 1) % plan_.farms.size();
    if (plan_.restSeconds > 0) {
        restUntilMs_ = now + static_cast<uint64_t>(plan_.restSeconds) * 1000;
        enter(Phase::Rest, now);
    } else {
        enter(Phase::Farm, now);
    }
}

uint32_t FarmRotationTask::seedCount(const Bot& bot) const {
    for (const game::Inventory::Entry& entry : bot.inventory().entries()) {
        if (entry.id == plan_.seedId) return entry.count;
    }
    return 0;
}

bool FarmRotationTask::worldReady(Bot& bot, std::string_view target, uint64_t now) {
    const bool sameWorld = bot.state() == BotState::InWorld && bot.hasWorld() &&
        worldPart(bot.world().name()) == worldPart(target);
    if (arrived_) {
        if (!sameWorld || worldGeneration_ != bot.worldGeneration()) warpFailed_ = true;
        return !warpFailed_;
    }
    if (sameWorld && (warpRequestedAtMs_ != 0 ? bot.worldGeneration() != worldGeneration_
                    : target.find_first_of("|:") == std::string_view::npos)) {
        warpRequestedAtMs_ = 0;
        worldGeneration_ = bot.worldGeneration();
        arrived_ = true;
        return true;
    }
    if (warpRequestedAtMs_ != 0) {
        if (now - warpRequestedAtMs_ > 45000) warpFailed_ = true;
        return false;
    }
    if (bot.state() == BotState::EnteringWorld || bot.state() == BotState::ChangingSubserver) return false;
    std::string request(target);
    std::replace(request.begin(), request.end(), ':', '|');
    const auto generation = bot.worldGeneration();
    const core::Status sent = bot.warpForAutomation(request);
    if (pacedOut(sent)) return false;
    if (!sent.isOk()) {
        LUM_WARN(kSubsystem, "rotation warp to %s failed: %s", std::string(target).c_str(),
                 sent.error().toString().c_str());
        warpFailed_ = true;
        return false;
    }
    warpRequestedAtMs_ = now;
    worldGeneration_ = generation;
    return false;
}

TaskState FarmRotationTask::update(Bot& bot, uint64_t now) {
    if (!isOnline(bot.state())) return TaskState::Waiting;
    if (plan_.gemLimit > 0 && bot.gems() >= plan_.gemLimit) {
        LUM_INFO(kSubsystem, "%s reached the rotation gem limit", bot.name().c_str());
        return TaskState::Completed;
    }
    if (phase_ == Phase::Rest) {
        if (now < restUntilMs_) return TaskState::Waiting;
        enter(Phase::Farm, now);
    }
    const std::string& target = phase_ == Phase::Farm ? plan_.farms[farmIndex_]
        : phase_ == Phase::Home ? plan_.homeWorld : plan_.seedStorageWorld;
    if (!worldReady(bot, target, now)) {
        return warpFailed_ ? TaskState::Failed : TaskState::Waiting;
    }
    if (phaseAtMs_ == 0) phaseAtMs_ = now;

    if (phase_ == Phase::SeedStorage) {
        if (!bot.inventoryReceived() || bot.localPlayer() == nullptr) return TaskState::Waiting;
        const uint32_t count = seedCount(bot);
        if (count <= plan_.seedDropAmount) {
            if (!plan_.homeWorld.empty() && plan_.blockId != 0 &&
                bot.inventory().has(plan_.blockId)) enter(Phase::Home, now);
            else nextFarm(now);
            return TaskState::Waiting;
        }
        if (dropRequested_ && now - dropRequestedAtMs_ >= 10000) {
            LUM_WARN(kSubsystem, "rotation storage drop was not fully confirmed");
            return TaskState::Failed;
        }
        if (!dropRequested_) {
            // Keep a reserve for planting in the next farm world.
            const core::Status dropped = bot.drop(plan_.seedId, count - plan_.seedDropAmount);
            if (pacedOut(dropped)) return TaskState::Waiting;
            if (!dropped.isOk()) return TaskState::Failed;
            seedsBeforeDrop_ = count;
            dropRequestedAtMs_ = now;
            dropRequested_ = true;
        }
        return TaskState::Waiting;
    }

    if (worker_ == nullptr) {
        if (phase_ == Phase::Farm) {
            FarmProfile profile;
            profile.name = "rotation";
            profile.world = worldPart(target);
            profile.targetItem = plan_.seedId;
            profile.plantItem = plan_.seedId;
            profile.replant = plan_.replant;
            profile.stopWhenFull = true;
            worker_ = std::make_unique<FarmingTask>(std::move(profile));
            CollectProfile collect;
            collect.range = bot.config().collectRangeTiles;
            collect.collectGems = !bot.config().autoFarm.ignoreGems;
            collect.collectEssences = !bot.config().autoFarm.ignoreEssences;
            collect.blacklist = bot.config().autoFarm.itemBlacklist;
            collector_ = std::make_unique<AutoCollectTask>(std::move(collect));
            if (!collector_->start(bot).isOk()) collector_.reset();
        } else {
            // With nothing picked, the three tiles directly above the bot are
            // the default: over the 5x5 grid that is row 1, bits 6, 7 and 8.
            constexpr uint32_t kDefaultMask = (1u << 6) | (1u << 7) | (1u << 8);
            const uint32_t mask = bot.config().placeBreakMask != 0 ? bot.config().placeBreakMask
                                                                 : kDefaultMask;
            worker_ = std::make_unique<PlaceBreakTask>(plan_.blockId, mask, 0, 0);
        }
        const core::Status started = worker_->start(bot);
        if (!started.isOk()) {
            LUM_WARN(kSubsystem, "rotation phase could not start: %s", started.error().toString().c_str());
            return TaskState::Failed;
        }
    }

    const TaskState step = worker_->update(bot, now);
    if (collector_ != nullptr && bot.config().autoFarm.autoCollect && !bot.hasBackgroundCollector()) {
        static_cast<void>(collector_->update(bot, now));
    }
    if (step == TaskState::Failed) return TaskState::Failed;
    const uint64_t duration = static_cast<uint64_t>(phase_ == Phase::Farm
        ? plan_.farmSeconds : plan_.homeSeconds) * 1000u;
    if (step != TaskState::Completed && now - phaseAtMs_ < duration) return TaskState::Waiting;

    worker_->stop(bot);
    if (collector_ != nullptr) collector_->stop(bot);
    if (phase_ == Phase::Home) {
        nextFarm(now);
    } else if (!plan_.seedStorageWorld.empty() &&
               seedCount(bot) >= std::max(plan_.seedDropAmount + 1, plan_.seedStorageThreshold)) {
        enter(Phase::SeedStorage, now);
    } else if (!plan_.homeWorld.empty() && plan_.blockId != 0 &&
               bot.inventory().has(plan_.blockId)) {
        enter(Phase::Home, now);
    } else {
        nextFarm(now);
    }
    return TaskState::Waiting;
}

void FarmRotationTask::stop(Bot& bot) {
    if (worker_ != nullptr) worker_->stop(bot);
    if (collector_ != nullptr) collector_->stop(bot);
    worker_.reset();
    collector_.reset();
}

core::JsonValue FarmRotationTask::toJson() const {
    core::JsonValue state = core::JsonValue::object();
    switch (phase_) {
    case Phase::Farm: state.set("phase", "farm"); break;
    case Phase::Home: state.set("phase", "home"); break;
    case Phase::SeedStorage: state.set("phase", "storage"); break;
    case Phase::Rest: state.set("phase", "rest"); break;
    }
    state.set("farm_index", static_cast<int64_t>(farmIndex_));
    state.set("farm_count", static_cast<int64_t>(plan_.farms.size()));
    return state;
}

// ---------------------------------------------------------------------------
// ReplantTask
// ---------------------------------------------------------------------------

ReplantTask::ReplantTask(uint16_t plantItem, int32_t radius, uint32_t actionDelayMs)
    : plantItem_(plantItem),
      // Radius 1 is a 3x3 square around the bot and is the ceiling on purpose:
      // the loop below is a *square* (-r..+r), so radius 2 is already 5x5 and
      // radius 6 (what the panel used to pass) was a 13x13 sweep. A bot that
      // sweeps that far replants tiles it is not standing on and burns actions
      // the pacer then refuses. Clamping here rather than at the call site means
      // no caller can reintroduce the wide sweep.
      radius_(std::clamp(radius, 0, 1)),
      actionDelayMs_(actionDelayMs == 0 ? 110 : actionDelayMs) {}

core::Status ReplantTask::start(Bot& bot) {
    tiles_.clear();
    index_ = 0;
    planted_ = 0;
    // A tile is planted, not built: the seed goes into the ground and grows back
    // into what is being farmed. A block id here would be placed once and never
    // harvested, so the task would look like it worked while farming nothing --
    // which is exactly what the panel used to do with item 16 (Grass).
    if (!isSeed(bot.items(), plantItem_)) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "replant plants seeds only; item " + std::to_string(plantItem_) +
                         " is not a seed")
            .with("item", std::to_string(plantItem_));
    }
    if (!bot.hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "replant needs a loaded world");
    }
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "replant needs a local player");
    }
    const game::World& world = bot.world().world();
    for (int32_t dy = -radius_; dy <= radius_; ++dy) {
        for (int32_t dx = -radius_; dx <= radius_; ++dx) {
            const int32_t x = player->x + dx;
            const int32_t y = player->y + dy;
            const game::Tile* tile = world.tile(x, y);
            if (tile != nullptr && tile->foreground == 0 && tile->background != 0 &&
                world.isWalkable(x, y)) {
                tiles_.emplace_back(x, y);
            }
        }
    }
    return Status::ok();
}

TaskState ReplantTask::update(Bot& bot, uint64_t now) {
    if (index_ >= tiles_.size()) {
        return TaskState::Completed;
    }
    if (now < nextActionAtMs_) {
        return TaskState::Waiting;
    }
    if (!bot.inventory().has(plantItem_)) {
        return TaskState::Completed;
    }
    // index_ only advances once the action actually went out. A paced-out place
    // leaves the tile in front of the cursor so the next tick retries the same
    // tile instead of silently skipping it.
    const auto [x, y] = tiles_[index_];
    // Somebody filled this tile since start(): placing now would replace their
    // block, which is the case auto_break refuses before every place.
    if (const game::Tile* live = bot.world().world().tile(x, y);
        live == nullptr || live->foreground != 0) {
        ++index_;
        return TaskState::Waiting;
    }
    bot.setActivity(ActivityState::Replanting);
    const core::Status status = bot.place(x, y, plantItem_);
    if (pacedOut(status)) {
        nextActionAtMs_ = now + actionDelayMs_;
        return TaskState::Waiting;
    }
    ++index_;
    if (!status.isOk()) {
        return TaskState::Failed;
    }
    ++planted_;
    nextActionAtMs_ = now + actionDelayMs_;
    return TaskState::Waiting;
}

// ---------------------------------------------------------------------------
// WaitTask
// ---------------------------------------------------------------------------

core::Status WaitTask::start(Bot& bot) {
    static_cast<void>(bot);
    startedAtMs_ = 0;
    return Status::ok();
}

TaskState WaitTask::update(Bot& bot, uint64_t now) {
    static_cast<void>(bot);
    if (startedAtMs_ == 0) {
        startedAtMs_ = now;
        return TaskState::Waiting;
    }
    return (now - startedAtMs_ >= durationMs_) ? TaskState::Completed : TaskState::Waiting;
}

} // namespace zephyr::bot
