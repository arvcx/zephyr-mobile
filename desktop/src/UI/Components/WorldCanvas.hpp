#pragma once

// World viewer canvas.
//
// Draws the world the way the game does: one 32x32 sprite per tile, taken from
// the game's own atlases and addressed through the real items.dat, layered
// background, foreground, trees, dropped items, characters, then overlays.
//
// Sprites come from AtlasTextures, which decodes them off the render path; a
// tile whose atlas has not arrived yet is drawn as a flat block carrying its
// real item id, so the view is never blank and never invents a picture.
//
// Everything runs on the UI thread against a snapshot of the world taken under
// the world's read lock, because the network thread writes the same array.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Bot/Bot.hpp"
#include "UI/Render/AtlasTextures.hpp"

namespace zephyr::ui {

/// Tile size limits, in screen pixels.
inline constexpr float kMinTilePixels = 4.0f;
inline constexpr float kMaxTilePixels = 160.0f;
/// Zoom bounds: a multiplier over the fit/floor scale, and the smallest tile the
/// zoom itself may draw. The multiplier is bounded so a world can never be
/// zoomed into nothing, and the tile floor is separate because a multiplier
/// alone means different things for a 20x20 world and a 500x500 one.
inline constexpr float kMinZoom = 0.25f;
inline constexpr float kMaxZoom = 8.0f;
inline constexpr float kMinZoomTilePixels = 1.0f;
/// One wheel notch multiplies the scale by this.
inline constexpr float kZoomStep = 1.2f;
/// Movement, in pixels, after which a left press becomes a drag-pan instead of a
/// click. Below it the press is still the click-to-walk the World page has
/// always had; above it the release publishes no click, so panning the map can
/// never also send the bot somewhere.
inline constexpr float kDragThresholdPixels = 4.0f;
/// Smallest a character is drawn, in screen pixels, centred on its own tile. A
/// 100x60 world fitted into a panel is 4-8 px per tile, which is smaller than a
/// name and all but invisible for a body; the floor keeps a player findable
/// without changing the tile scale around them.
inline constexpr float kMinCharacterPixels = 12.0f;

struct WorldCanvasState {
    /// Smallest tile at the fit scale, in screen pixels. The tile size is derived
    /// every frame from the world size and the available area, and this is the
    /// floor on it: a floor keeps the tiles readable and lets a bigger world run
    /// past the edge, where the wheel scrolls to it. 0 lets the world shrink
    /// until it fits whole, which is what the bot detail picture asks for -- the
    /// whole world, top to bottom, whatever the window size is.
    float minTilePixels = kMinTilePixels;
    /// Fit the world to the canvas WIDTH every frame, letting the height
    /// overflow (and scroll) instead of fitting both axes: no void on the
    /// sides, the world runs edge to edge. The World page owns this; the bot
    /// detail picture keeps both-axis fit, which is what makes every row
    /// visible there whatever the window size. The minTilePixels floor and the
    /// max clamp still apply, so a huge world at the floor scrolls
    /// horizontally past the edge instead of shrinking into the void.
    bool fillWidth = false;
    /// Scroll offset in screen pixels from the auto-fit centre. The wheel writes
    /// it while the world is bigger than the area, clamped to the world's own
    /// edges so a flick cannot lose the world. Zero means centred, which is what
    /// the page's "Fit" action returns to.
    float panX = 0.0f;
    float panY = 0.0f;
    /// Multiplier over the fit/floor scale: 1 is the neutral view, >1 closer,
    /// <1 further out. The draw normalises it to what it actually applied, so
    /// the readout cannot claim a zoom the tile clamp refused.
    float zoomFactor = 1.0f;
    float minZoomTilePixels = kMinZoomTilePixels;
    /// Keep the local player in view, with the camera stopping at world edges.
    bool followPlayer = false;
    /// When false the wheel only scrolls.
    bool allowZoom = false;
    /// Return to the centred fit after this much time without mouse input.
    /// Zero keeps the current zoom and scroll offset.
    double resetViewAfterIdleSeconds = 0.0;
    double lastViewInputAt = -1.0;
    /// Draw the map the way the game client does: empty tiles are black, the
    /// world's weather paints a sky behind the tiles, and the engineering
    /// overlays (grid, coordinate readout, hover tooltip, selection rect) are
    /// not drawn. The tiles themselves are unchanged -- this is a presentation
    /// switch, not a different renderer.
    ///
    /// Defaults to false so a caller that never touches it keeps the old look;
    /// both pages pin it every frame rather than inheriting it, the same rule as
    /// `allowClick`, because the shared state outlives either page.
    bool gameLook = false;
    bool showGrid = true;
    bool showDrops = true;
    /// Dropped sprites may be smaller than terrain without shifting their centre.
    float dropScale = 1.0f;
    bool showPlayers = true;
    /// Show wrench targets while the Controls hotbar has the tool selected.
    bool showWrenches = false;
    bool showWalkable = false;
    /// Draw the item id on tiles that have no sprite.
    bool showMissingIds = true;
    /// Flat-block mode: ignore the sprite atlases entirely and draw each tile as
    /// a flat coloured square whose colour is its item id (stable per block, not
    /// per sprite). No rttex atlas is decoded or uploaded, so a machine on RDP or
    /// a low-spec box can still read the whole world without the GPU cost of
    /// dozens of atlases. Players fall back to coloured markers. 0 = off, true =
    /// draw flat blocks everywhere sprites would normally be.
    bool flatBlocks = false;
    /// Runtime-only: set by draw() from the application's Performance setting.
    /// Kept separate so turning the setting off never erases the local toggle.
    bool performanceMode = false;
    struct TileMarker {
        int32_t x;
        int32_t y;
        uint32_t color;
        std::string label;
        float progress = 0.0f;
    };
    std::vector<TileMarker> tileMarkers;
    int32_t selectedX = -1;
    int32_t selectedY = -1;
    int32_t hoverX = -1;
    int32_t hoverY = -1;
    /// Set by the canvas for one frame when the user left-clicked a walkable
    /// tile, so the page can path the bot there. -1 means no click.
    int32_t clickedX = -1;
    int32_t clickedY = -1;
    int32_t clickedWrenchNetId = 0;
    int32_t rightClickedX = -1;
    int32_t rightClickedY = -1;
    /// True while a left press that began on the canvas remains over a tile.
    bool holdingTile = false;
    /// Set by the canvas while a direction key on the on-map pad is held or
    /// tapped: a single tile step in that direction. (0,0) is no movement.
    int32_t stepDx = 0;
    int32_t stepDy = 0;
    /// True while the currently reported step is a held repeat rather than the
    /// first tap, so the page can keep the pacer rather than treating it as a
    /// fresh command.
    bool stepHold = false;
    /// When false the canvas reports hover only and never publishes a click.
    /// The bot-detail page draws the same widget as a read-only picture, and a
    /// view that cannot play the game must not be able to move the bot.
    bool allowClick = true;
    /// Drag-to-pan. The World page owns it: a left press that moves past
    /// `kDragThresholdPixels` pans the map and publishes no click, while a press
    /// that stays still is still the click-to-walk. Off by default, so the bot
    /// detail picture (which pins `allowClick` off every frame) cannot be panned
    /// into a state its own fit has to undo.
    bool allowPan = false;
    /// Pixels the current left press has travelled, and whether it became a
    /// drag. Session state the canvas keeps across frames; the page never reads
    /// them.
    float dragDistance = 0.0f;
    bool dragging = false;
};

class WorldCanvas {
public:
    /// Draws the canvas for one bot. `atlas` supplies the sprite textures;
    /// `budget` is how many queued atlases may be decoded this frame.
    void draw(zephyr::bot::Bot& bot, WorldCanvasState& state, AtlasTextures& atlas,
              size_t budget = 2, bool performanceMode = false, bool hideJammerBotNames = false);

    /// Draws an empty placeholder with a real explanation.
    void drawEmpty(const std::string& hint);

    /// Real names of the tile under the cursor, for the hover tooltip.
    [[nodiscard]] std::string tooltipFor(const zephyr::bot::Bot& bot, int32_t x, int32_t y) const;

    /// The flat colour used for an item in block mode: a fixed hue per
    /// `ItemCategory`, darkened a touch by the id so two same-category blocks
    /// are still countable. Pure function of the two inputs, so the renderer,
    /// the legend and a test all agree on it. 0xAABBGGRR, ready for ImGui.
    [[nodiscard]] static uint32_t blockColor(uint16_t itemId, uint8_t actionType);

    /// A stable colour for a remote player marker, derived from the player's
    /// name (and net id as a fallback), so each bot/avatar keeps one colour for
    /// the whole session and two players rarely collide. The local player is
    /// always `localColor`.
    [[nodiscard]] static uint32_t playerColor(const std::string& name, uint32_t netId, bool local);

    /// Where a wheel scroll puts the view: `offset` moved by `delta` in screen
    /// pixels, clamped so the world's edge stops at the view's edge instead of
    /// leaving the view. `drawn` is the world's size on screen and `view` the
    /// visible size, so a world that fits has no range and stays centred. Pure,
    /// so the clamp is checkable without a window.
    [[nodiscard]] static float scrolledOffset(float offset, float delta, float drawn, float view);

    /// Where a zoom puts the view so the point under the cursor stays under the
    /// cursor. `anchor` is the cursor measured from the view's centre, `ratio`
    /// the new drawn size over the old one, and the result is the pan offset
    /// after `scrolledOffset`'s edge clamp. Pure, like `scrolledOffset`, so the
    /// arithmetic is checkable without a window.
    [[nodiscard]] static ImVec2 zoomedOffset(ImVec2 pan, ImVec2 anchor, float ratio, ImVec2 drawn,
                                             ImVec2 view);

    /// The tiles a view actually shows, `{first, last}` inclusive and clamped to
    /// `[0, worldExtent - 1]`. `viewStart` is the view's first *screen* pixel and
    /// `drawnOrigin` the screen pixel tile 0 starts at; both matter, because the
    /// canvas is a child window that does not begin at screen 0. Pure, so the
    /// arithmetic that cut the right and bottom of every world is checkable
    /// without a window.
    [[nodiscard]] static std::pair<int32_t, int32_t> visibleTiles(float viewStart, float viewSize,
                                                                float drawnOrigin, float tile,
                                                                int32_t worldExtent);

private:
    void drawTileGrid(zephyr::bot::Bot& bot, const WorldCanvasState& state, AtlasTextures& atlas,
                      const ImVec2& origin, float tile, int32_t firstX, int32_t firstY, int32_t lastX,
                      int32_t lastY) const;
    void drawEntities(zephyr::bot::Bot& bot, WorldCanvasState& state, AtlasTextures& atlas,
                      const ImVec2& origin, float tile, int32_t firstX, int32_t firstY, int32_t lastX,
                      int32_t lastY, std::string_view localName) const;
    /// Draws the body and worn clothing, or a marker in flat-block mode.
    bool drawCharacter(const game::Player& player, AtlasTextures& atlas, const ImVec2& origin,
                       float tile, bool flatBlocks, bool showWrench,
                       const game::ItemDatabase* items, const AtlasRef& wrench,
                       std::string_view displayName) const;
    static void drawWrenchIcon(ImDrawList* draw, const AtlasRef& wrench, const ImVec2& topLeft, float size);

    /// Adds one sprite from an atlas to the draw list. The ref is a crop of its
    /// atlas -- the request already cut it out -- so the quad is the whole
    /// texture and the UVs always run 0..1. `flipX` mirrors it.
    static void addSprite(ImDrawList* drawList, const AtlasRef& atlas, const ImVec2& topLeft,
                          float size, ImU32 tint, bool flipX = false);
    /// Flat block carrying the real item id, used when a sprite is unavailable.
    static void addPlaceholder(ImDrawList* drawList, uint16_t itemId, const ImVec2& topLeft,
                               float size, bool showId);
    /// Block-mode tile: a category-coloured square, optionally labelled with the
    /// item id. `actionType` selects the category; 0 falls back to background.
    static void addCategoryBlock(ImDrawList* drawList, uint16_t itemId, uint8_t actionType,
                                 const ImVec2& topLeft, float size, bool showId,
                                 std::optional<game::BgraColor> colour = std::nullopt);
};

} // namespace zephyr::ui
