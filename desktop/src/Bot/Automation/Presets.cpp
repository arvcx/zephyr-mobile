#include "Bot/Automation/Presets.hpp"

#include <algorithm>
#include "Game/Text/ColorCodes.hpp"
#include <cmath>
#include <cctype>
#include <random>
#include <span>

#include "Bot/Bot.hpp"
#include "Bot/Automation/AutoBuyWlTask.hpp"
#include "Bot/Automation/PlaceBreakTask.hpp"
#include "Bot/Automation/DirtFarmTask.hpp"
#include "Bot/Automation/AutoClearWorldTask.hpp"
#include "Bot/Automation/WorldSetupTask.hpp"
#include "Bot/Farming/FarmingEngine.hpp"
#include "Bot/Farming/NoTileFarming.hpp"
#include "Core/Logger.hpp"
#include "Game/Inventory/Inventory.hpp"
#include "Game/Items/ClothingSlot.hpp"
#include "Game/Items/FishingItems.hpp"
#include "Game/World/World.hpp"

namespace zephyr::bot {

using core::Error;
using core::ErrorCode;
using core::Result;

constexpr const char* kSubsystem = "bot.presets";

namespace {

/// Gems and essences. Gems are a currency, so they are worth picking up even
/// with a full bag; essences are a prestige item with the same property.
constexpr uint16_t kGemItemId = 112;

bool isEssence(uint16_t itemId) {
    return itemId == 5024 || itemId == 5026 || itemId == 5028 || itemId == 5030;
}

constexpr std::string_view kMaladyWords[] = {
    "apple", "bright", "candle", "dream", "eager", "forest", "gentle", "harbor",
    "island", "jungle", "kindness", "lantern", "meadow", "nectar", "ocean", "puzzle",
    "quiet", "river", "sunshine", "travel", "umbrella", "valley", "window", "yellow"};

/// Chebyshev distance in tiles: max(|dx|, |dy|). This is the metric the game's
/// own collect loop uses (Mori core.rs:2210 checks dx/dy absolutely, which is
/// max(|dx|,|dy|) in absolute-value form), so a drop on the ring the UI draws
/// is exactly the drop this accepts. A squared-Euclidean check (the old shape)
/// lit a round ring whose corners were outside, and that disagreement between
/// the picture and the behaviour is what this swap removes.
int32_t tileChebyshev(int32_t ax, int32_t ay, int32_t bx, int32_t by) {
    const int64_t dx = std::abs(static_cast<int64_t>(ax) - bx);
    const int64_t dy = std::abs(static_cast<int64_t>(ay) - by);
    return static_cast<int32_t>(std::max(dx, dy));
}

/// Read the same collection settings for the standalone loop and farm presets.
CollectProfile collectProfileFrom(const Bot& bot) {
    CollectProfile profile;
    profile.range = bot.collectRangeTiles();
    const auto autoFarm = bot.autoFarmSettings();
    profile.collectGems = !autoFarm.ignoreGems;
    profile.collectEssences = !autoFarm.ignoreEssences;
    profile.blacklist = autoFarm.itemBlacklist;
    return profile;
}

} // namespace


// ---------------------------------------------------------------------------
// CollectProfile
// ---------------------------------------------------------------------------

core::JsonValue CollectProfile::toJson() const {
    core::JsonValue root = core::JsonValue::object();
    root.set("name", name);
    root.set("world", world);
    root.set("range", static_cast<int64_t>(range));
    root.set("action_delay_ms", static_cast<int64_t>(actionDelayMs));
    root.set("max_per_tick", static_cast<int64_t>(maxPerTick));
    root.set("cycle_delay_ms", static_cast<int64_t>(cycleDelayMs));
    root.set("collect_gems", collectGems);
    root.set("collect_essences", collectEssences);
    root.set("stop_when_full", stopWhenFull);
    core::JsonValue items = core::JsonValue::array();
    for (const uint16_t id : blacklist) {
        items.push(static_cast<int64_t>(id));
    }
    root.set("blacklist", std::move(items));
    return root;
}

Result<CollectProfile> CollectProfile::fromJson(const core::JsonValue& value) {
    CollectProfile profile;
    profile.name = value.getString("name", profile.name);
    profile.world = value.getString("world", profile.world);
    // range is clamped, not trusted: it reaches the collect loop's tile
    // comparison, and a config file edited by hand is an untrusted input.
    const int64_t range = value.getInt("range", profile.range);
    profile.range = static_cast<int32_t>(std::clamp<int64_t>(range, 1, BotConfig::kMaxCollectRangeTiles));
    profile.actionDelayMs =
        static_cast<uint32_t>(std::max<int64_t>(0, value.getInt("action_delay_ms", profile.actionDelayMs)));
    profile.maxPerTick =
        static_cast<uint32_t>(std::clamp<int64_t>(value.getInt("max_per_tick", profile.maxPerTick), 1, 64));
    profile.cycleDelayMs = static_cast<uint32_t>(
        std::max<int64_t>(0, value.getInt("cycle_delay_ms", profile.cycleDelayMs)));
    profile.collectGems = value.getBool("collect_gems", profile.collectGems);
    profile.collectEssences = value.getBool("collect_essences", profile.collectEssences);
    profile.stopWhenFull = value.getBool("stop_when_full", profile.stopWhenFull);
    profile.blacklist.clear();
    if (const core::JsonValue& items = value["blacklist"]; items.isArray()) {
        for (const core::JsonValue& entry : items.asArray()) {
            profile.blacklist.push_back(static_cast<uint16_t>(std::max<int64_t>(0, entry.asInt())));
        }
    }
    return profile;
}

// ---------------------------------------------------------------------------
// AutoCollectTask
// ---------------------------------------------------------------------------

core::Status AutoCollectTask::start(Bot& bot) {
    // No world means there is nothing to collect and no way to know what is in
    // range. Same rule as NoTileFarmingTask: say so rather than sit in the queue
    // reporting success.
    if (!bot.hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "auto-collect needs a world");
    }
    if (!profile_.world.empty() && bot.world().name() != profile_.world) {
        // Not an error: collecting what is under the bot is always correct, and
        // the profile's world is a preference rather than a requirement.
        LUM_DEBUG(kSubsystem, "auto-collect: bot is in %s, profile wants %s",
                  bot.world().name().c_str(), profile_.world.c_str());
    }
    retries_.clear();
    stats_ = CollectStats{};
    return Status::ok();
}

bool AutoCollectTask::filtered(const game::DroppedItem& item) const {
    if (item.uid == 0) {
        return true;
    }
    if (!allowedItems_.empty() && std::find(allowedItems_.begin(), allowedItems_.end(),
                                           item.itemId) == allowedItems_.end()) {
        return true;
    }
    if (std::find(profile_.blacklist.begin(), profile_.blacklist.end(), item.itemId) !=
        profile_.blacklist.end()) {
        return true;
    }
    const bool currency = item.itemId == kGemItemId || isEssence(item.itemId);
    if (currency) {
        if (item.itemId == kGemItemId && !profile_.collectGems) {
            return true;
        }
        if (isEssence(item.itemId) && !profile_.collectEssences) {
            return true;
        }
        // A gem and an essence are always collectable; the bag's slot count does
        // not apply to a currency.
        return false;
    }
    return false;
}

bool AutoCollectTask::collect(Bot& bot, const game::DroppedItem& item, uint64_t now) {
    ++stats_.attempted;
    const core::Status status = bot.collectObject(item.x, item.y, item.uid);
    if (pacedOut(status)) {
        // Nothing was sent, so this object stays collectable on the next tick.
        --stats_.attempted;
        return false;
    }
    const auto retryDelay = status.isOk() ? std::max(1000u, profile_.cycleDelayMs) : profile_.cycleDelayMs;
    retries_[item.uid] = now + retryDelay;
    if (!status.isOk()) {
        LUM_DEBUG(kSubsystem, "auto-collect: %s (uid %u)", status.error().toString().c_str(),
                  item.uid);
        return true;
    }
    ++stats_.collected;
    return true;
}

TaskState AutoCollectTask::update(Bot& bot, uint64_t now) {
    return updateStanding(bot, now, CollectCleanup::None);
}

TaskState AutoCollectTask::updateStanding(Bot& bot, uint64_t now, CollectCleanup cleanup) {
    if (!bot.hasWorld()) return TaskState::Waiting;
    if (followBotSettings_) {
        auto live = collectProfileFrom(bot);
        profile_.range = live.range;
        profile_.collectGems = live.collectGems;
        profile_.collectEssences = live.collectEssences;
        profile_.blacklist = std::move(live.blacklist);
    }
    ++stats_.ticks;
    const game::Player* player = bot.localPlayer();
    if (player == nullptr) return TaskState::Waiting;

    std::erase_if(retries_, [now](const auto& entry) { return entry.second <= now; });
    const bool bagFull = bot.inventory().isFull();
    const bool keepSetupSuppliesOnGround = bot.worldSetupSupplyFilter();
    constexpr uint32_t stackLimit = 200;
    constexpr uint16_t clearWaste[] = {14, 15, 2, 3}; // Cave Background, Dirt, and their seeds
    constexpr uint16_t farmWaste[] = {14, 15}; // Dirt Farm needs Dirt and Dirt Seed.
    const bool cleanupEnabled = cleanup != CollectCleanup::None && !keepSetupSuppliesOnGround;
    const auto wasteItems = cleanup == CollectCleanup::DirtFarm ?
        std::span<const uint16_t>(farmWaste) : std::span<const uint16_t>(clearWaste);
    const auto& world = bot.world().world();
    const auto drops = world.droppedItems();
    uint32_t sent = 0;
    bool found = false;
    for (const auto& item : drops) {
        const bool currency = item.itemId == kGemItemId || isEssence(item.itemId);
        if (filtered(item) || bot.isProtectedDrop(item) || (keepSetupSuppliesOnGround &&
            (item.itemId == kSetupSmallLock || item.itemId == kSetupSignalJammer))) {
            ++stats_.skipped;
            continue;
        }
        const int32_t distance = tileChebyshev(player->x, player->y, item.tileX(), item.tileY());
        if (distance > profile_.range) continue;
        if (!currency && (bagFull || cleanupEnabled)) {
            const uint32_t held = bot.inventory().countOf(item.itemId);
            const bool blocked = cleanupEnabled ?
                held >= stackLimit || (bagFull && held == 0) : bagFull;
            if (blocked) {
                if (cleanupEnabled && bot.inventoryReceived() && now >= trashRetryAt_) {
                    for (const auto waste : wasteItems) {
                        if (held >= stackLimit && waste != item.itemId) continue;
                        const uint32_t count = bot.inventory().countOf(waste);
                        if (count == 0) continue;
                        const auto requested = bot.trash(waste, count);
                        trashRetryAt_ = now + (requested.isOk() ? 2500 : 250);
                        break;
                    }
                }
                ++stats_.skipped;
                continue;
            }
        }
        found = true;
        if (retries_.contains(item.uid)) continue;
        if (sent >= profile_.maxPerTick || !collect(bot, item, now)) return TaskState::Waiting;
        ++sent;
    }

    if (!found) {
        ++stats_.passes;
        if (profile_.stopWhenFull && bagFull) return TaskState::Completed;
    }
    return TaskState::Waiting;
}

core::JsonValue AutoCollectTask::toJson() const {
    core::JsonValue root = profile_.toJson();
    root.set("ticks", static_cast<int64_t>(stats_.ticks));
    root.set("attempted", static_cast<int64_t>(stats_.attempted));
    root.set("collected", static_cast<int64_t>(stats_.collected));
    root.set("skipped", static_cast<int64_t>(stats_.skipped));
    root.set("passes", static_cast<int64_t>(stats_.passes));
    return root;
}

// ---------------------------------------------------------------------------
// AutoFarmTask
// ---------------------------------------------------------------------------

core::Status AutoFarmTask::start(Bot& bot) {
    const core::Status farmStatus = farm_.start(bot);
    if (!farmStatus.isOk()) {
        return farmStatus;
    }
    // The collector is installed in update() rather than only here: the queue
    // can be built before the bot has logged in, and a collector started
    // without a world refuses and sits dead. update() installs it on the first
    // tick that has a world; a refusal there is recorded once and reported
    // through collectionError() rather than retried every tick.
    return Status::ok();
}

TaskState AutoFarmTask::update(Bot& bot, uint64_t now) {
    // Live sync. The profile the collector runs with is rebuilt from the bot's
    // config every tick, not only at start: a switch flipped on the AutoFarm
    // tab while the farm is running takes effect on the next tick, which is the
    // whole point of the card saying "the filters apply to what is running".
    // range is the same number the ring edits, so the ring and the task never
    // disagree.
    if (bot.config().autoFarm.autoCollect && bot.hasWorld() && collector_ == nullptr &&
        collectionError_.empty()) {
        auto collector = std::make_shared<AutoCollectTask>(collectProfileFrom(bot), std::vector<uint16_t>{}, true);
        if (const core::Status status = collector->start(bot); !status.isOk()) {
            collectionError_ = status.error().toString();
        } else {
            collector_ = std::move(collector);
        }
    }

    // The farm runs first; its pacer refusal ends the tick and the collector
    // waits for its own tile slot next tick, so neither starves the other.
    const TaskState farmState = farm_.update(bot, now);
    // AutoCollect off means the collector is dropped, not paused, and the
    // install above is gated on the switch too, so the next tick with it back
    // on re-installs a fresh one. A collector left installed while the user
    // said "stop collecting" is the bug this avoids.
    if (!bot.config().autoFarm.autoCollect) {
        collector_.reset();
    } else if (collector_ != nullptr && !bot.hasBackgroundCollector()) {
        // A completed collect (full bag, nothing left) is not the end of the
        // farm: the farm keeps running and the collector restarts its Waiting
        // loop on the next tick. Only start() is the collector's gate.
        static_cast<void>(collector_->update(bot, now));
    }
    // The farm is the long pole and never completes on its own, so the
    // composite's state is the farm's. A farm that refused (paced out) is a
    // refusal too: the composite yields the tick and both children wait.
    return farmState;
}

void AutoFarmTask::stop(Bot& bot) {
    farm_.stop(bot);
    if (collector_ != nullptr) {
        collector_->stop(bot);
    }
}

core::JsonValue AutoFarmTask::toJson() const {
    core::JsonValue root = farm_.toJson();
    root.set("name", name());
    if (collector_ != nullptr) {
        root.set("collect", collector_->toJson());
    }
    if (!collectionError_.empty()) {
        root.set("collect_error", collectionError_);
    }
    return root;
}

// ---------------------------------------------------------------------------
// AutoFishTask
// ---------------------------------------------------------------------------

namespace {

/// gtools `auto_fish.py` sleeps 0.315..0.519 s after the bite before reeling and
/// 0.261..0.400 s after the reel before throwing again. Both are floors here and
/// the per-bot jitter on the Tile pacer is what spreads a fleet out; a second
/// random source would be two clocks for one action.
constexpr uint64_t kReelDelayMs = 320;
constexpr uint64_t kRecastDelayMs = 280;
/// No bite in this long means the cast missed (the water tile is no longer
/// water, or the bobber was never placed), so throw again rather than wait.
constexpr uint64_t kCastTimeoutMs = 30000;

} // namespace

core::Status AutoFishTask::start(Bot& bot) {
    const std::lock_guard lock(runMutex_);
    if (!bot.hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "auto-fish needs the bot to be in a world");
    }
    // A stale `bots.json` can name any bag id (the old dropdown offered every
    // item), so the task refuses a bait that is not on the verified fishing
    // list rather than throwing a Pickaxe at the water.
    if (!game::fishing::isBait(settings_.baitItem)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "the chosen bait is not a fishing bait")
            .with("item", std::to_string(settings_.baitItem));
    }
    if (settings_.fishingRodItem != 0 && !game::fishing::isRod(settings_.fishingRodItem)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "the chosen rod is not a fishing rod")
            .with("item", std::to_string(settings_.fishingRodItem));
    }
    if (!bot.inventory().has(settings_.baitItem)) {
        return Error(ErrorCode::ITEM_NOT_FOUND, "the bot does not carry the fishing bait")
            .with("item", std::to_string(settings_.baitItem));
    }
    const auto* local = bot.localPlayer();
    if (local == nullptr) return Error(ErrorCode::PLAYER_NOT_FOUND, "Wait for the bot to spawn.");
    fishingWorld_ = bot.world().name();
    if ((settings_.standX < 0) != (settings_.standY < 0))
        return Error(ErrorCode::INVALID_ARGUMENT, "Enter both fishing stand coordinates.");
    if (settings_.standX < 0) {
        settings_.standX = local->x;
        settings_.standY = local->y;
    }
    if (settings_.keepItem == settings_.baitItem || game::fishing::isRod(settings_.keepItem))
        return Error(ErrorCode::INVALID_ARGUMENT, "Choose a catch item rather than the fishing gear.");
    if (!settings_.storageWorld.empty()) {
        if (!BotConfig::AutoBuyPackSettings::validStorageWorld(settings_.storageWorld) ||
            settings_.keepItem == 0)
            return Error(ErrorCode::INVALID_ARGUMENT, "Enter a storage world and a fish item ID.");
        std::ranges::transform(settings_.storageWorld, settings_.storageWorld.begin(),
                               [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        if (settings_.storageWorld == fishingWorld_)
            return Error(ErrorCode::INVALID_ARGUMENT, "Use a different world for fish storage.");
    }
    const auto& world = bot.world().world();
    if (settings_.tileX < 0 || settings_.tileY < 0) {
        const auto* player = bot.localPlayer();
        if (player == nullptr) return Error(ErrorCode::PLAYER_NOT_FOUND, "Wait for the bot to spawn.");
        const auto water = game::fishing::nearestWaterTile(world, bot.items(), player->x, player->y);
        if (!water) return Error(ErrorCode::INVALID_ARGUMENT, "No water tile found in this world.");
        settings_.tileX = water->first;
        settings_.tileY = water->second;
    } else {
        const auto guard = world.readGuard();
        if (!world.inBounds(settings_.tileX, settings_.tileY)) {
            return Error(ErrorCode::INVALID_ARGUMENT, "Fishing tile is outside this world.");
        }
    }
    if (!world.isWalkable(settings_.standX, settings_.standY)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Fishing position is not walkable.");
    }
    // Equip the fishing rod if one is configured and present in the bag. A
    // rod already in the hand is left alone: re-sending the activate packet
    // would toggle it off on the server.
    rodEquipPending_ = false;
    if (settings_.fishingRodItem != 0) {
        if (!bot.inventory().has(settings_.fishingRodItem)) {
            return Error(ErrorCode::ITEM_NOT_FOUND, "the bot does not carry the fishing rod")
                .with("item", std::to_string(settings_.fishingRodItem));
        }
        if (bot.inventory().equipped(game::clothingSlot::kHand) != settings_.fishingRodItem) {
            const core::Status worn =
                bot.wear(settings_.fishingRodItem, game::clothingSlot::kHand);
            if (pacedOut(worn)) {
                // Nothing was sent; update() retries before the first cast.
                rodEquipPending_ = true;
            } else if (!worn.isOk() &&
                       bot.inventory().equipped(game::clothingSlot::kHand) !=
                           settings_.fishingRodItem) {
                // The local equip itself failed. A send failure is left to the
                // first cast to report: by then the session is the problem.
                rodEquipPending_ = false;
                return worn;
            }
        }
    }
    phase_ = Phase::Cast;
    nextActionAtMs_ = 0;
    castAtMs_ = 0;
    seenParticleAtMs_ = 0;
    casts_ = 0;
    reels_ = 0;
    failed_ = 0;
    bot.stopWalk();
    return Status::ok();
}

bool AutoFishTask::isBite(const Bot::ParticleHit& hit, uint64_t castAtMs, int32_t tileX,
                          int32_t tileY) {
    return hit.x == tileX && hit.y == tileY && hit.atMs > castAtMs;
}

TaskState AutoFishTask::update(Bot& bot, uint64_t now) {
    const std::lock_guard lock(runMutex_);
    if (stopped_) return TaskState::Cancelled;
    if (phase_ == Phase::ToStorage) return travel(bot, now, settings_.storageWorld, Phase::Deposit);
    if (phase_ == Phase::Return) return travel(bot, now, fishingWorld_, Phase::Cast);
    const auto& expected = phase_ == Phase::Deposit ? settings_.storageWorld : fishingWorld_;
    if (!bot.hasWorld() || bot.world().name() != expected)
        return fail(bot, "Fishing world or connection changed.");
    if (rodEquipPending_) {
        const core::Status worn = bot.wear(settings_.fishingRodItem, game::clothingSlot::kHand);
        if (pacedOut(worn)) {
            return TaskState::Waiting;
        }
        if (!worn.isOk() &&
            bot.inventory().equipped(game::clothingSlot::kHand) != settings_.fishingRodItem) {
            ++failed_;
            return TaskState::Failed;
        }
        rodEquipPending_ = false;
    }
    if (now < nextActionAtMs_) {
        return TaskState::Waiting;
    }

    switch (phase_) {
    case Phase::Cast:
    case Phase::Reel: {
        const bool reeling = phase_ == Phase::Reel;
        if (!reeling) {
            if (!bot.inventory().has(settings_.baitItem)) {
                bot.log(core::LogLevel::Info, "auto-fish: out of bait");
                return TaskState::Completed;
            }
            const auto* player = bot.localPlayer();
            if (player == nullptr) return TaskState::Waiting;
            if (player->x != settings_.standX || player->y != settings_.standY) {
                const auto walk = bot.walkTo(settings_.standX, settings_.standY);
                if (!walk.isOk() && !pacedOut(walk)) return fail(bot, "Cannot return to fishing position.");
                nextActionAtMs_ = now + 500;
                return TaskState::Waiting;
            }
        } else if (sortCatch_) {
            beforeCatch_.clear();
            for (const auto& entry : bot.inventory().entries()) beforeCatch_.emplace(entry.id, entry.count);
        }
        bot.setActivity(reeling ? ActivityState::Idle : ActivityState::Placing);
        // Cast and reel both use fishAction which bypasses the reach check
        // (fishing tiles can be far from the player) and sends the correct
        // packet sequence: 3 packets for cast, 4 for reel (gtools click_packet
        // + the extra STANDING State that removes the bobber).
        const core::Status status = bot.sendFishAction(
            settings_.tileX, settings_.tileY,
            static_cast<int32_t>(settings_.baitItem), reeling);
        bot.setActivity(ActivityState::Idle);
        if (pacedOut(status)) {
            // Nothing was sent and the tile is still the target, so the next
            // tick retries the same phase.
            nextActionAtMs_ = now + 50;
            return TaskState::Waiting;
        }
        if (!status.isOk()) {
            return fail(bot, status.error().toString());
        }
        if (reeling) {
            ++reels_;
            phase_ = sortCatch_ ? Phase::Catch : Phase::Cast;
            deadline_ = now + 4500;
            nextActionAtMs_ = now + kRecastDelayMs;
            return TaskState::Waiting;
        }
        ++casts_;
        castAtMs_ = now;
        // A particle that arrived before this cast belongs to the previous
        // cycle; only a later one is this bobber's bite.
        seenParticleAtMs_ = now;
        phase_ = Phase::WaitForBite;
        return TaskState::Waiting;
    }
    case Phase::WaitForBite: {
        const Bot::ParticleHit hit = bot.lastParticle();
        if (isBite(hit, seenParticleAtMs_, settings_.tileX, settings_.tileY)) {
            seenParticleAtMs_ = hit.atMs;
            phase_ = Phase::Reel;
            nextActionAtMs_ = now + kReelDelayMs;
            return TaskState::Waiting;
        }
        if (now - castAtMs_ >= kCastTimeoutMs) {
            ++failed_;
            phase_ = Phase::Cast;
        }
        return TaskState::Waiting;
    }
    case Phase::Catch:
        for (const auto& entry : bot.inventory().entries()) {
            if (entry.id == settings_.baitItem || game::fishing::isRod(entry.id)) continue;
            const auto old = beforeCatch_.find(entry.id);
            const uint32_t previous = old == beforeCatch_.end() ? 0 : old->second;
            if (entry.count <= previous) continue;
            caughtItem_ = entry.id;
            caughtCount_ = entry.count - previous;
            dropPending_ = false;
            if (caughtItem_ != settings_.keepItem) phase_ = Phase::Drop;
            else if (settings_.storageWorld.empty()) phase_ = Phase::Cast;
            else {
                phase_ = Phase::ToStorage;
                deadline_ = now + 35000;
            }
            return TaskState::Waiting;
        }
        if (now >= deadline_) phase_ = Phase::Cast;
        return TaskState::Waiting;
    case Phase::Drop:
        return dropCatch(bot, now, Phase::Cast);
    case Phase::Deposit:
        return dropCatch(bot, now, Phase::Return);
    case Phase::ToStorage:
    case Phase::Return:
        break;
    }
    return TaskState::Waiting;
}

TaskState AutoFishTask::fail(Bot& bot, const std::string& reason) {
    ++failed_;
    bot.log(core::LogLevel::Warn, "auto-fish: %s", reason.c_str());
    return TaskState::Failed;
}

TaskState AutoFishTask::travel(Bot& bot, uint64_t now, const std::string& target, Phase next) {
    if (now >= deadline_) return fail(bot, "World travel timed out.");
    if (bot.state() == BotState::InWorld && bot.world().name() == target) {
        if (bot.localPlayer() == nullptr || !bot.inventoryReceived()) return TaskState::Waiting;
        pendingWarp_.clear();
        phase_ = next;
        return TaskState::Waiting;
    }
    if (!pendingWarp_.empty() || bot.state() != BotState::InWorld) return TaskState::Waiting;
    const auto sent = bot.warpForAutomation(target);
    if (pacedOut(sent)) return TaskState::Waiting;
    if (!sent.isOk()) return fail(bot, sent.error().toString());
    pendingWarp_ = target;
    return TaskState::Waiting;
}

TaskState AutoFishTask::dropCatch(Bot& bot, uint64_t now, Phase next) {
    const auto held = bot.inventory().countOf(caughtItem_);
    if (dropPending_) {
        if (held > beforeDrop_ - caughtCount_)
            return now >= deadline_ ? fail(bot, "Drop was not confirmed.") : TaskState::Waiting;
    } else if (held != 0) {
        caughtCount_ = std::min(caughtCount_, held);
        const auto sent = bot.dropProtected(caughtItem_, caughtCount_);
        if (pacedOut(sent) || (!sent.isOk() && sent.error().code() == ErrorCode::ALREADY_RUNNING))
            return TaskState::Waiting;
        if (!sent.isOk()) return fail(bot, sent.error().toString());
        beforeDrop_ = held;
        dropPending_ = true;
        deadline_ = now + 12000;
        return TaskState::Waiting;
    }
    dropPending_ = false;
    phase_ = next;
    deadline_ = now + 35000;
    nextActionAtMs_ = now + kRecastDelayMs;
    return TaskState::Waiting;
}

void AutoFishTask::stop(Bot& bot) {
    const std::lock_guard lock(runMutex_);
    stopped_ = true;
    bot.stopWalk();
    if (dropPending_) bot.cancelProtectedDrop(caughtItem_);
    if (!pendingWarp_.empty()) bot.stopRetryingAutomationWarp(pendingWarp_);
}

core::JsonValue AutoFishTask::toJson() const {
    const std::lock_guard lock(runMutex_);
    core::JsonValue root = core::JsonValue::object();
    root.set("name", name());
    root.set("bait", static_cast<int64_t>(settings_.baitItem));
    root.set("tile_x", static_cast<int64_t>(settings_.tileX));
    root.set("tile_y", static_cast<int64_t>(settings_.tileY));
    root.set("phase", phase_ == Phase::WaitForBite ? "waiting"
                        : phase_ == Phase::Reel        ? "reeling"
                        : phase_ == Phase::Catch       ? "checking catch"
                        : phase_ == Phase::Drop        ? "dropping catch"
                        : phase_ == Phase::ToStorage   ? "going to storage"
                        : phase_ == Phase::Deposit     ? "storing catch"
                        : phase_ == Phase::Return      ? "returning"
                                                       : "casting");
    root.set("casts", static_cast<int64_t>(casts_));
    root.set("reels", static_cast<int64_t>(reels_));
    root.set("failed", static_cast<int64_t>(failed_));
    return root;
}

// ---------------------------------------------------------------------------
// PresetLibrary
// ---------------------------------------------------------------------------

core::Result<BotConfig::MaladySettings> MaladyTask::activitySettings(const Bot& bot, int target) {
    if (target != 0 && target != 3)
        return Error(ErrorCode::INVALID_ARGUMENT, "choose Chicken Feet or Grumbleteeth");
    if (!bot.hasWorld() || bot.localPlayer() == nullptr)
        return Error(ErrorCode::BOT_NO_WORLD, "join a world first");
    auto settings = bot.configSnapshot().malady;
    settings.target = target;
    settings.world = bot.world().name();
    return settings;
}

uint64_t MaladyTask::chatDelay(std::mt19937& random) {
    return std::uniform_int_distribution<uint64_t>(kMaladyChatMinIntervalMs, kMaladyChatMaxIntervalMs)(random);
}

core::Result<PathResult> MaladyTask::roamingRoute(const Bot& bot, std::mt19937& random) {
    if (!bot.hasWorld() || bot.localPlayer() == nullptr)
        return Error(ErrorCode::BOT_NO_WORLD, "join a world first");
    const int x = bot.localPlayer()->x, y = bot.localPlayer()->y;
    const auto& world = bot.world().world();
    std::vector<PathNode> destinations;
    {
        const auto guard = world.readGuard();
        destinations = Pathfinder::reachable(world, x, y, static_cast<int32_t>(world.tileCount()));
        std::erase_if(destinations, [&](const PathNode& tile) {
            return (tile.x == x && tile.y == y) || !world.inBounds(tile.x, tile.y + 1) ||
                world.tileAt(tile.x, tile.y + 1).foreground == 0 || world.isWalkable(tile.x, tile.y + 1);
        });
    }
    std::shuffle(destinations.begin(), destinations.end(), random);
    const size_t tries = std::min<size_t>(destinations.size(), 8);
    for (size_t i = 0; i < tries; ++i) {
        const auto goal = destinations[i];
        auto path = Pathfinder::findDirectional(world, x, y, goal.x, goal.y,
                                                bot.configSnapshot().pathfindingMaxNodes, false);
        if (path.hasValue() && path.value().nodes.size() > 1) return path;
    }
    return Error(ErrorCode::PATHFIND_FAILED, "no reachable walking destination with solid ground");
}

core::Status MaladyTask::start(Bot& bot) {
    if (settings_.target < 0 || settings_.target >= kAvailableMaladyTargets) {
        return Error(ErrorCode::INVALID_ARGUMENT, "this malady has no verified activity yet");
    }
    const auto active = bot.activeMalady();
    if (!active.empty()) {
        if (active == kMaladyTargets[settings_.target]) return Status::ok();
        return Error(ErrorCode::BOT_INVALID_STATE, "malady already active: " + active);
    }
    const std::string& world = bot.world().name();
    // The two names have to be the same length before they are compared.
    // std::equal() over the world's own range would compare only as many
    // characters as the world name has, so a preset configured for "STARTX"
    // would have matched a bot standing in "START" -- and the task would then
    // have run its cure routine in the wrong world.
    const bool sameWorld =
        bot.hasWorld() && !settings_.world.empty() &&
        world.size() == settings_.world.size() &&
        std::equal(world.begin(), world.end(), settings_.world.begin(),
                   [](unsigned char a, unsigned char b) {
                       return std::toupper(a) == std::toupper(b);
                   });
    if (!sameWorld) {
        return Error(ErrorCode::BOT_NO_WORLD, "enter the world in the malady preset");
    }
    activeWorld_ = world;
    startedAt_ = 0;
    nextActionAt_ = 0;
    roamingPath_.clear();
    roamingStep_ = 1;
    lastWordIndex_ = -1;
    chatNoticesAfter_ = std::chrono::system_clock::now();
    std::random_device entropy;
    random_.seed(entropy() ^ (bot.id() * 2654435761u));
    if (settings_.target == 4) {
        auto fish = bot.configSnapshot().autoFish;
        fish.storageWorld.clear();
        fish.standX = -1;
        fish.standY = -1;
        fishing_ = std::make_unique<AutoFishTask>(std::move(fish), false);
        return fishing_->start(bot);
    }
    if (settings_.target == 0) {
        auto route = roamingRoute(bot, random_);
        if (route.hasError()) return route.error();
        roamingPath_ = std::move(route.value().nodes);
        return Status::ok();
    }
    if (settings_.target == 3) return Status::ok();
    const auto lock = bot.world().world().readGuard();
    const auto* first = bot.world().world().tile(settings_.x, settings_.y);
    if (first == nullptr ||
        (settings_.target == 1 && !bot.world().world().isDiggable(settings_.x, settings_.y))) {
        return Error(ErrorCode::INVALID_ARGUMENT, "malady preset has an invalid target tile");
    }
    return Status::ok();
}

TaskState MaladyTask::update(Bot& bot, uint64_t now) {
    const auto active = bot.activeMalady();
    if (active == kMaladyTargets[settings_.target]) {
        bot.logGame("Auto Malady complete: " + active);
        stop(bot);
        return TaskState::Completed;
    }
    if (startedAt_ == 0) startedAt_ = now;
    const std::string& worldName = bot.world().name();
    const bool inPresetWorld =
        bot.hasWorld() && worldName.size() == activeWorld_.size() &&
        std::equal(worldName.begin(), worldName.end(), activeWorld_.begin(),
                   [](unsigned char a, unsigned char b) { return std::toupper(a) == std::toupper(b); });
    const bool activityTarget = settings_.target == 0 || settings_.target == 3;
    if (!active.empty() || (!activityTarget && now - startedAt_ >= 300000) || !inPresetWorld) {
        bot.logGame(active.empty() ? "Auto Malady paused: target not confirmed"
                                   : "Auto Malady paused: " + active);
        stop(bot);
        return TaskState::Failed;
    }
    if (now < nextActionAt_) return TaskState::Waiting;
    const auto* player = bot.localPlayer();
    if (player == nullptr) return TaskState::Waiting;
    core::Status status = Status::ok();
    switch (settings_.target) {
    case 0: {
        nextActionAt_ = now + 500;
        while (roamingStep_ < roamingPath_.size() &&
               player->x == roamingPath_[roamingStep_].x && player->y == roamingPath_[roamingStep_].y)
            ++roamingStep_;
        if (roamingStep_ >= roamingPath_.size()) {
            auto route = roamingRoute(bot, random_);
            if (route.hasError()) {
                bot.logGame("Auto Chicken Feet stopped: " + std::string(route.error().message()));
                return TaskState::Failed;
            }
            roamingPath_ = std::move(route.value().nodes);
            roamingStep_ = 1;
        }
        const auto previous = roamingPath_[roamingStep_ - 1];
        const auto next = roamingPath_[roamingStep_];
        {
            const auto& world = bot.world().world();
            const auto guard = world.readGuard();
            if (player->x != previous.x || player->y != previous.y ||
                !world.canTraverse(player->x, player->y, next.x, next.y)) {
                roamingPath_.clear();
                roamingStep_ = 1;
                return TaskState::Waiting;
            }
        }
        // One adjacent step, through the same movement limiter as normal walking.
        status = bot.moveTo(next.x, next.y);
        if (status.isOk()) ++roamingStep_;
        break;
    }
    case 1: {
        {
            const auto lock = bot.world().world().readGuard();
            if (!bot.world().world().isDiggable(settings_.x, settings_.y)) {
                bot.logGame("Auto Malady paused: punch target is gone");
                return TaskState::Failed;
            }
        }
        status = bot.punch(settings_.x, settings_.y);
        break;
    }
    case 2:
        for (const auto& item : bot.world().world().droppedItems()) {
            if (item.itemId != kGemItemId ||
                tileChebyshev(item.tileX(), item.tileY(), settings_.x, settings_.y) > 2) continue;
            if (tileChebyshev(item.tileX(), item.tileY(), player->x, player->y) <= 2) {
                status = bot.collectObject(item.x, item.y, item.uid);
            } else {
                // One step per call, retried on a paced refusal; walkPath()
                // would cancel this very task (see case 0).
                status = bot.walkTo(item.tileX(), item.tileY());
            }
            break;
        }
        break;
    case 3: {
        for (const auto& notice : bot.gameLogRecords()) {
            if (notice.time <= chatNoticesAfter_) continue;
            chatNoticesAfter_ = notice.time;
            auto text = game::colorStripped(notice.message);
            std::transform(text.begin(), text.end(), text.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (text.starts_with("please stop spamming") || text.starts_with("you are muted") ||
                text.starts_with("you've been muted") || text.starts_with("you have been muted") ||
                text.starts_with("you are talking too fast") || text.starts_with("please wait before")) {
                bot.logGame("Auto Grumbleteeth stopped: chat restriction received");
                return TaskState::Failed;
            }
        }
        std::size_t index = std::uniform_int_distribution<std::size_t>(0, std::size(kMaladyWords) - 1)(random_);
        // Never the same word twice in a row: repeated lines are the pattern
        // the server's own spam filter reacts to.
        if (lastWordIndex_ >= 0 && static_cast<std::size_t>(lastWordIndex_) == index) {
            index = (index + 1) % std::size(kMaladyWords);
        }
        lastWordIndex_ = static_cast<int32_t>(index);
        status = bot.say(kMaladyWords[index]);
        if (status.isOk()) nextActionAt_ = now + chatDelay(random_);
        break;
    }
    case 4: {
        if (!fishing_) return TaskState::Failed;
        // Fishing has no completion of its own: it casts and reels until it is
        // stopped. A terminal state here means the cast packet failed, and
        // reporting that as Completed would claim the malady was acquired.
        const TaskState state = fishing_->update(bot, now);
        if (state == TaskState::Completed || state == TaskState::Failed) {
            bot.logGame("Auto Malady paused: fishing stopped");
            stop(bot);
            return TaskState::Failed;
        }
        return state;
    }
    default:
        return TaskState::Failed;
    }
    if (status.isOk() || pacedOut(status)) return TaskState::Waiting;
    bot.logGame("Auto Malady paused: " + status.error().toString());
    stop(bot);
    return TaskState::Failed;
}

void MaladyTask::stop(Bot& bot) {
    if (fishing_) {
        fishing_->stop(bot);
    }
    bot.stopWalk();
}
namespace {

Result<std::vector<TaskPtr>> buildAutoFarm(const Bot& bot) {
    // One composite task, not two queued ones: the manager runs a single task
    // at a time and a farm is a Waiting loop, so a queued collector would
    // never run behind it. The composite re-reads the bot's live settings every
    // tick, which is also why a later "Farm" button and this preset cannot
    // drift apart.
    FarmProfile profile;
    // No seed here: FarmingTask::start takes it from the bot's bag, because the
    // bag is the only place a real item id comes from (the built-in catalogue is
    // a stub whose ids disagree with the shipped items.dat) and because the queue
    // can be built before the bot has logged in.
    if (!bot.world().name().empty()) {
        profile.world = bot.world().name();
    }
    return std::vector<TaskPtr>{std::make_shared<AutoFarmTask>(profile)};
}

Result<std::vector<TaskPtr>> buildNoTileFarm(const Bot& bot) {
    NoTileProfile profile;
    if (!bot.world().name().empty()) {
        profile.world = bot.world().name();
    }
    return std::vector<TaskPtr>{std::make_shared<NoTileFarmingTask>(profile)};
}

Result<std::vector<TaskPtr>> buildAutoCollect(const Bot& bot) {
    // The user's own settings, not a default profile: a Collect queued from here
    // is the same collect the AutoFarm tab's card edits.
    return std::vector<TaskPtr>{std::make_shared<AutoCollectTask>(collectProfileFrom(bot), std::vector<uint16_t>{}, true)};
}

Result<std::vector<TaskPtr>> buildAutoWarpLoop(const Bot& bot) {
    // The user's own list, from the Automation tab. This preset used to add three
    // names compiled into it ("FARM", "BLAZE", "PENJORY"), so it warped bots into
    // worlds nobody had configured.
    std::vector<std::string> worlds = bot.config().rotationWorlds;
    const std::string& home = bot.config().world;
    if (!home.empty() && std::find(worlds.begin(), worlds.end(), home) == worlds.end()) {
        worlds.insert(worlds.begin(), home);
    }
    // Two worlds minimum. A rotation of one asks to join the world the bot is
    // already in, which `Bot::warp` refuses every turn, so the loop would fail on
    // its first warp instead of rotating.
    if (worlds.size() < 2) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "auto-warp-loop needs at least two worlds in this bot's rotation list")
            .with("worlds", std::to_string(worlds.size()));
    }
    return std::vector<TaskPtr>{std::make_shared<WorldRotationTask>(worlds)};
}

Result<std::vector<TaskPtr>> buildAutoFish(const Bot& bot) {
    const auto settings = bot.configSnapshot().autoFish;
    // Same check the task makes at start(): the card can only offer verified
    // items now, but a saved selection can predate that filter.
    if (!game::fishing::isBait(settings.baitItem)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "auto-fish bait is not a fishing bait")
            .with("item", std::to_string(settings.baitItem));
    }
    if (settings.fishingRodItem != 0 && !game::fishing::isRod(settings.fishingRodItem)) {
        return Error(ErrorCode::INVALID_ARGUMENT, "auto-fish rod is not a fishing rod")
            .with("item", std::to_string(settings.fishingRodItem));
    }
    return std::vector<TaskPtr>{std::make_shared<AutoFishTask>(settings)};
}

Result<std::vector<TaskPtr>> buildAutoBuyWl(const Bot& bot) {
    // The user's own switch and vending world, refusing here as well as at
    // start() so the button can say what is missing before a queue slot is
    // spent (the place-break shape).
    const BotConfig& config = bot.config();
    if (!config.autoBuyWl) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "auto-buy-wl needs auto_buy_wl enabled in this bot's settings")
            .with("enabled", "0");
    }
    if (config.autoBuyWlVendingWorld.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "auto-buy-wl needs a vending world in this bot's settings")
            .with("vending_world", "");
    }
    return std::vector<TaskPtr>{std::make_shared<AutoBuyWlTask>()};
}

Result<std::vector<TaskPtr>> buildPlaceBreak(const Bot& bot) {
    // The user's own mask and block, refusing here as well as at start() so the
    // card can say what is missing before a queue slot is spent.
    const BotConfig& config = bot.config();
    if (config.placeBreakItem == 0 && config.placeBreakPlace) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "place and break needs a block chosen from the bag")
            .with("item", "0");
    }
    if ((config.placeBreakMask & BotConfig::kPlaceBreakMaskBits) == 0) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "place and break needs at least one selected tile")
            .with("mask", "0");
    }
    return std::vector<TaskPtr>{std::make_shared<PlaceBreakTask>(
        config.placeBreakItem, config.placeBreakMask, 0, 0)};
}

} // namespace

const std::vector<PresetLibrary::Preset>& PresetLibrary::all() {
    static const std::vector<Preset> presets{
        {"auto-farm", "plant, harvest and replant, then collect what is on the ground",
         buildAutoFarm},        {"no-tile-farm", "break blocks and collect, never placing anything", buildNoTileFarm},
        {"auto-collect", "pick up dropped items in range", buildAutoCollect},
        {"auto-warp-loop", "cycle through the configured worlds and keep farming",
         buildAutoWarpLoop},
        {"auto-fish", "throw bait at the configured water tile and reel when a fish bites",
         buildAutoFish},
        {"place-break", "place the chosen block on the selected tiles and break it again",
         buildPlaceBreak},
        {"dirt-farm", "dig and plant below the White Door, harvest Dirt, and build above",
         [](const Bot&) -> Result<std::vector<TaskPtr>> {
             return std::vector<TaskPtr>{std::make_shared<DirtFarmTask>(DirtFarmTask::Completion{}, true)};
         }},
        {AutoClearWorldTask::kName, "clear reachable foreground and background blocks from the top down",
         [](const Bot&) -> Result<std::vector<TaskPtr>> {
             return std::vector<TaskPtr>{std::make_shared<AutoClearWorldTask>()};
         }},
        {"auto-buy-wl", "buy a world lock from the vending world and drop it", buildAutoBuyWl},
    };
    return presets;
}

const PresetLibrary::Preset* PresetLibrary::find(std::string_view name) {
    for (const Preset& preset : all()) {
        if (preset.name == name) {
            return &preset;
        }
    }
    return nullptr;
}

Result<std::vector<TaskPtr>> PresetLibrary::build(std::string_view name, Bot& bot) {
    const Preset* preset = find(name);
    if (preset == nullptr) {
        std::string known;
        for (const std::string& candidate : names()) {
            if (!known.empty()) {
                known += ", ";
            }
            known += candidate;
        }
        return Error(ErrorCode::INVALID_ARGUMENT, "unknown preset: " + std::string(name))
            .with("known", known);
    }
    return preset->build(bot);
}

std::vector<std::string> PresetLibrary::names() {
    std::vector<std::string> result;
    result.reserve(all().size());
    for (const Preset& preset : all()) {
        result.push_back(preset.name);
    }
    return result;
}

} // namespace zephyr::bot
