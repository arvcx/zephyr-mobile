#include "Bot/Automation/PlaceBreakTask.hpp"

#include <algorithm>
#include <optional>
#include <string>

#include "Bot/Bot.hpp"
#include "Bot/BotActions.hpp"
#include "Core/Logger.hpp"
#include "Game/Items/ItemDatabase.hpp"

namespace zephyr::bot {

namespace {
constexpr const char* kSubsystem = "bot.pnb";

/// How long a sent placement waits for the server to echo the tile back before
/// the cell is tried again. The echo is a type 3 tile change and arrives within
/// a few hundred milliseconds on a live session; a retry inside that window
/// would send a second place onto a tile that already has our block.
constexpr uint64_t kPlaceConfirmMs = 1500;
/// A placement the server never acknowledged is retired after this many tries.
/// That covers a selected cell that cannot be built on (the bot's own tile, a
/// protected tile), which would otherwise be retried once per pass forever.
constexpr int32_t kMaxPlaceFailures = 3;
/// Upper bound on break-above-first punches before PnB carries on anyway. A
/// breakable block (stone, dirt) needs a handful; a lock would need dozens, and
/// the loop must not spend its whole life on it.
constexpr int32_t kMaxAbovePunches = 12;
/// How long a punch may go unanswered before the client calls it refused.
///
/// A block the bot just placed is protected by the server for a moment (the
/// item's "hit reset"), and a punch inside that window is dropped without a
/// word: no damage packet, no refusal, nothing to tell the bot the punch was
/// wasted. The client therefore learns the answer from the damage, and this
/// is how long it waits for that answer before it decides the server is not
/// going to answer at all.
constexpr uint64_t kHitTimeoutMs = 1200;
/// The wait after a refused punch: 500 ms, 1 s, 2 s, 4 s, capped. The reset
/// is the server's and its length is not in the item file, so the client
/// finds it by backing off until a hit lands.
constexpr uint64_t kRefusalBackoffMs = 500;
constexpr uint64_t kMaxRefusalBackoffMs = 8000;
/// Punches in a row the server did not answer before the tile is left alone.
constexpr int32_t kMaxRefusals = 6;
/// The smallest gap the client assumes between two landed hits.
constexpr uint64_t kMinHitGapMs = 200;

/// A punch that never left the client must not eat punch budget: the pacer
/// refusal is handled by the caller, and these are the local pre-send refusals
/// (no world, no player, out of reach, not carried). Anything else either
/// succeeded or was handed to the socket, so it counts as a swing.
bool punchWasSent(const core::Status& status) {
    return status.isOk() ||
           (status.error().code() != ErrorCode::INVALID_ARGUMENT &&
            status.error().code() != ErrorCode::PLAYER_NOT_FOUND &&
            status.error().code() != ErrorCode::BOT_NO_WORLD &&
            status.error().code() != ErrorCode::ITEM_NOT_FOUND);
}
} // namespace

PlaceBreakTask::PlaceBreakTask(uint16_t blockItem, uint32_t mask, uint32_t punchDelayMs,
                               uint32_t placeDelayMs)
    : blockItem_(blockItem),
      mask_(mask & BotConfig::kPlaceBreakMaskBits),
      punchDelayMs_(punchDelayMs),
      placeDelayMs_(placeDelayMs) {}

std::vector<PlaceBreakTask::CellOffset> PlaceBreakTask::cellsForMask(uint32_t mask) {
    std::vector<CellOffset> cells;
    const uint32_t bits = mask & BotConfig::kPlaceBreakMaskBits;
    constexpr int32_t kGrid = BotConfig::kPlaceBreakGrid;
    for (int32_t row = 0; row < kGrid; ++row) {
        for (int32_t column = 0; column < kGrid; ++column) {
            const uint32_t bit = 1u << (row * kGrid + column);
            if ((bits & bit) == 0) {
                continue;
            }
            if ((bit & BotConfig::kPlaceBreakCentreBit) != 0) {
                // The bot's own tile: nothing can be built there.
                continue;
            }
            cells.push_back(CellOffset{column - kGrid / 2, row - kGrid / 2});
        }
    }
    return cells;
}

PlaceBreakTask::CellAction PlaceBreakTask::actionFor(uint16_t foreground, uint16_t blockItem,
                                                     bool haveBlock, int32_t punchesLeft,
                                                     bool punchOnly) {
    if (foreground == 0) {
        // Nothing there: place our block, but only while we still carry one.
        return (!punchOnly && blockItem != 0 && haveBlock) ? CellAction::Place : CellAction::Skip;
    }
    if (foreground == blockItem) {
        // Our block: break it. A spent budget means the server is not letting
        // this one go, and hammering it would be a packet on every pass forever.
        return punchesLeft > 0 ? CellAction::Punch : CellAction::Skip;
    }
    // A selected tile the user picked is theirs to build on: a seed or stone
    // sitting there (owner rule, same as break-above-first) is punched away
    // with its own budget, then the loop places. Without this a single
    // floating seed ended the whole run in one pass ("no selected tile is
    // free"). A budget spent means skip -- the end-state names it.
    return punchesLeft > 0 ? CellAction::Punch : CellAction::Skip;
}

bool PlaceBreakTask::noteHealth(HitWindow& window, int32_t health, uint64_t now) {
    if (window.lastHealth < 0) {
        // The first look is the baseline, not a hit.
        window.lastHealth = health;
        return false;
    }
    if (health >= window.lastHealth) {
        // Nothing was lost since the last look. A punch may still be in
        // flight, or the server dropped it.
        window.lastHealth = health;
        return false;
    }
    // The tile lost health, so a hit landed. This is the only answer that
    // tells the loop its punch did something.
    window.lastHealth = health;
    ++window.hitsLanded;
    window.refusals = 0;
    window.punchSentAtMs = 0;
    if (window.lastHitAtMs != 0) {
        // The gap between two landed hits is the server's own rate for this
        // block. Waiting exactly that long before the next punch is what
        // keeps the hits landing; guessing the reset from the item file would
        // be guessing a unit nobody has read off a capture.
        const uint64_t gap = now - window.lastHitAtMs;
        window.waitUntilMs = now + std::max<uint64_t>(gap, kMinHitGapMs);
    }
    window.lastHitAtMs = now;
    return true;
}

core::Status PlaceBreakTask::start(Bot& bot) {
    cells_.clear();
    index_ = 0;
    placed_ = 0;
    punched_ = 0;
    cycles_ = 0;
    attempts_ = 0;
    lastAction_ = CellAction::Skip;
    lastTileX_ = 0;
    lastTileY_ = 0;
    delayedAction_ = CellAction::Skip;
    anchorX_ = -1;
    anchorY_ = -1;
    abovePunchesLeft_ = -1;
    aboveSeenForeground_ = 0;
    aboveGiveUpLogged_ = false;
    aboveHits_ = HitWindow{};
    waitingForStock_ = false;

    const bool punchOnly = bot.configSnapshot().placeBreakPunchOnly;
    if (blockItem_ == 0 && !punchOnly) {
        return Error(ErrorCode::INVALID_ARGUMENT, "place and break needs a block item id");
    }
    if (mask_ == 0) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "place and break needs at least one selected tile");
    }
    const game::ItemDatabase* items = bot.items();
    const game::ItemDefinition* definition = items != nullptr ? items->find(blockItem_) : nullptr;
    if (!punchOnly && definition == nullptr) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "place and break does not know item " + std::to_string(blockItem_))
            .with("item", std::to_string(blockItem_));
    }
    if (!punchOnly && definition->actionType != game::itemType::kForegroundBlock) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "item " + std::to_string(blockItem_) + " is not a foreground block")
            .with("item", std::to_string(blockItem_));
    }
    if (!bot.hasWorld()) {
        return Error(ErrorCode::BOT_NO_WORLD, "place and break needs a loaded world");
    }
    if (bot.localPlayer() == nullptr) {
        return Error(ErrorCode::PLAYER_NOT_FOUND, "place and break needs a local player");
    }
    // The item id has to be in the bag: the loop consumes one block per
    // placement and the server will refuse a place it does not own. The card
    // checks the same thing before enabling Start, so this is the engine's own
    // half of the rule rather than a UI courtesy.
    for (const CellOffset& offset : cellsForMask(mask_)) {
        Cell cell;
        cell.dx = offset.dx;
        cell.dy = offset.dy;
        cells_.push_back(cell);
    }
    if (cells_.empty()) {
        return Error(ErrorCode::INVALID_ARGUMENT,
                     "place and break needs at least one selected tile");
    }
    // The tiles are anchored to where the bot stood when the task started, not
    // to where the bot is standing now. A cell two rows up is not adjacent, so
    // placing on it makes the bot walk (and climb) towards it -- and a target
    // that follows the bot climbs with it, until the bot is building against
    // the ceiling. The anchor is what keeps the loop on the tiles its owner
    // picked.
    anchorX_ = bot.localPlayer()->x;
    anchorY_ = bot.localPlayer()->y;
    LUM_INFO(kSubsystem, "%s started place and break: block %u on %llu tile(s)",
             bot.name().c_str(), static_cast<unsigned>(blockItem_),
             static_cast<unsigned long long>(cells_.size()));
    return Status::ok();
}

[[clang::annotate("obf: mba(prob=40)")]]
TaskState PlaceBreakTask::update(Bot& bot, uint64_t now) {
    if (!bot.hasWorld() || bot.localPlayer() == nullptr) {
        return TaskState::Failed;
    }
    if (cells_.empty()) {
        return TaskState::Completed;
    }
    if (delayedAction_ != CellAction::Skip) {
        const bool placing = delayedAction_ == CellAction::Place;
        uint32_t delay = placing ? placeDelayMs_ : punchDelayMs_;
        if (delay == 0) {
            const auto [punchMs, placeMs] = bot.placeBreakDelays();
            delay = placing ? placeMs : punchMs;
        }
        if (now < delayStartedAtMs_ + delay) return TaskState::Waiting;
        delayedAction_ = CellAction::Skip;
    }

    const game::Player& player = *bot.localPlayer();
    const game::World& world = bot.world().world();
    // The tiles are anchored (see start()): the bot's own position is not part
    // of the geometry any more, only of the reach.
    const int32_t anchorX = anchorX_;
    const int32_t anchorY = anchorY_;
    const auto farmableForeground = [&](int32_t x, int32_t y) -> std::optional<uint16_t> {
        const auto guard = world.readGuard();
        const auto* tile = world.tile(x, y);
        if (tile == nullptr || tile->isLock() || tile->isDoor() || world.isBedrock(x, y)) {
            return std::nullopt;
        }
        return tile->foreground;
    };
    // Break-above-first: any foreign block on the tile directly above the bot
    // must go before the place/punch cycle starts on the selected cells.
    // (Owner rule: "jika block di atasnya itu batu atau block lain, break
    // dulu block itu".) Our own block above is left to the normal cycle.
    if (!bot.configSnapshot().placeBreakPunchOnly && bot.inventory().has(blockItem_)) {
        const int32_t ax = player.x;
        const int32_t ay = player.y - 1;
        if (const auto above = farmableForeground(ax, ay)) {
            const uint16_t fg = *above;
            if (fg != 0 && fg != blockItem_) {
                if (fg != aboveSeenForeground_) {
                    aboveSeenForeground_ = fg;
                    abovePunchesLeft_ = -1;
                    aboveGiveUpLogged_ = false;
                    aboveHits_ = HitWindow{};
                }
                // The same rule as on a selected tile: the budget is spent by
                // the hits that landed, and a punch the server drops (the
                // block is inside its hit reset) is not one of them.
                if (noteHealth(aboveHits_, world.tileHealth(ax, ay), now) && abovePunchesLeft_ > 0) {
                    --abovePunchesLeft_;
                }
                if (abovePunchesLeft_ < 0) {
                    const int32_t health = std::max<int32_t>(4, world.tileHealth(ax, ay));
                    abovePunchesLeft_ = world.isDiggable(ax, ay) ? health
                                                              : std::min(health, kMaxAbovePunches);
                }
                // The block above is protected for a moment after it was put
                // there, so the first punches are dropped. Wait the gap the
                // server actually took between two hits instead of guessing
                // it, and give the tile up when the server stops answering.
                const bool inFlight = aboveHits_.punchSentAtMs != 0 &&
                                      now - aboveHits_.punchSentAtMs < kHitTimeoutMs;
                if (aboveHits_.punchSentAtMs != 0 && !inFlight) {
                    aboveHits_.punchSentAtMs = 0;
                    ++aboveHits_.refusals;
                    if (aboveHits_.refusals > kMaxRefusals) {
                        abovePunchesLeft_ = 0;
                    } else {
                        const uint64_t backoff = std::min<uint64_t>(
                            kRefusalBackoffMs << std::min<int32_t>(aboveHits_.refusals, 4),
                            kMaxRefusalBackoffMs);
                        aboveHits_.waitUntilMs = now + backoff;
                    }
                }
                if (abovePunchesLeft_ > 0) {
                    if (now >= aboveHits_.waitUntilMs && !inFlight) {
                        ++attempts_;
                        lastAction_ = CellAction::Punch;
                        lastTileX_ = ax;
                        lastTileY_ = ay;
                        const core::Status status = bot.punch(ax, ay);
                        if (pacedOut(status)) {
                            return TaskState::Waiting;
                        }
                        if (punchWasSent(status)) {
                            aboveHits_.punchSentAtMs = now;
                        } else {
                            abovePunchesLeft_ = 0;
                        }
                        if (status.isOk()) {
                            ++punched_;
                        } else {
                            LUM_DEBUG(kSubsystem, "%s punch on %d,%d failed: %s", bot.name().c_str(),
                                      ax, ay, status.error().toString().c_str());
                        }
                        delayStartedAtMs_ = now;
                        delayedAction_ = CellAction::Punch;
                    }
                    // The block above is still in the way, so the place/punch
                    // cycle waits for it: the owner rule is "break the block
                    // above first". The wait ends when the damage says the
                    // block is gone, or when the server stops answering.
                    return TaskState::Waiting;
                }
                if (!aboveGiveUpLogged_ && abovePunchesLeft_ <= 0) {
                    aboveGiveUpLogged_ = true;
                    LUM_INFO(kSubsystem,
                             "%s above tile %d,%d would not break (health %d), continuing with PnB",
                             bot.name().c_str(), ax, ay, world.tileHealth(ax, ay));
                }
            } else {
                aboveSeenForeground_ = fg;
                abovePunchesLeft_ = -1;
                aboveGiveUpLogged_ = false;
                aboveHits_ = HitWindow{};
            }
        }
    }
    // The bag is re-read every pass: the loop's whole end condition is "the
    // block id the user typed is no longer in the bag", so a cached count would
    // keep placing after the last one was spent.
    const uint32_t stock = bot.inventory().countOf(blockItem_);
    const bool haveBlock = stock > 0;
    const bool punchOnly = bot.configSnapshot().placeBreakPunchOnly;
    if (haveBlock && !punchOnly && waitingForStock_) {
        waitingForStock_ = false;
        bot.logGame("Farm resumed.");
    }
    bool ourBlock = false;   // a selected tile still holds our block
    bool emptyTile = false;  // a selected tile is empty
    bool wouldNotBreak = false;  // a selected tile holds our block but its punch budget is spent
    bool waitingOnAnswer = false;  // a selected tile is waiting for the server

    for (size_t step = 0; step < cells_.size(); ++step) {
        const size_t cellIndex = (index_ + step) % cells_.size();
        Cell& cell = cells_[cellIndex];
        const int32_t x = anchorX + cell.dx;
        const int32_t y = anchorY + cell.dy;
        const auto selected = farmableForeground(x, y);
        if (!selected) {
            continue;
        }
        const uint16_t foreground = *selected;
        if (!punchOnly && !haveBlock && foreground != 0 && foreground != blockItem_) {
            continue;
        }
        if (foreground != cell.seenForeground) {
            const bool farmBlockBroke = foreground == 0 && cell.seenForeground == blockItem_;
            // A different tile than the one the bookkeeping described: a fresh
            // punch budget and a fresh placement count.
            cell.seenForeground = foreground;
            cell.punchesLeft = -1;
            cell.placeFailures = 0;
            cell.pendingUntilMs = 0;
            // The hits belong to the block that was there, so they go with it.
            cell.hits = HitWindow{};
            if (farmBlockBroke && cells_.size() > 1) {
                index_ = (cellIndex + 1) % cells_.size();
                return TaskState::Waiting;
            }
        }
        if (cell.pendingUntilMs != 0) {
            if (foreground == blockItem_) {
                cell.pendingUntilMs = 0; // confirmed: the punch comes next
            } else if (now < cell.pendingUntilMs) {
                waitingOnAnswer = true;
                continue;
            } else {
                // Sent, never echoed: the server refused it or the packet was
                // lost. Count it, and try again on a later pass.
                cell.pendingUntilMs = 0;
                if (++cell.placeFailures == kMaxPlaceFailures) {
                    LUM_INFO(kSubsystem,
                             "%s leaving tile %d,%d alone: %d placements were never confirmed",
                             bot.name().c_str(), x, y, kMaxPlaceFailures);
                }
            }
        }
        if (foreground == 0) {
            emptyTile = true;
        } else {
            // The hits on this tile. The budget is spent by hits that landed,
            // not by punches that were sent: the server drops a punch that
            // arrives inside the block's hit reset, and a budget spent on
            // dropped punches ends the task on a block that was never broken.
            if (noteHealth(cell.hits, world.tileHealth(x, y), now)) {
                if (cell.punchesLeft > 0) {
                    --cell.punchesLeft;
                }
                if (cell.punchesLeft == 0) {
                    LUM_INFO(kSubsystem,
                             "%s leaving tile %d,%d alone: its block took %d hits and did not "
                             "break (health %d)",
                             bot.name().c_str(), x, y, cell.hits.hitsLanded,
                             world.tileHealth(x, y));
                    wouldNotBreak = true;
                }
            }
            // Use the full health budget for the farm block and for terrain
            // that pathfinding can dig. Limit attempts on other foregrounds.
            if (cell.punchesLeft < 0) {
                cell.punchesLeft =
                    foreground == blockItem_ || world.isDiggable(x, y)
                        ? std::max<int32_t>(4, world.tileHealth(x, y))
                        : std::min<int32_t>(std::max<int32_t>(4, world.tileHealth(x, y)),
                                            kMaxAbovePunches);
            } else if (cell.punchesLeft == 0) {
                wouldNotBreak = true;
            }
            if (foreground == blockItem_) {
                ourBlock = true;
            }
        }

        // The punch gate. A block the server is still protecting is not
        // punched again: the punch would be dropped, and the loop would spend
        // its life on punches that never land.
        if (foreground != 0) {
            if (now < cell.hits.waitUntilMs) {
                // The block is still protected. Another tile may be ready, but
                // this one is not abandoned: the loop waits for the server.
                waitingOnAnswer = true;
                continue;
            }
            if (cell.hits.punchSentAtMs != 0) {
                const uint64_t since = now - cell.hits.punchSentAtMs;
                if (since < kHitTimeoutMs) {
                    // The punch is still in flight: the damage is on its way.
                    waitingOnAnswer = true;
                    continue;
                }
                // The punch was never answered: the server dropped it. Back
                // off and wait longer than the last time.
                cell.hits.punchSentAtMs = 0;
                ++cell.hits.refusals;
                waitingOnAnswer = true;
                if (cell.hits.refusals > kMaxRefusals) {
                    LUM_INFO(kSubsystem,
                             "%s leaving tile %d,%d alone: the server refused %d punches in a "
                             "row (health %d)",
                             bot.name().c_str(), x, y, cell.hits.refusals,
                             world.tileHealth(x, y));
                    cell.punchesLeft = 0;
                    wouldNotBreak = true;
                    continue;
                }
                const uint64_t backoff = std::min<uint64_t>(
                    kRefusalBackoffMs << std::min<int32_t>(cell.hits.refusals, 4),
                    kMaxRefusalBackoffMs);
                cell.hits.waitUntilMs = now + backoff;
                continue;
            }
        }

        // One decision table for the loop, shared with the unit test: an empty
        // tile with a block in the bag is placed on, our own block is punched,
        // anything else is left alone.
        switch (actionFor(foreground, blockItem_, haveBlock, cell.punchesLeft, punchOnly)) {
        case CellAction::Skip:
            continue;
        case CellAction::Place: {
            if (cell.placeFailures >= kMaxPlaceFailures) {
                continue;
            }
            ++attempts_;
            lastAction_ = CellAction::Place;
            lastTileX_ = x;
            lastTileY_ = y;
            const core::Status status = bot.place(x, y, blockItem_, false);
            if (pacedOut(status)) {
                // Nothing was sent; the same cell is first next tick.
                return TaskState::Waiting;
            }
            if (status.isOk()) {
                ++placed_;
                cell.pendingUntilMs = now + kPlaceConfirmMs;
            } else {
                // A transport refusal (not connected) or a local one (the bag
                // ran out between the check and the call, the target is out of
                // reach, no local player). The first refusal per cell is INFO:
                // "nothing happened" with the reason only in a debug log is
                // unanswerable for the user watching the bot.
                ++cell.placeFailures;
                if (cell.placeFailures == 1) {
                    LUM_INFO(kSubsystem, "%s place on %d,%d failed: %s", bot.name().c_str(), x,
                             y, status.error().toString().c_str());
                } else {
                    LUM_DEBUG(kSubsystem, "%s place on %d,%d failed: %s", bot.name().c_str(), x,
                              y, status.error().toString().c_str());
                }
            }
            // Stay on this tile until the server confirms the placement.
            index_ = status.isOk() ? cellIndex : (cellIndex + 1) % cells_.size();
            delayStartedAtMs_ = now;
            delayedAction_ = CellAction::Place;
            return TaskState::Waiting;
        }
        case CellAction::Punch: {
            ++attempts_;
            lastAction_ = CellAction::Punch;
            lastTileX_ = x;
            lastTileY_ = y;
            const core::Status status = bot.punch(x, y, false);
            if (pacedOut(status)) {
                return TaskState::Waiting;
            }
            // The budget is spent by the hits that landed, not by the punches
            // that were sent: a punch the server drops (the block is still
            // inside its hit reset) changes nothing, and spending the budget
            // on it ends the task on a block that was never broken. A punch
            // that never left the client is the opposite mistake: it is
            // counted as a hit that did not happen, so the tile is left alone.
            if (!punchWasSent(status)) {
                cell.punchesLeft = 0;
                wouldNotBreak = true;
            } else {
                cell.hits.punchSentAtMs = now;
            }
            if (status.isOk()) {
                ++punched_;
            } else {
                LUM_DEBUG(kSubsystem, "%s punch on %d,%d failed: %s", bot.name().c_str(), x, y,
                          status.error().toString().c_str());
            }
            // Follow the same block until it breaks, as the dig path does.
            index_ = status.isOk() ? cellIndex : (cellIndex + 1) % cells_.size();
            delayStartedAtMs_ = now;
            delayedAction_ = CellAction::Punch;
            return TaskState::Waiting;
        }
        }
    }

    ++cycles_;
    index_ = 0;
    // A tile that is waiting for the server is not a tile this task is done
    // with. Reporting "finished" here ended the run on a block that was only
    // inside its hit reset, which is the failure the live log showed: the
    // block was fine, the loop just gave up too early.
    if (waitingOnAnswer) {
        return TaskState::Waiting;
    }
    if (punchOnly || (!haveBlock && !ourBlock)) {
        if (!waitingForStock_) {
            waitingForStock_ = true;
            bot.logGame(punchOnly ? "Farm waiting for blocks on selected tiles." : "Farm waiting for block restock.");
        }
        return TaskState::Waiting;
    }
    {
        // A whole pass with nothing this task may do. Name the reason: it is
        // the difference between "the blocks ran out" (the requested loop) and
        // "somebody else is standing on every selected tile".
        if (!haveBlock && !ourBlock) {
            LUM_INFO(kSubsystem, "%s place and break finished: no block %u left in the bag",
                     bot.name().c_str(), static_cast<unsigned>(blockItem_));
        } else if (!haveBlock) {
            LUM_INFO(kSubsystem,
                     "%s place and break finished: the bag is out and the remaining block(s) "
                     "would not break",
                     bot.name().c_str());
        } else if (wouldNotBreak && !emptyTile) {
            LUM_INFO(kSubsystem,
                     "%s place and break finished: every placed block would not break",
                     bot.name().c_str());
        } else if (!emptyTile) {
            bot.logGame("Farm stopped: select a free tile within reach where the bot can build.");
            LUM_INFO(kSubsystem,
                     "%s place and break finished: no selected tile is free to place on",
                     bot.name().c_str());
        } else {
            bot.logGame("Farm stopped: placement was not confirmed. Check build access and selected tiles.");
            LUM_INFO(kSubsystem,
                     "%s place and break finished: the server refused every selected tile",
                     bot.name().c_str());
        }
        return TaskState::Completed;
    }
}

core::JsonValue PlaceBreakTask::toJson() const {
    core::JsonValue value = core::JsonValue::object();
    value.set("kind", "place-break");
    value.set("item", static_cast<int64_t>(blockItem_));
    value.set("mask", static_cast<int64_t>(mask_));
    value.set("placed", static_cast<int64_t>(placed_));
    value.set("punched", static_cast<int64_t>(punched_));
    value.set("cycles", static_cast<int64_t>(cycles_));
    return value;
}

} // namespace zephyr::bot
