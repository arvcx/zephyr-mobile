#pragma once

// Presets and automatic collection (PRD2 F-33).
//
// The three presets are compositions of tasks that already exist, plus one new
// task: AutoCollectTask, which picks up whatever is lying on the ground. That
// is the piece farming needs and could not do — FarmingTask harvests a tile and
// only collects by standing on it, which is why a farm leaves half its yield on
// the floor.
//
// Collection follows Mori (src/bot/core.rs::collect) because the packet is not
// guessable: an ItemActivateObjectRequest carries the dropped item's own pixel
// position and its uid, not the player's position. Sending the player's
// coordinates is the kind of mistake that looks like it works and collects
// nothing.

#include <cstdint>
#include <chrono>
#include <deque>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "Bot/Automation/AutomationManager.hpp"
#include "Bot/Bot.hpp"
#include "Bot/Farming/FarmingEngine.hpp"
#include "Core/Json.hpp"
#include "Game/World/World.hpp"

namespace zephyr::bot {

struct CollectProfile {
    std::string name = "auto-collect";
    std::string world;                  ///< empty = wherever the bot already is

    /// Pickup reach in tiles. Drops beyond it are walked to first, not ignored.
    /// Measured by Chebyshev distance (`max(|dx|,|dy|)`),
    /// which is exactly what Mori's collect loop checks
    /// (Mori/src/bot/core.rs:2210). Chebyshev rather than Euclidean because a
    /// diagonal tile at (r, r) is r tiles away by the game's own reckoning and
    /// is inside the 5-tile ring the UI draws; Euclidean would call it 1.41r and
    /// reject tiles the ring lit up. The UI's ring and this number have to agree
    /// or one of them is lying.
    int32_t range = 3;
    /// The pacer owns the real interval; this is only the fallback used when the
    /// collection runs with pacing disabled.
    uint32_t actionDelayMs = 110;
    /// Cap per tick. Without one, a busy world makes the bot spend the whole
    /// tick on collection and starve the task that was actually farming.
    uint32_t maxPerTick = 8;
    uint32_t cycleDelayMs = 400;

    /// Gems (112) and essences always have room in a bag, so they are worth
    /// collecting even when `stopWhenFull` would otherwise idle the task.
    bool collectGems = true;
    bool collectEssences = true;
    /// Items never picked up: a sign or quest item left on the floor is usually
    /// worth keeping, and this is how a user says which.
    std::vector<uint16_t> blacklist;
    bool stopWhenFull = true;

    [[nodiscard]] core::JsonValue toJson() const;
    static Result<CollectProfile> fromJson(const core::JsonValue& value);
};

struct CollectStats {
    uint64_t ticks = 0;
    /// Objects the task decided were worth collecting and sent a request for.
    /// Greater than `collected` whenever the send failed, which is what makes
    /// the range and blacklist logic observable without a server.
    uint64_t attempted = 0;
    uint64_t collected = 0;
    uint64_t skipped = 0;      ///< filtered by the blacklist or a full bag
    uint64_t passes = 0;       ///< ticks that found nothing
};

enum class CollectCleanup { None, ClearWorld, DirtFarm };

/// Picks up eligible dropped items within `range` without moving the bot.
class AutoCollectTask final : public AutomationTask {
public:
    explicit AutoCollectTask(CollectProfile profile, std::vector<uint16_t> allowedItems = {},
                             bool followBotSettings = false)
        : profile_(std::move(profile)), allowedItems_(std::move(allowedItems)),
          followBotSettings_(followBotSettings) {}

    const char* name() const override { return "auto-collect"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;
    TaskState updateStanding(Bot& bot, uint64_t nowMs, CollectCleanup cleanup);
    core::JsonValue toJson() const override;

    [[nodiscard]] const CollectProfile& profile() const noexcept { return profile_; }
    [[nodiscard]] const CollectStats& stats() const noexcept { return stats_; }

private:
    /// True when this item should be left on the ground.
    [[nodiscard]] bool filtered(const game::DroppedItem& item) const;
    /// One ItemActivateObjectRequest. Returns false when the pacer refused.
    [[nodiscard]] bool collect(Bot& bot, const game::DroppedItem& item, uint64_t now);

    CollectProfile profile_;
    std::vector<uint16_t> allowedItems_;
    bool followBotSettings_;
    CollectStats stats_{};
    std::unordered_map<uint32_t, uint64_t> retries_;
    uint64_t trashRetryAt_ = 0;
};

/// The AutoFarm composite (one task that runs the farm and, optionally, the
/// collector side by side).
///
/// The AutomationManager runs one task at a time, which is why this exists as
/// one task rather than two queued ones: a farm is never "finished" (it is a
/// Waiting loop), so a collector queued after it would never run. Both children
/// are driven from `update` in the same tick, each with its own pacing gate, so
/// the two clocks stay independent.
///
/// The collector only exists while `BotConfig::autoFarm.autoCollect` is set:
/// update() re-reads the live config each tick, so turning the switch off
/// drops the collector and on again re-installs it, and nothing is re-queued.
/// range is synced the same way, so the ring on the AutoFarm tab and the
/// collect loop always agree.
///
/// Every tick re-reads the profile from the bot's live config
/// (`BotConfig::autoFarm`, `collectRangeTiles`), so toggling a filter or the
/// ring takes effect on a running farm with nothing re-queued -- the same trick
/// the wire-log gates use. `name()` returns "auto-farm" so the toggle on the
/// AutoFarm tab can find it with hasTaskNamed/cancelTaskNamed.
class AutoFarmTask final : public AutomationTask {
public:
    explicit AutoFarmTask(FarmProfile farmProfile) : farm_(farmProfile) {}

    const char* name() const override { return "auto-farm"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;
    void stop(Bot& bot) override;
    /// Not restartable: the Enqueue path already retries tasks that throw, and
    /// retrying a farm mid-cycle would double-plant. Matches FarmingTask.
    bool restartable() const override { return false; }
    core::JsonValue toJson() const override;

    [[nodiscard]] const FarmingTask& farm() const noexcept { return farm_; }
    [[nodiscard]] const AutoCollectTask* collector() const noexcept {
        return collector_ ? &*collector_ : nullptr;
    }
    /// Absent when the collector task refused to start (no world), so the UI can
    /// say the farm runs but collection does not.
    [[nodiscard]] bool collectionFailed() const noexcept { return !collectionError_.empty(); }
    [[nodiscard]] const std::string& collectionError() const noexcept { return collectionError_; }

private:
    FarmingTask farm_;
    std::shared_ptr<AutoCollectTask> collector_;
    std::string collectionError_;
};

/// The named presets (PRD2 F-33). One registry rather than three flags on
/// three panels: a preset is a list of tasks, and the moment it stops being a
/// list it stops being combinable.

/// Auto-fishing: throw the bait at the configured water tile, then click it
/// again when the bobber moves.
///
/// The bite is the whole problem, and it has no packet of its own: `GONE_FISHIN`
/// (0x1F) is a chat line, not an implementation (gtools' own docs list it as
/// `(todo)`), so the bot cannot read a flag. What the server does send when a
/// fish takes the hook is a `SendParticleEffect` whose vector lands on the
/// bobber's tile, which is exactly what gtools `extension/auto_fish.py` watches
/// (vector_x/32, vector_y/32). Zephyr records that particle in
/// `Bot::lastParticle()` for the same reason.
///
/// Both the cast and the reel are the *same* tile action -- the bait placed at
/// the water tile -- because that is what the client sends for each click
/// (gtools `click_packet`, used by both `send_throw_packet` and
/// `send_reel_packet`), so `Bot::place` is the whole wire surface and the pacer
/// paces it.
///
/// ponytail: one state machine, three states, no animation reading and no
/// minigame. Verified only against gtools' capture-derived timings; a live
/// fishing session is needed to prove the particle really is the bite.
class AutoFishTask final : public AutomationTask {
public:
    explicit AutoFishTask(BotConfig::AutoFishSettings settings, bool sortCatch = true)
        : settings_(std::move(settings)), sortCatch_(sortCatch) {}

    const char* name() const override { return "auto-fish"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;
    void stop(Bot& bot) override;
    bool restartable() const override { return false; }
    core::JsonValue toJson() const override;

    [[nodiscard]] const BotConfig::AutoFishSettings& settings() const noexcept {
        return settings_;
    }

    /// Whether a particle is this cast's bite: it has to land on the bobber's
    /// own tile and it has to have arrived after the cast went out. Public and
    /// static for the same reason `Bot::tileInReach` is -- no suite here can
    /// open a socket, so the decision is the only part that can be pinned.
    static bool isBite(const Bot::ParticleHit& hit, uint64_t castAtMs, int32_t tileX,
                       int32_t tileY);

private:
    enum class Phase { Cast, WaitForBite, Reel, Catch, Drop, ToStorage, Deposit, Return };
    TaskState travel(Bot& bot, uint64_t now, const std::string& target, Phase next);
    TaskState dropCatch(Bot& bot, uint64_t now, Phase next);
    TaskState fail(Bot& bot, const std::string& reason);

    BotConfig::AutoFishSettings settings_;
    bool sortCatch_;
    Phase phase_ = Phase::Cast;
    std::string fishingWorld_;
    std::string pendingWarp_;
    uint64_t deadline_ = 0;
    std::unordered_map<uint16_t, uint32_t> beforeCatch_;
    uint16_t caughtItem_ = 0;
    uint32_t caughtCount_ = 0;
    uint32_t beforeDrop_ = 0;
    bool dropPending_ = false;
    bool stopped_ = false;
    mutable std::mutex runMutex_;
    /// A particle that arrived at or before this was already acted on, or was
    /// the previous cast's bite. Without it every tick after a bite reels again.
    uint64_t seenParticleAtMs_ = 0;
    /// When the current cast went out, so a bobber that never bites is thrown
    /// again instead of waited on forever.
    uint64_t castAtMs_ = 0;
    uint64_t nextActionAtMs_ = 0;
    /// The rod was not in the hand when start() ran and the Inventory pacer
    /// refused the equip. It is retried before the first cast: casting with
    /// the wrong hand item is a throw the server answers with nothing.
    bool rodEquipPending_ = false;
    uint32_t casts_ = 0;
    uint32_t reels_ = 0;
    uint32_t failed_ = 0;
};

inline constexpr const char* kMaladyTargets[] = {
    "Chicken Feet", "Torn Punching Muscle", "Gem Cuts", "Grumbleteeth", "Brainworms",
    "Broken Heart", "Ecto-Bones", "Lupus", "Fatty Liver", "Chaos Infection", "Moldy Guts"
};
inline constexpr int kAvailableMaladyTargets = 5;
inline constexpr uint64_t kMaladyChatMinIntervalMs = 1001;
inline constexpr uint64_t kMaladyChatMaxIntervalMs = 3000;

class MaladyTask final : public AutomationTask {
public:
    static core::Result<BotConfig::MaladySettings> activitySettings(const Bot& bot, int target);
    static core::Result<PathResult> roamingRoute(const Bot& bot, std::mt19937& random);
    static uint64_t chatDelay(std::mt19937& random);
    explicit MaladyTask(BotConfig::MaladySettings settings) : settings_(std::move(settings)) {}
    [[nodiscard]] const char* name() const override { return "auto-malady"; }
    [[nodiscard]] bool restartable() const override { return false; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t now) override;
    void stop(Bot& bot) override;

private:
    BotConfig::MaladySettings settings_;
    std::string activeWorld_;
    std::unique_ptr<AutoFishTask> fishing_;
    uint64_t startedAt_ = 0;
    uint64_t nextActionAt_ = 0;
    std::mt19937 random_;
    std::vector<PathNode> roamingPath_;
    size_t roamingStep_ = 1;
    /// Index of the last word said, -1 before the first. The draw never
    /// repeats it: two identical lines in a row are what a spam filter looks
    /// for, and the list is long enough that skipping one costs nothing.
    int32_t lastWordIndex_ = -1;
    std::chrono::system_clock::time_point chatNoticesAfter_{};
};

class PresetLibrary {
public:
    struct Preset {
        std::string name;
        std::string description;
        /// Builds the task queue for a bot. Returns the tasks in order.
        std::function<Result<std::vector<TaskPtr>>(const Bot&)> build;
    };

    [[nodiscard]] static const std::vector<Preset>& all();
    [[nodiscard]] static const Preset* find(std::string_view name);
    /// Builds one preset for a bot, using the profile already stored on the bot
    /// where the preset has no settings of its own.
    [[nodiscard]] static Result<std::vector<TaskPtr>> build(std::string_view name, Bot& bot);
    [[nodiscard]] static std::vector<std::string> names();
};

} // namespace zephyr::bot
