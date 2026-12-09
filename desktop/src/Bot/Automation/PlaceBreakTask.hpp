#pragma once

// Place and break (PnB).
//
// The classic power-farming loop, driven by an item id the user types: put that
// block on each selected tile of the 3x3 square around the bot, punch it back
// out, and repeat until the bag has none of that id left. The tiles are
// `BotConfig::placeBreakMask` (bit `row * 3 + col`, so the three cells *above*
// the bot are mask 0b111) and the block is `BotConfig::placeBreakItem` -- both
// the user's own settings from the Automation tab -- and every action goes
// through `Bot::place` / `Bot::punch`, so the Tile pacer, the reach check and
// the two-packet tile action are the same ones every other verb uses.
//
// `start()` refuses an id the catalogue does not know, an id that is not a
// foreground block, and an id the bag does not carry: the loop consumes one
// block per placement, so "the block is in the inventory" is part of the task's
// definition rather than a hint. The rules that keep it safe to leave running
// are all in `actionFor`: nothing is placed without the block in the bag, a
// selected tile's own block is punched and a foreign block on a *selected*
// tile is punched away with a capped budget (the owner rule: the tiles the
// user picked are theirs to build on; a floating seed there must not end the
// run in one pass), and a cell is abandoned once it has spent its punch
// budget. A pass with nothing left to do ends the task and
// says why in the log (the bag ran out, or no selected tile would take it).

#include <cstddef>
#include <cstdint>
#include <vector>

#include "Bot/Automation/AutomationManager.hpp"
#include "Core/Json.hpp"

namespace zephyr::bot {

class PlaceBreakTask final : public AutomationTask {
public:
    struct CellOffset {
        int32_t dx = 0;
        int32_t dy = 0;
    };

    /// What one selected cell asks for.
    enum class CellAction : uint8_t {
        Skip,
        Place,
        Punch,
    };

    /// `punchDelayMs` / `placeDelayMs` are the pacing floors between two
    /// punches and between two placements; the Tile pacer owns the real
    /// interval. A zero delay follows the bot's live Farm setting.
    PlaceBreakTask(uint16_t blockItem, uint32_t mask, uint32_t punchDelayMs = 110,
                   uint32_t placeDelayMs = 110);

    const char* name() const override { return "place-break"; }
    core::Status start(Bot& bot) override;
    TaskState update(Bot& bot, uint64_t nowMs) override;
    bool restartable() const override { return false; }
    core::JsonValue toJson() const override;

    /// The selected cells as offsets from the bot's tile, in row-major order.
    /// Bit `row * 5 + col` over the 5x5 square around the bot: the middle row
    /// is the bot's own row and the middle column the bot's own tile, so the
    /// three cells directly above it are bits 5, 6 and 7. Public and static so
    /// the geometry is pinned without a world, the same reason
    /// `AutoFishTask::isBite` is.
    ///
    /// The bot's own tile is never a cell: nothing can be built there.
    [[nodiscard]] static std::vector<CellOffset> cellsForMask(uint32_t mask);

    /// The decision for one cell, given what the tile holds, whether the bag
    /// still carries the block and how much punch budget is left.
    [[nodiscard]] static CellAction actionFor(uint16_t foreground, uint16_t blockItem,
                                              bool haveBlock, int32_t punchesLeft,
                                              bool punchOnly = false);

    [[nodiscard]] uint16_t blockItem() const noexcept { return blockItem_; }
    [[nodiscard]] uint32_t mask() const noexcept { return mask_; }
    [[nodiscard]] size_t cellCount() const noexcept { return cells_.size(); }
    [[nodiscard]] uint32_t placed() const noexcept { return placed_; }
    [[nodiscard]] uint32_t punched() const noexcept { return punched_; }
    /// Actions the loop decided to take, counted before the send. A build with
    /// no socket cannot place anything, so this and the two fields below are
    /// what a test (or a wire view) can read: which tile the loop aimed at.
    [[nodiscard]] uint32_t attempts() const noexcept { return attempts_; }
    [[nodiscard]] CellAction lastAction() const noexcept { return lastAction_; }
    [[nodiscard]] int32_t lastTileX() const noexcept { return lastTileX_; }
    [[nodiscard]] int32_t lastTileY() const noexcept { return lastTileY_; }

private:
    /// What one tile needs to know about the hits on it.
    ///
    /// A block the bot just placed is protected by the server for a few
    /// seconds (the item's "hit reset"), and a punch inside that window is
    /// ignored: the block takes no damage and no packet says so. Counting
    /// *sent* punches against a budget therefore spends the whole budget on
    /// punches the server threw away, and the task gives up on a block that
    /// was never broken. These four numbers are the fix: the budget counts
    /// hits that landed, and the next punch waits for as long as the server
    /// actually took between two hits.
    struct HitWindow {
        /// The tile's remaining health the last time it was looked at. -1
        /// means "not looked yet".
        int32_t lastHealth = -1;
        /// When the last hit landed.
        uint64_t lastHitAtMs = 0;
        /// When the last punch went out, and whether it was answered.
        uint64_t punchSentAtMs = 0;
        /// The earliest time the next punch may go out.
        uint64_t waitUntilMs = 0;
        /// Punches in a row the server did not answer.
        int32_t refusals = 0;
        /// Hits that landed. This is what a punch budget is spent on.
        int32_t hitsLanded = 0;
    };

    struct Cell {
        int32_t dx = 0;
        int32_t dy = 0;
        /// What was on the tile when the bookkeeping below was last reset.
        uint16_t seenForeground = 0;
        /// Punches left before the cell is treated as unbreakable. -1 means the
        /// budget has not been captured yet; it is reset whenever the tile's
        /// foreground changes, because it describes *that* block.
        int32_t punchesLeft = -1;
        /// Placements that were sent and never echoed back by the server.
        int32_t placeFailures = 0;
        /// A placement was sent; do not send another until the server shows the
        /// block on the tile or this deadline passes.
        uint64_t pendingUntilMs = 0;
        /// The hits on this tile.
        HitWindow hits;
    };

    /// Folds the tile's remaining health into the hit bookkeeping. Returns true
    /// when a hit landed since the last look.
    ///
    /// The health is the only honest answer to "did that punch do anything": a
    /// punch inside the server's hit-reset window is dropped without a word,
    /// so the client learns the answer from the damage, not from the punch.
    static bool noteHealth(HitWindow& window, int32_t health, uint64_t now);

    uint16_t blockItem_;
    bool waitingForStock_ = false;
    uint32_t mask_;
    uint32_t punchDelayMs_;
    uint32_t placeDelayMs_;
    std::vector<Cell> cells_;
    size_t index_ = 0;
    uint32_t placed_ = 0;
    uint32_t punched_ = 0;
    uint32_t cycles_ = 0;
    uint32_t attempts_ = 0;
    CellAction lastAction_ = CellAction::Skip;
    int32_t lastTileX_ = 0;
    int32_t lastTileY_ = 0;
    uint64_t delayStartedAtMs_ = 0;
    CellAction delayedAction_ = CellAction::Skip;
    int32_t anchorX_ = -1;
    int32_t anchorY_ = -1;
    // Break-above-first budget: foreign block sitting on the tile directly
    // above the bot (dx==0, dy==-1) is punched before any place/punch cycle.
    // -1 = not yet captured for the current foreground. Capped so a
    // high-health foreign block (a lock) cannot hog every tick; once the
    // budget is spent the loop carries on with PnB (the give-up is logged
    // once per foreground via aboveGiveUpLogged_).
    int32_t abovePunchesLeft_ = -1;
    uint16_t aboveSeenForeground_ = 0;
    bool aboveGiveUpLogged_ = false;
    /// The hits on the tile above the bot, on the same terms as a cell's.
    HitWindow aboveHits_;
};

} // namespace zephyr::bot
