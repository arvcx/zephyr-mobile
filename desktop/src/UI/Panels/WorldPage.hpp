#pragma once

// The World page: a top level tab showing the selected bot's world.
//
// The map is live: a left click on a tile walks the selected bot there through
// Bot::walkPath, so the page shows a world and the bot's place in it, and moving
// the bot means clicking where it should go. Everything else the bot can do that
// changes the world -- punch, place, drop, warp -- stays on the bot detail panel
// where the consequences are visible next to the controls. Hovering a tile is
// read-only and drives the inspector.
//
// Layout: a toolbar of real values, the map, and a right hand inspector for the
// tile under the cursor. Every number shown comes from the world or the item
// database; there is nothing here that is not a real observation.

#include <cstdint>
#include <optional>
#include <string>

#include "Bot/Bot.hpp"
#include "UI/PanelContext.hpp"
#include "UI/UIWidgets.hpp"

namespace zephyr::bot {
class Bot;
}

namespace zephyr::ui {

class WorldPage {
public:
    void draw(PanelContext& context);
    core::Status requestWrench(zephyr::bot::Bot& bot, int32_t x, int32_t y, bool approach = true);
    core::Status requestPlayerWrench(zephyr::bot::Bot& bot, int32_t netId);
    void drawWrenchDialog(PanelContext& context, zephyr::bot::Bot* bot);

private:
    friend struct WorldPageTestAccess;

    void drawToolbar(PanelContext& context, zephyr::bot::Bot& bot);
    void drawInspector(zephyr::bot::Bot& bot);
    void drawAssetStatus(PanelContext& context);
    void openWrenchDialog(const zephyr::bot::Bot& bot, uint64_t generation, uint64_t sequence,
                          uint64_t denialSequence);

    WorldCanvasState state_{};
    uint32_t wrenchBotId_ = 0;
    std::string wrenchWorld_;
    uint64_t wrenchWorldGeneration_ = 0;
    uint64_t wrenchSequence_ = 0;
    uint64_t wrenchDenialSequence_ = 0;
    double wrenchUntil_ = 0.0;
    bool waitingForFollowup_ = false;
    int32_t wrenchX_ = -1;
    int32_t wrenchY_ = -1;
    int32_t wrenchPlayerNetId_ = 0;
    uint16_t wrenchItemId_ = 0;
    zephyr::bot::DialogRequest wrenchDialog_;
    std::string wrenchStatus_;
    std::optional<std::string> pendingWrenchReply_;
    /// Draw the map the way the game client does: black backdrop, the world's
    /// weather behind the tiles, and none of the engineering overlays. On by
    /// default, since this page exists to show the world; the View menu can turn
    /// it off for the grid and the coordinate readout.
    bool gameLook_ = true;
    bool showGrid_ = true;
    bool showDrops_ = true;
    bool showPlayers_ = true;
    bool showWalkable_ = false;
    /// User toggle for flat-block rendering: no rttex atlas is decoded or
    /// uploaded, so a low-spec box or an RDP session can still read the whole
    /// world as coloured squares instead of sprites.
    /// The outcome of the last click-to-walk request, drawn in the toolbar. It
    /// is reported one frame late on purpose: the click is handled after the
    /// toolbar has been laid out for that frame.
    std::string walkStatus_;
    StatusKind walkStatusKind_ = StatusKind::Neutral;
    /// Warp target, seeded once per bot. Warping is offered here because this is
    /// the page that shows the world; the destination is still the user's.
    std::string warpWorld_;
    std::string worldMenuName_;
    std::string worldMenuStatus_;
    uint32_t warpBotId_ = 0;
    /// The tile inspector can be collapsed so the map gets the full width on a
    /// small window. The View menu carries the toggle.
    bool showInspector_ = true;
};

} // namespace zephyr::ui
