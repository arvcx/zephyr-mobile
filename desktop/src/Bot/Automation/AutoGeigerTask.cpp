#include "Bot/Automation/AutoGeigerTask.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>

#include "Bot/FleetState.hpp"
#include "Protocol/GameUpdatePacket.hpp"

namespace zephyr::bot {
namespace {

constexpr uint16_t kChargedCounter = 2204;
constexpr uint16_t kDepletedCounter = 2286;
constexpr uint64_t kReadingMs = 4500;
constexpr uint64_t kWorldTravelMs = 15000;

bool worldCharacter(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

std::string upperWorld(std::string world) {
    for (auto& c : world) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return world;
}

std::optional<std::vector<uint16_t>> rewardIds(std::string_view text) {
    std::vector<uint16_t> ids;
    while (!text.empty()) {
        const auto delimiter = text.find(',');
        auto token = text.substr(0, delimiter);
        const auto start = token.find_first_not_of(" \t");
        if (start == std::string_view::npos) return std::nullopt;
        token = token.substr(start, token.find_last_not_of(" \t") - start + 1);
        uint16_t id = 0;
        const auto parsed = std::from_chars(token.data(), token.data() + token.size(), id);
        if (parsed.ec != std::errc() || parsed.ptr != token.data() + token.size() ||
            id == 0 || id == game::kEmptySlot || id == kChargedCounter || id == kDepletedCounter ||
            std::ranges::find(ids, id) != ids.end() || ids.size() == 32) {
            return std::nullopt;
        }
        ids.push_back(id);
        if (delimiter == std::string_view::npos) break;
        text.remove_prefix(delimiter + 1);
        if (text.empty()) return std::nullopt;
    }
    return ids;
}

bool isWearing(const Bot& bot, uint16_t item, size_t slot) {
    const auto* player = bot.localPlayer();
    return bot.inventory().equipped(slot) == item ||
           (player != nullptr && std::ranges::find(player->clothing, item) != player->clothing.end());
}

/// The server's own word that the item is worn. `Bot::wear` updates the local
/// inventory optimistically, so `isWearing` alone can say "equipped" before the
/// server has accepted the clothing change and the counter starts emitting.
bool wornOnPlayer(const Bot& bot, uint16_t item) {
    const auto clothing = bot.players().clothingSnapshot(bot.localPlayerNetId());
    return clothing && std::ranges::find(*clothing, item) != clothing->end();
}

size_t equipmentSlot(const Bot& bot, uint16_t item) {
    const auto* definition = bot.items() != nullptr ? bot.items()->find(item) : nullptr;
    return definition != nullptr
               ? std::min<size_t>(definition->clothingType, game::kEquipmentSlots - 1)
               : 0;
}

int64_t distanceSquared(int32_t dx, int32_t dy) {
    return static_cast<int64_t>(dx) * dx + static_cast<int64_t>(dy) * dy;
}

} // namespace

const char* toString(GeigerArea area) {
    switch (area) {
    case GeigerArea::Red: return "red";
    case GeigerArea::Yellow: return "yellow";
    case GeigerArea::Green: return "green";
    case GeigerArea::RapidGreen: return "rapid_green";
    case GeigerArea::Prize: return "prize";
    }
    return "unknown";
}

std::optional<GeigerSignal> decodeGeigerSignal(const protocol::GameUpdatePacket& packet,
                                               uint64_t now) {
    // Nxrth identifies the Geiger particle with animation 114, a second
    // marker in vector Y2, and a color index in vector X2.
    if ((packet.packetType() != protocol::packetType::kSendParticleEffect &&
         packet.packetType() != protocol::packetType::kSendParticleEffectV2) ||
        packet.animationType() != 114 || !(std::abs(packet.vectorY2() - 114.0f) < 0.01f)) {
        return std::nullopt;
    }
    const float color = std::round(packet.vectorX2());
    if (!(color >= 0 && color <= 3 && std::abs(packet.vectorX2() - color) < 0.01f)) {
        return std::nullopt;
    }
    const float x = std::round((packet.vectorX() - 10.0f) / 32.0f);
    const float y = std::round((packet.vectorY() - 17.0f) / 32.0f);
    if (!(packet.vectorX() >= 10.0f && packet.vectorY() >= 17.0f &&
          x >= 0 && x <= 65535 && y >= 0 && y <= 65535)) {
        return std::nullopt;
    }
    constexpr std::array areas{GeigerArea::Red, GeigerArea::Yellow, GeigerArea::Green,
                               GeigerArea::Prize};
    return GeigerSignal{static_cast<int32_t>(x), static_cast<int32_t>(y),
                        areas[static_cast<size_t>(color)], now};
}

AutoGeigerTask::AutoGeigerTask(BotConfig::AutoGeigerSettings settings)
    : settings_(std::move(settings)) {
    settings_.huntWorld = upperWorld(std::move(settings_.huntWorld));
    settings_.pickupWorld = upperWorld(std::move(settings_.pickupWorld));
    settings_.lootWorld = upperWorld(std::move(settings_.lootWorld));
}

core::Status AutoGeigerTask::validate(const BotConfig::AutoGeigerSettings& settings) {
    const auto validWorld = [](std::string_view world) {
        return world.size() <= 32 && std::ranges::all_of(world, worldCharacter);
    };
    if (settings.huntWorld.empty() || !validWorld(settings.huntWorld) ||
        !validWorld(settings.pickupWorld) || !validWorld(settings.lootWorld)) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "Enter a hunt world. World names accept up to 32 letters and digits.");
    }
    const auto ids = rewardIds(settings.lootItemIds);
    if (!ids || settings.lootWorld.empty() != ids->empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "Set both a loot world and unique, comma-separated loot item IDs, or leave both empty. Counter IDs are excluded.");
    }
    if (settings.rechargeMinutes < 1 || settings.rechargeMinutes > 60) {
        return Error(ErrorCode::INVALID_ARGUMENT, "Recharge must be between 1 and 60 minutes.");
    }
    return Status::ok();
}

core::Status AutoGeigerTask::start(Bot& bot) {
    const auto valid = validate(settings_);
    if (!valid.isOk()) return valid;
    if (!isOnline(bot.state()) || bot.configSnapshot().startPaused) {
        return Error(ErrorCode::BOT_INVALID_STATE, "Connect and resume the bot to start AutoGeiger.");
    }
    const auto ids = rewardIds(settings_.lootItemIds);
    for (const auto id : *ids) rewards_.push_back(Reward{id});
    chargeWaitSinceMs_ = 0;
    chargeEquipSent_ = false;
    bot.stopWalk();
    return Status::ok();
}

TaskState AutoGeigerTask::fail(Bot& bot, const char* reason) const {
    bot.log(core::LogLevel::Warn, "AutoGeiger: %s", reason);
    bot.setActivity(ActivityState::Idle);
    return TaskState::Failed;
}

TaskState AutoGeigerTask::travel(Bot& bot, std::string_view world, uint64_t now) {
    if (bot.state() != BotState::InWorld || bot.world().name() != world) {
        if (warpAttempts_ == 3) return fail(bot, "Could not reach the configured world.");
        const auto status = bot.warpForAutomation(world);
        if (pacedOut(status)) {
            actionAt_ = now + 500;
        } else {
            ++warpAttempts_;
            actionAt_ = now + kWorldTravelMs;
        }
        return TaskState::Waiting;
    }
    warpAttempts_ = 0;
    return TaskState::Running;
}

TaskState AutoGeigerTask::prepare(Bot& bot, uint64_t now) {
    const auto& inventory = bot.inventory();
    if (!inventory.has(kChargedCounter) && !inventory.has(kDepletedCounter)) {
        return pickup(bot, now);
    }
    pickupDeadline_ = 0;
    if (const auto arrived = travel(bot, settings_.huntWorld, now); arrived != TaskState::Running) {
        return arrived;
    }
    const auto* player = bot.localPlayer();
    if (player == nullptr) return TaskState::Waiting;

    if (!inventory.has(kChargedCounter)) {
        // Only a dead counter: it recharges while it is worn, which takes
        // minutes. The old loop waited forever with no deadline and no reason.
        if (chargeWaitSinceMs_ == 0) chargeWaitSinceMs_ = now;
        const uint64_t chargeLimit =
            static_cast<uint64_t>(settings_.rechargeMinutes) * 60000 + 60000;
        if (now - chargeWaitSinceMs_ >= chargeLimit) {
            return fail(bot, "The dead counter did not recharge. Supply a charged Geiger Counter.");
        }
        const size_t slot = equipmentSlot(bot, kDepletedCounter);
        if (!isWearing(bot, kDepletedCounter, slot)) {
            const auto status = bot.wear(kDepletedCounter, slot);
            if (pacedOut(status)) return TaskState::Waiting;
            if (!status.isOk()) return fail(bot, "Could not equip the depleted counter.");
        }
        actionAt_ = now + 1000;
        return TaskState::Waiting;
    }
    chargeWaitSinceMs_ = 0;
    if (now < rechargeUntil_) return TaskState::Waiting;
    const size_t slot = equipmentSlot(bot, kChargedCounter);
    if (!wornOnPlayer(bot, kChargedCounter)) {
        // Wait for the server's clothing echo, not the optimistic inventory
        // state: the search used to start one tick after the wear and then
        // report "No Geiger readings" while the counter was not active yet.
        if (!chargeEquipSent_) {
            const auto status = bot.wear(kChargedCounter, slot);
            if (pacedOut(status)) return TaskState::Waiting;
            if (!status.isOk()) return fail(bot, "Could not equip the charged counter.");
            chargeEquipSent_ = true;
            chargeDeadline_ = now + 5000;
        } else if (now >= chargeDeadline_) {
            return fail(bot, "The server did not confirm the charged counter is worn.");
        }
        actionAt_ = now + 250;
        return TaskState::Waiting;
    }
    chargeEquipSent_ = false;
    const auto& world = bot.world().world();
    candidates_.clear();
    for (int32_t y = 0; y < world.height(); ++y) {
        for (int32_t x = 0; x < world.width(); ++x) {
            if (world.isWalkable(x, y)) candidates_.push_back(Point{x, y});
        }
    }
    if (candidates_.empty()) return fail(bot, "The hunt world has no walkable tiles.");
    for (auto& reward : rewards_) reward.baseline = inventory.countOf(reward.id);
    deadBeforeHunt_ = inventory.countOf(kDepletedCounter);
    mapGeneration_ = bot.worldGeneration();
    phase_ = Phase::Search;
    tried_.clear();
    quietProbes_ = 0;
    probeCount_ = 0;
    minSignalAt_ = now;
    lastSignalAt_ = now;
    target_ = Point{player->x, player->y};
    dwellUntil_ = now + kReadingMs;
    readAtProbe_ = false;
    bot.log(core::LogLevel::Info, "AutoGeiger: searching %s", settings_.huntWorld.c_str());
    return TaskState::Waiting;
}

TaskState AutoGeigerTask::pickup(Bot& bot, uint64_t now) {
    if (settings_.pickupWorld.empty()) {
        return fail(bot, "No counter in inventory. Supply a counter or set a pickup world.");
    }
    if (const auto arrived = travel(bot, settings_.pickupWorld, now); arrived != TaskState::Running) {
        return arrived;
    }
    if (pickupDeadline_ == 0) pickupDeadline_ = now + 30000;
    if (now >= pickupDeadline_) return fail(bot, "Counter pickup timed out; check world access, dropped counters and inventory capacity.");
    const uint16_t counters[]={kChargedCounter,kDepletedCounter};
    const auto result=pickupMaterials(bot,counters);
    if(result.hasError()) return fail(bot,"Could not retrieve a counter from the pickup world.");
    actionAt_=now+(result.value()==MaterialPickup::Requested?1200:250);
    return TaskState::Waiting;
}

uint32_t AutoGeigerTask::pointKey(Point point) {
    return (static_cast<uint32_t>(point.x) << 16) | static_cast<uint32_t>(point.y);
}

void AutoGeigerTask::observe(const GeigerSignal& signal) {
    int32_t minimum = 0;
    int32_t maximum = 0;
    switch (signal.area) {
    case GeigerArea::Red: minimum = 14; maximum = 31; break;
    case GeigerArea::Yellow: minimum = 6; maximum = 16; break;
    case GeigerArea::Green: minimum = 3; maximum = 9; break;
    case GeigerArea::RapidGreen: maximum = 5; break;
    case GeigerArea::Prize: return;
    }
    const auto matches = [&](Point point) {
        const auto distance = distanceSquared(point.x - signal.x, point.y - signal.y);
        return distance >= minimum * minimum && distance <= maximum * maximum;
    };
    // One inconsistent reading must not erase every candidate.
    if (std::ranges::any_of(candidates_, matches)) {
        std::erase_if(candidates_, [&](Point point) { return !matches(point); });
    }
}

std::optional<AutoGeigerTask::Point> AutoGeigerTask::chooseProbe(Point position) const {
    std::optional<Point> best;
    double bestScore = -1e9;
    const size_t stride = std::max<size_t>(1, candidates_.size() / 64);
    for (size_t i = 0; i < candidates_.size(); i += stride) {
        const Point probe = candidates_[i];
        if (tried_.contains(pointKey(probe))) continue;
        double score = -std::sqrt(static_cast<double>(
            distanceSquared(probe.x - position.x, probe.y - position.y)));
        if (candidates_.size() > 16) {
            std::array<int, 5> bands{};
            size_t observations = 0;
            for (size_t j = 0; j < candidates_.size(); j += stride) {
                const Point candidate = candidates_[j];
                const auto d = distanceSquared(candidate.x - probe.x, candidate.y - probe.y);
                ++bands[d <= 16 ? 0 : d <= 56 ? 1 : d <= 225 ? 2 : d <= 900 ? 3 : 4];
                ++observations;
            }
            score -= 48.0 * *std::ranges::max_element(bands) / static_cast<double>(observations);
        }
        if (score > bestScore) {
            bestScore = score;
            best = probe;
        }
    }
    return best;
}

void AutoGeigerTask::beginRewardWait(uint64_t now) {
    phase_ = Phase::SettleReward;
    actionAt_ = now + 2500;
    rechargeUntil_ = now + static_cast<uint64_t>(settings_.rechargeMinutes) * 60000;
}

TaskState AutoGeigerTask::search(Bot& bot, uint64_t now) {
    if (bot.state() != BotState::InWorld || bot.worldGeneration() != mapGeneration_ ||
        bot.world().name() != settings_.huntWorld) {
        phase_ = Phase::Prepare;
        return TaskState::Waiting;
    }
    const auto* player = bot.localPlayer();
    if (player == nullptr) return TaskState::Waiting;
    if (bot.inventory().countOf(kDepletedCounter) > deadBeforeHunt_) {
        beginRewardWait(now);
        return TaskState::Waiting;
    }
    if (const auto signal = bot.lastGeigerSignal(); signal && signal->atMs > lastSignalAt_) {
        lastSignalAt_ = signal->atMs;
        if (signal->area == GeigerArea::Prize) {
            if (signal->x == player->x && signal->y == player->y) {
                beginRewardWait(now);
                return TaskState::Waiting;
            }
        }
        // A reading counts while walking too. The counter emits as the player
        // moves, and the old code only listened during the 4.5 s standstill at
        // a probe, so a counter that beeped between probes produced "No Geiger
        // readings" (live 02:37:59). The signal's tile is the reading tile.
        if (signal->atMs >= minSignalAt_) {
            observe(*signal);
            readAtProbe_ = true;
        }
    }
    if (dwellUntil_ != 0) {
        if (now < dwellUntil_) return TaskState::Waiting;
        quietProbes_ = readAtProbe_ ? 0 : quietProbes_ + 1;
        readAtProbe_ = false;
        if (quietProbes_ >= 6) {
            return fail(bot, "No Geiger readings. Check that the charged counter is worn and active.");
        }
        target_.reset();
        dwellUntil_ = 0;
    }
    if (!target_) {
        target_ = chooseProbe(Point{player->x, player->y});
        if (!target_ || probeCount_ == 70) {
            return fail(bot, "Search exhausted. Use a clear, walkable hunt world and restart.");
        }
        tried_.insert(pointKey(*target_));
        ++probeCount_;
    }
    const auto walked = bot.walkTo(target_->x, target_->y);
    if (walked.isOk()) {
        minSignalAt_ = now + 400;
        dwellUntil_ = now + kReadingMs;
        // readAtProbe_ is not cleared here: a reading that arrived while the
        // bot was walking toward this probe still counts at the next quiet
        // check. Clearing it made the walk's readings invisible.
    } else if (!pacedOut(walked) && walked.error().code() != ErrorCode::BOT_PATH_INVALIDATED) {
        target_.reset();
    }
    actionAt_ = now + 120;
    return TaskState::Waiting;
}

TaskState AutoGeigerTask::deposit(Bot& bot, uint64_t now) {
    if (const auto arrived = travel(bot, settings_.lootWorld, now); arrived != TaskState::Running) {
        return arrived;
    }
    if (bot.localPlayer() == nullptr) return TaskState::Waiting;
    const auto reward = std::ranges::find_if(rewards_, [](const Reward& r) { return r.amount > 0; });
    if (reward == rewards_.end()) {
        phase_ = Phase::Recharge;
        return TaskState::Waiting;
    }
    const uint32_t count = bot.inventory().countOf(reward->id);
    if (beforeDrop_) {
        if (dropAmount_ <= *beforeDrop_ && count <= *beforeDrop_ - dropAmount_) {
            reward->amount = 0;
            beforeDrop_.reset();
            dropAmount_ = 0;
            return TaskState::Waiting;
        }
        if (now >= dropDeadline_) return fail(bot, "Geiger reward deposit was not fully confirmed; keeping the remaining items.");
        actionAt_ = now + 100;
        return TaskState::Waiting;
    }
    const uint32_t gained = count > reward->baseline ? count - reward->baseline : 0;
    if (gained == 0) {
        reward->amount = 0;
        return TaskState::Waiting;
    }
    const auto amount = std::min(gained, reward->amount);
    const auto result = bot.dropProtected(reward->id, amount);
    if (pacedOut(result)) return TaskState::Waiting;
    if (!result.isOk()) return fail(bot, "Could not deposit the Geiger reward.");
    beforeDrop_ = count;
    dropAmount_ = amount;
    dropDeadline_ = now + 10000;
    actionAt_ = now + 100;
    return TaskState::Waiting;
}

TaskState AutoGeigerTask::update(Bot& bot, uint64_t now) {
    if (stopped_.load()) return TaskState::Cancelled;
    if (now < actionAt_ || !isOnline(bot.state()) || !bot.inventoryReceived() ||
        bot.state() == BotState::EnteringWorld || bot.state() == BotState::ChangingSubserver) {
        return TaskState::Waiting;
    }
    switch (phase_) {
    case Phase::Prepare: return prepare(bot, now);
    case Phase::Search: return search(bot, now);
    case Phase::SettleReward: {
        std::vector<std::pair<uint16_t, uint32_t>> gained;
        for (auto& reward : rewards_) {
            const uint32_t count = bot.inventory().countOf(reward.id);
            reward.amount = count > reward.baseline ? count - reward.baseline : 0;
            if (reward.amount > 0) gained.emplace_back(reward.id, reward.amount);
        }
        if (const auto& fleet = bot.fleet()) fleet->recordGeigerFind(gained);
        phase_ = gained.empty() ? Phase::Recharge : Phase::Deposit;
        bot.log(core::LogLevel::Info, "AutoGeiger: reward found; recharge cycle started.");
        return TaskState::Waiting;
    }
    case Phase::Deposit: return deposit(bot, now);
    case Phase::Recharge:
        return prepare(bot, now);
    }
    return TaskState::Waiting;
}

void AutoGeigerTask::stop(Bot& bot) {
    stopped_.store(true);
    if (beforeDrop_) {
        const auto reward=std::ranges::find_if(rewards_,[](const Reward& value){return value.amount>0;});
        if (reward!=rewards_.end()) bot.cancelProtectedDrop(reward->id);
    }
    bot.stopRetryingAutomationWarp(settings_.huntWorld);
    bot.stopRetryingAutomationWarp(settings_.pickupWorld);
    bot.stopRetryingAutomationWarp(settings_.lootWorld);
    bot.stopWalk();
    bot.setActivity(ActivityState::Idle);
}

} // namespace zephyr::bot
