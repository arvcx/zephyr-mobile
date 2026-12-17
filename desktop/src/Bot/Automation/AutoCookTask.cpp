#include "Bot/Automation/AutoCookTask.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <limits>

#include "Bot/Pathfinding/Pathfinder.hpp"

#include "Game/Players/Player.hpp"

namespace zephyr::bot {
namespace {

using game::cooking::Heat;
using game::cooking::Timing;
constexpr uint64_t kResponseMs = 5000;
constexpr uint64_t kLaunchGuardMs = 1500;
constexpr uint64_t kTravelMs = 35000;
constexpr uint64_t kRestockMs = 60000;
constexpr uint64_t kPositionMs = 60000;
constexpr uint64_t kCollectRetryMs = 1500;

} // namespace

AutoCookTask::AutoCookTask(BotConfig::CookingSettings settings) : settings_(std::move(settings)),
      runs_(settings_.ovens.size()) {
    for (const auto& position : settings_.ovens) progress_.ovens.push_back({position});
}

AutoCookTask::Progress AutoCookTask::progress() const {
    const std::lock_guard lock(mutex_);
    return progress_;
}

std::string AutoCookTask::heatReply(const DialogRequest& dialog, Position oven, uint16_t item, Heat heat) {
    if (dialog.name != "oven") return {};
    const auto embedded = [&dialog](std::string_view key, int32_t expected) {
        const std::string value = std::to_string(expected);
        return std::ranges::any_of(dialog.embedded, [&](const auto& entry) {
            return entry.first == key && (entry.second == value || entry.second == value + "|");
        });
    };
    if (!embedded("tilex", oven.first) || !embedded("tiley", oven.second) ||
        !embedded("cookthis", item)) return {};
    const char* button = heat == Heat::High ? "high" : heat == Heat::Medium ? "med" : "low";
    if (!std::ranges::any_of(dialog.buttons, [&](const auto& b) { return b.id == button; })) return {};
    return "tilex|" + std::to_string(oven.first) + "|\ntiley|" + std::to_string(oven.second) +
        "|\ncookthis|" + std::to_string(item) + "|\nbuttonClicked|" + button + "\n\ndisplay_timer|1";
}

core::Status AutoCookTask::start(Bot& bot) {
    const std::lock_guard lock(mutex_);
    const auto reject = [&](const char* reason) {
        progress_.status = reason;
        progress_.finished = true;
        return Status(Error(ErrorCode::INVALID_ARGUMENT, reason));
    };
    if (!bot.hasWorld() || bot.state() != BotState::InWorld || bot.world().name() != settings_.world ||
        bot.localPlayer() == nullptr || !bot.inventoryReceived())
        return reject("Join the oven world and wait for inventory.");
    const auto config = bot.configSnapshot();
    if (config.startPaused) return reject("Resume the bot before cooking.");
    pathfindingMaxNodes_ = config.pathfindingMaxNodes;
    if (!settings_.outputWorld.empty()) {
        output_ = settings_.outputWorld;
        if (!BotConfig::AutoBuyPackSettings::validStorageWorld(output_))
            return reject("Enter a valid food storage world.");
        std::ranges::transform(output_, output_.begin(), [](unsigned char c) {
            return static_cast<char>(std::toupper(c));
        });
        if (output_ == settings_.world) return reject("Food storage must differ from the cooking world.");
    }
    if (!settings_.storageWorld.empty()) {
        storage_ = settings_.storageWorld;
        if (storage_.size() > 32 || !std::ranges::all_of(storage_, [](unsigned char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
            })) return reject("Enter a valid storage world name.");
        std::ranges::transform(storage_, storage_.begin(), [](unsigned char c) {
            return static_cast<char>(std::toupper(c));
        });
        if (storage_ == settings_.world) return reject("Storage and cooking worlds must differ.");
    }
    if ((settings_.cookX < 0) != (settings_.cookY < 0))
        return reject("Enter both cooking coordinates.");
    if (settings_.cookX >= 0) {
        cookPosition_ = {settings_.cookX, settings_.cookY};
        if (!bot.world().world().isWalkable(cookPosition_.first, cookPosition_.second))
            return reject("The cooking position is not walkable.");
    } else if (!storage_.empty() || !output_.empty()) {
        const auto* player = bot.localPlayer();
        if (player == nullptr) return reject("Wait for the bot to spawn.");
        cookPosition_ = {player->x, player->y};
    }
    if (stopped_) return reject("Cooking was cancelled.");
    if (settings_.ovens.empty() || settings_.ovens.size() > BotConfig::CookingSettings::kMaxOvens)
        return reject("Select at least one oven.");
    const auto catalogue = game::cooking::catalogue();
    const auto recipe = std::ranges::find(catalogue, std::string_view(settings_.recipe),
                                           &game::cooking::Recipe::name);
    if (recipe == catalogue.end() || bot.items() == nullptr) return reject("Choose a known recipe.");
    if (std::ranges::any_of(recipe->ingredients, [](const auto& i) { return i.timing == Timing::Intermediate; }))
        return reject("Salsa recipes need verification of the in-oven combination.");

    const auto stock = game::cooking::inspectStock(*recipe, *bot.items(), bot.inventory(), settings_.seasoning);
    if (!stock.allItemsResolved) return reject("Some recipe items are missing from the item catalogue.");
    const auto heat = static_cast<Heat>(settings_.heat);
    duration_ = game::cooking::millisecondsAtHeat(recipe->finishLowMs, heat);
    for (const auto& line : stock.ingredients) {
        const auto& ingredient = *line.ingredient;
        const auto at = ingredient.timing == Timing::Timed
            ? game::cooking::millisecondsAtHeat(ingredient.lowMs, heat) : duration_ / 3;
        for (uint32_t n = 0; n < ingredient.quantity; ++n) insertions_.push_back({line.id, at});
    }
    std::stable_sort(insertions_.begin(), insertions_.end(),
                     [](const auto& a, const auto& b) { return a.atMs < b.atMs; });
    if (insertions_.empty() || insertions_.front().atMs != 0) return reject("Recipe has no first ingredient.");
    resultItems_ = stock.outputIds;
    for (const auto name : {"Disgusting Mess", "Bland Mush"}) {
        if (const auto* item = bot.items()->find(name); item != nullptr && item->id <= UINT16_MAX)
            failureItems_.push_back(static_cast<uint16_t>(item->id));
    }
    bot.stopWalk();
    generation_ = bot.worldGeneration();
    return Status::ok();
}

TaskState AutoCookTask::fail(Bot& bot, std::string message) {
    for (auto& oven : progress_.ovens) {
        if (oven.state == OvenProgress::State::Preparing || oven.state == OvenProgress::State::Cooking) {
            oven.state = OvenProgress::State::Failed;
            ++progress_.failed;
        }
    }
    progress_.status = std::move(message);
    progress_.finished = true;
    bot.log(core::LogLevel::Warn, "auto-cook: %s", progress_.status.c_str());
    return TaskState::Failed;
}

size_t AutoCookTask::batchSize(const Bot& bot) const {
    const size_t available = bot.serverInventoryCapacity();
    const size_t used = bot.inventory().usedSlots();
    return std::min(runs_.size(), available > used ? available - used : 0);
}

uint16_t AutoCookTask::missingIngredient(const Bot& bot, size_t cycles) const {
    for (const auto& insertion : insertions_) {
        const auto required = std::ranges::count(insertions_, insertion.item, &Insertion::item);
        if (bot.inventory().countOf(insertion.item) < static_cast<uint64_t>(required) * cycles)
            return insertion.item;
    }
    return 0;
}

TaskState AutoCookTask::travel(Bot& bot, uint64_t now, const std::string& source,
                             const std::string& target, Phase next) {
    if (expired(now)) return fail(bot, "Timed out joining " + target);
    const auto state = bot.state();
    if (!pendingWarp_.empty()) {
        if (state == BotState::InWorld && bot.worldGeneration() != generation_) {
            if (bot.world().name() != target) return fail(bot, "Joined an unexpected world.");
            if (bot.localPlayer() == nullptr || !bot.inventoryReceived()) return TaskState::Waiting;
            generation_ = bot.worldGeneration();
            pendingWarp_.clear();
            phase_ = next;
            waitUntil_ = now + kRestockMs;
            positionDeadline_ = 0;
            restockAt_ = 0;
        } else if (state != BotState::EnteringWorld && state != BotState::ChangingSubserver) {
            return fail(bot, "Could not join " + target);
        }
        return TaskState::Waiting;
    }
    if (state != BotState::InWorld || bot.worldGeneration() != generation_ ||
        bot.world().name() != source) return fail(bot, "World changed before restocking.");
    const auto sent = bot.warpForAutomation(target);
    if (pacedOut(sent)) return TaskState::Waiting;
    if (!sent.isOk()) return fail(bot, sent.error().toString());
    pendingWarp_ = target;
    return TaskState::Waiting;
}

TaskState AutoCookTask::deposit(Bot& bot, uint64_t now) {
    if (bot.state() != BotState::InWorld || bot.worldGeneration() != generation_ ||
        bot.world().name() != output_) return fail(bot, "Left the food storage world.");
    if (outputs_.empty()) {
        phase_ = Phase::ReturnFromOutput;
        progress_.status = "Returning to " + settings_.world;
        waitUntil_ = now + kTravelMs;
        return TaskState::Waiting;
    }
    const auto item = outputs_.begin()->first;
    const auto held = bot.inventory().countOf(item);
    if (depositCount_ != 0) {
        if (held > depositBefore_ - depositCount_)
            return expired(now) ? fail(bot, "Food drop was not confirmed.") : TaskState::Waiting;
        outputs_.erase(item);
        depositCount_ = 0;
        waitUntil_ = now + kRestockMs;
    } else if (held == 0) {
        outputs_.erase(item);
    } else {
        if (expired(now)) return fail(bot, "Food deposit timed out.");
        const auto count = std::min(held, outputs_.begin()->second);
        const auto sent = bot.dropProtected(item, count);
        if (pacedOut(sent) || (!sent.isOk() && sent.error().code() == ErrorCode::ALREADY_RUNNING))
            return TaskState::Waiting;
        if (!sent.isOk()) return fail(bot, sent.error().toString());
        depositBefore_ = held;
        depositCount_ = count;
        waitUntil_ = now + 12000;
    }
    return TaskState::Waiting;
}

TaskState AutoCookTask::stock(Bot& bot, uint64_t now) {
    if (bot.state() != BotState::InWorld || bot.worldGeneration() != generation_ ||
        bot.world().name() != storage_) return fail(bot, "Left the ingredient storage world.");
    const uint16_t missing = missingIngredient(bot, batchRemaining_);
    const auto bagUsed = bot.inventory().usedSlots();
    if (missing == 0 || expired(now) ||
        (bagUsed >= bot.serverInventoryCapacity() && !bot.inventory().has(missing))) {
        if (missing != 0) {
            while (batchRemaining_ > 1 && missingIngredient(bot, batchRemaining_) != 0) --batchRemaining_;
            if (const auto stillMissing = missingIngredient(bot); stillMissing != 0) {
                restockError_ = "Could not restock " + bot.items()->nameOf(stillMissing);
                retryStorageAt_ = now + 60000;
            }
        }
        phase_ = Phase::Return;
        progress_.status = "Returning to " + settings_.world;
        waitUntil_ = now + kTravelMs;
        return TaskState::Waiting;
    }
    if (now < restockAt_) return TaskState::Waiting;
    const auto result=pickupMaterials(bot,std::span{&missing,1});
    if(result.hasError()) return fail(bot,result.error().toString());
    restockAt_=now+(result.value()==MaterialPickup::Requested?kCollectRetryMs:250);
    return TaskState::Waiting;
}

TaskState AutoCookTask::update(Bot& bot, uint64_t now) {
    const std::lock_guard lock(mutex_);
    if (stopped_) return TaskState::Cancelled;
    if (phase_ == Phase::ToStorage) return travel(bot, now, settings_.world, storage_, Phase::Stock);
    if (phase_ == Phase::Stock) return stock(bot, now);
    if (phase_ == Phase::Return) return travel(bot, now, storage_, settings_.world, Phase::Prepare);
    if (phase_ == Phase::ToOutput) return travel(bot, now, settings_.world, output_, Phase::Deposit);
    if (phase_ == Phase::Deposit) return deposit(bot, now);
    if (phase_ == Phase::ReturnFromOutput) return travel(bot, now, output_, settings_.world, Phase::Prepare);
    if (bot.state() != BotState::InWorld || bot.worldGeneration() != generation_ ||
        bot.world().name() != settings_.world || bot.localPlayer() == nullptr)
        return fail(bot, "World or connection changed. Check the oven before restarting.");

    if (phase_ == Phase::Cooking) return cook(bot, now);

    if (!restockError_.empty()) {
        if (missingIngredient(bot) != 0 && now < retryStorageAt_) {
            progress_.status = restockError_;
            return TaskState::Waiting;
        }
        restockError_.clear();
        batchRemaining_ = 0;
    }
    if (batchRemaining_ == 0) batchRemaining_ = batchSize(bot);
    if (batchRemaining_ == 0) {
        progress_.status = "Waiting for a free inventory slot";
        return TaskState::Waiting;
    }
    if (storage_.empty()) {
        while (batchRemaining_ > 1 && missingIngredient(bot, batchRemaining_) != 0) --batchRemaining_;
    }
    if (const auto missing = missingIngredient(bot, batchRemaining_); missing != 0) {
        if (storage_.empty()) {
            progress_.status = "Waiting for " + bot.items()->nameOf(missing);
            batchRemaining_ = 0;
            return TaskState::Waiting;
        }
        phase_ = Phase::ToStorage;
        progress_.status = "Restocking in " + storage_;
        waitUntil_ = now + kTravelMs;
        return TaskState::Waiting;
    }
    if (cookPosition_.first >= 0) {
        const auto* player = bot.localPlayer();
        if (player == nullptr) return fail(bot, "The bot lost its cooking position.");
        if (Position{player->x, player->y} != cookPosition_) {
            if (positionDeadline_ == 0) positionDeadline_ = now + kPositionMs;
            if (now >= positionDeadline_) return fail(bot, "Cooking position could not be reached.");
            progress_.status = "Moving to cook position";
            if (now < bot.pacer().readyAt(ActionKind::Walk)) return TaskState::Waiting;
            const auto path = Pathfinder::findDirectional(bot.world().world(), player->x, player->y,
                cookPosition_.first, cookPosition_.second, pathfindingMaxNodes_);
            if (!path.hasValue() || path.value().nodes.size() < 2 ||
                path.value().nodes.back().x != cookPosition_.first ||
                path.value().nodes.back().y != cookPosition_.second)
                return fail(bot, "Cooking position could not be reached.");
            const auto& step = path.value().nodes[1];
            const auto sent = bot.moveTo(step.x, step.y);
            if (!sent.isOk() && !pacedOut(sent)) return fail(bot, sent.error().toString());
            return TaskState::Waiting;
        }
        positionDeadline_ = 0;
    }
    for (size_t i = 0; i < batchRemaining_; ++i) {
        const size_t index = (nextOven_ + i) % runs_.size();
        runs_[index] = {};
    }
    phase_ = Phase::Cooking;
    return cook(bot, now);
}

TaskState AutoCookTask::cook(Bot& bot, uint64_t now) {
    using State = OvenProgress::State;
    const auto tileAt = [&](size_t index) {
        const auto [x, y] = progress_.ovens[index].position;
        const auto& world = bot.world().world();
        const auto guard = world.readGuard();
        return world.tileAt(x, y);
    };
    const auto valid = [&](const game::Tile& tile) {
        return bot.items() != nullptr && game::cooking::isSupportedOven(tile, *bot.items());
    };
    const auto counts = [&](const auto& items) {
        std::vector<uint32_t> result;
        for (const auto item : items) result.push_back(bot.inventory().countOf(item));
        return result;
    };
    const auto increased = [&](const auto& items, const auto& before) {
        for (size_t i = 0; i < items.size(); ++i) {
            if (bot.inventory().countOf(items[i]) > before[i]) return true;
        }
        return false;
    };

    progress_.fraction = 0.0f;
    progress_.remainingMs = 0;
    size_t active = 0;
    for (size_t i = 0; i < runs_.size(); ++i) {
        const auto& run = runs_[i];
        auto& oven = progress_.ovens[i];
        if (run.phase == OvenPhase::Queued || run.phase == OvenPhase::Done) continue;
        const auto elapsed = run.startedAt == 0 ? 0 : std::min<uint64_t>(duration_, now - run.startedAt);
        oven.remainingMs = duration_ - static_cast<uint32_t>(elapsed);
        oven.fraction = static_cast<float>(elapsed) / static_cast<float>(duration_);
        progress_.remainingMs = std::max(progress_.remainingMs, oven.remainingMs);
        progress_.fraction += oven.fraction;
        ++active;
    }
    if (active > 0) progress_.fraction /= static_cast<float>(active);

    if (pending_) {
        const size_t i = *pending_;
        auto& run = runs_[i];
        auto& oven = progress_.ovens[i];
        const auto tile = tileAt(i);
        if (!valid(tile)) return fail(bot, "Selected oven is missing or unsupported.");
        switch (run.phase) {
        case OvenPhase::Heat: {
            const auto dialog = bot.lastDialog();
            if (dialog.sequence <= run.dialogSequence) break;
            const auto reply = heatReply(dialog, oven.position, insertions_.front().item,
                                         static_cast<Heat>(settings_.heat));
            if (reply.empty()) return fail(bot, "Unexpected oven dialog.");
            const auto sent = bot.replyToWrenchDialog(dialog.sequence, reply, ActionKind::Dialog);
            if (pacedOut(sent)) break;
            if (!sent.isOk()) return fail(bot, sent.error().toString());
            // Later requests share the same connection. Anchor their send times
            // to the heat reply's send time so inbound delay is not added twice.
            run.startedAt = now;
            run.deadline = now + kResponseMs;
            run.phase = OvenPhase::Confirm;
            return TaskState::Waiting;
        }
        case OvenPhase::Confirm:
            if (tile.ovenIngredientCount == run.ingredientCount + 1 &&
                bot.inventory().countOf(insertions_[run.step].item) < run.before) {
                ++run.step;
                run.ingredientCount = tile.ovenIngredientCount;
                run.phase = run.step < insertions_.size() ? OvenPhase::Insert : OvenPhase::Finish;
                oven.state = State::Cooking;
                pending_.reset();
            }
            break;
        case OvenPhase::Result:
            if (tile.ovenIngredientCount == 0) {
                const bool succeeded = increased(resultItems_, resultCounts_);
                if (succeeded || increased(failureItems_, failureCounts_)) {
                    oven.state = succeeded ? State::Completed : State::Failed;
                    oven.remainingMs = 0;
                    oven.fraction = 1.0f;
                    run.phase = OvenPhase::Done;
                    if (succeeded) {
                        ++progress_.succeeded;
                        if (!output_.empty()) {
                            for (size_t result = 0; result < resultItems_.size(); ++result) {
                                const auto id = resultItems_[result];
                                const auto held = bot.inventory().countOf(id);
                                if (held > resultCounts_[result]) outputs_[id] += held - resultCounts_[result];
                            }
                        }
                    } else ++progress_.failed;
                    pending_.reset();
                    --batchRemaining_;
                    if (batchRemaining_ == 0) {
                        phase_ = outputs_.empty() ? Phase::Prepare : Phase::ToOutput;
                        progress_.status = outputs_.empty() ? "Preparing next batch" : "Storing cooked food";
                        waitUntil_ = now + kTravelMs;
                        progress_.remainingMs = 0;
                        return TaskState::Waiting;
                    }
                }
            }
            break;
        default: return fail(bot, "Unexpected cooking state.");
        }
        if (pending_) {
            if (now >= run.deadline) return fail(bot, "Oven did not confirm the cooking action.");
            return TaskState::Waiting;
        }
    }

    std::optional<size_t> next;
    uint64_t due = std::numeric_limits<uint64_t>::max();
    size_t cooking = 0;
    for (size_t i = 0; i < runs_.size(); ++i) {
        const auto& run = runs_[i];
        if (run.phase != OvenPhase::Insert && run.phase != OvenPhase::Finish) continue;
        ++cooking;
        const auto at = run.startedAt + (run.phase == OvenPhase::Finish ? duration_ : insertions_[run.step].atMs);
        if (at < due) {
            next = i;
            due = at;
        }
    }
    const uint64_t tolerance = game::cooking::millisecondsAtHeat(2000, static_cast<Heat>(settings_.heat));
    if (next && now >= due) {
        auto& run = runs_[*next];
        const auto [x, y] = progress_.ovens[*next].position;
        const auto tile = tileAt(*next);
        if (!valid(tile) || tile.ovenIngredientCount != run.ingredientCount)
            return fail(bot, "Oven changed during cooking.");
        if (now - due > tolerance) {
            return fail(bot, "Missed cooking deadline at " + std::to_string(x) + "," + std::to_string(y) +
                " (" + std::to_string(now - due) + " ms late).");
        }
        const bool finishing = run.phase == OvenPhase::Finish;
        core::Status sent;
        if (finishing) {
            if (bot.inventory().usedSlots() >= bot.serverInventoryCapacity())
                return fail(bot, "Free an inventory slot for the cooking result.");
            resultCounts_ = counts(resultItems_);
            failureCounts_ = counts(failureItems_);
            sent = bot.punch(x, y, false);
        } else {
            const auto item = insertions_[run.step].item;
            run.before = bot.inventory().countOf(item);
            sent = bot.addOvenIngredient(x, y, item);
        }
        if (pacedOut(sent)) return TaskState::Waiting;
        if (!sent.isOk()) return fail(bot, sent.error().toString());
        run.phase = finishing ? OvenPhase::Result : OvenPhase::Confirm;
        run.deadline = now + kResponseMs;
        pending_ = next;
        progress_.status = finishing ? "Confirming cooking result" : "Adding ingredients";
        return TaskState::Waiting;
    }

    if (cooking < batchRemaining_ && (!next || due - now > kLaunchGuardMs)) {
        const auto tile = tileAt(nextOven_);
        if (!valid(tile) || tile.ovenIngredientCount != 0)
            return fail(bot, "Select empty, supported ovens.");
        auto& run = runs_[nextOven_];
        auto& oven = progress_.ovens[nextOven_];
        const auto first = insertions_.front().item;
        run.before = bot.inventory().countOf(first);
        run.dialogSequence = bot.lastDialog().sequence;
        const auto sent = bot.addOvenIngredient(oven.position.first, oven.position.second, first);
        if (pacedOut(sent)) return TaskState::Waiting;
        if (!sent.isOk()) return fail(bot, sent.error().toString());
        run.phase = OvenPhase::Heat;
        run.deadline = now + kResponseMs;
        oven.state = State::Preparing;
        oven.remainingMs = duration_;
        oven.fraction = 0.0f;
        pending_ = nextOven_;
        nextOven_ = (nextOven_ + 1) % runs_.size();
        progress_.status = "Waiting for oven heat dialog";
    }
    return TaskState::Waiting;
}

void AutoCookTask::stop(Bot& bot) {
    const std::lock_guard lock(mutex_);
    stopped_ = true;
    if (depositCount_ != 0 && !outputs_.empty()) bot.cancelProtectedDrop(outputs_.begin()->first);
    if (!pendingWarp_.empty()) bot.stopRetryingAutomationWarp(pendingWarp_);
    if (!progress_.finished) {
        progress_.finished = true;
        progress_.status = "Stopped. Check the oven before restarting.";
    }
}

} // namespace zephyr::bot
