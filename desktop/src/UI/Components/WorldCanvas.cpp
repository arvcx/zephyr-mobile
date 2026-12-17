#include "UI/Components/WorldCanvas.hpp"
#include "UI/Panels/BotStatusText.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <unordered_map>

#include <imgui.h>

#include "Core/Logger.hpp"
#include "Game/Items/ItemDatabase.hpp"
#include "Game/Render/SpriteAtlas.hpp"
#include "Game/Text/ColorCodes.hpp"
#include "Game/World/WeatherType.hpp"
#include "Protocol/GameUpdatePacket.hpp"
#include "UI/UIIcons.hpp"
#include "UI/UITheme.hpp"
#include "UI/UIWidgets.hpp"

namespace zephyr::ui {

namespace {

ImU32 toU32(const ImVec4& color, float alpha) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(color.x, color.y, color.z, alpha));
}

/// A weather tint is an sRGB triple, not a theme colour, so it has its own
/// conversion rather than borrowing the theme's.
ImU32 rgbToU32(const float rgb[3], float alpha) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(rgb[0], rgb[1], rgb[2], alpha));
}

ImU32 packedTint(uint32_t packed) {
    const game::BgraColor colour = game::BgraColor::fromPacked(packed);
    return IM_COL32(colour.r, colour.g, colour.b, 255);
}

/// FNV-1a over a byte span, for the stable player-marker hash.
uint32_t hashBytes(std::string_view text, uint32_t seed) {
    uint32_t h = seed;
    for (const char ch : text) {
        h ^= static_cast<uint8_t>(ch);
        h *= 16777619u;
    }
    return h;
}

/// HSV (h in [0,1)) to packed ImGui colour, at the given saturation/value.
ImU32 hsv(float h, float s, float v) {
    h -= std::floor(h);
    const float sector = h * 6.0f;
    const int index = static_cast<int>(sector);
    const float f = sector - static_cast<float>(index);
    const float p = v * (1.0f - s);
    const float q = v * (1.0f - s * f);
    const float t = v * (1.0f - s * (1.0f - f));
    float r = v;
    float g = t;
    float b = p;
    switch (index % 6) {
    case 0: r = v; g = t; b = p; break;
    case 1: r = q; g = v; b = p; break;
    case 2: r = p; g = v; b = t; break;
    case 3: r = p; g = q; b = v; break;
    case 4: r = t; g = p; b = v; break;
    default: r = v; g = p; b = q; break;
    }
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
}

} // namespace

uint32_t WorldCanvas::blockColor(uint16_t itemId, uint8_t actionType) {
    // One base hue per category, so a glance at the map tells terrain from a
    // seed from a door. The id then nudges value down in a few steps, which
    // keeps a wall of the same block uniform while letting two different blocks
    // in the same category be counted. Nothing here reads a sprite, an atlas or
    // the item's texture fields, so it works with no assets on disk at all.
    using game::ItemCategory;
    float hue = 0.0f;
    float sat = 0.45f;
    float val = 0.72f;
    switch (game::itemType::categoryOf(actionType)) {
    case ItemCategory::Block: hue = 0.56f; break;      // blue-grey terrain
    case ItemCategory::Tree: hue = 0.33f; break;       // green
    case ItemCategory::Seed: hue = 0.30f; break;       // green, a touch warmer
    case ItemCategory::Furniture: hue = 0.08f; break;  // orange
    case ItemCategory::Platform: hue = 0.14f; break;   // amber
    case ItemCategory::Ladder: hue = 0.12f; break;     // amber-yellow
    case ItemCategory::Door: hue = 0.02f; break;       // red-orange
    case ItemCategory::Sign: hue = 0.16f; break;       // yellow
    case ItemCategory::Chest: hue = 0.10f; break;      // brown-orange
    case ItemCategory::Lock: hue = 0.00f; break;       // red
    case ItemCategory::Clothing: hue = 0.80f; break;   // magenta
    case ItemCategory::Consumable: hue = 0.92f; break; // pink-red
    case ItemCategory::Tool: hue = 0.62f; break;       // indigo
    case ItemCategory::Trophy: hue = 0.15f; break;     // gold
    case ItemCategory::Geo: hue = 0.45f; break;        // teal
    case ItemCategory::Favourite: hue = 0.50f; break;  // cyan
    default: hue = 0.58f; sat = 0.10f; val = 0.65f; break; // unknown: grey
    }
    // A small, stable value wobble from the id: 8 levels, so a field of one
    // block type reads as one colour but adjacent different ids stay separable.
    const float step = static_cast<float>(((itemId * 2654435761u) >> 29) & 0x7u) / 7.0f;
    const float value = std::clamp(val * (0.82f + 0.32f * step), 0.0f, 1.0f);
    return hsv(hue, sat, value);
}

uint32_t WorldCanvas::playerColor(const std::string& name, uint32_t netId, bool local) {
    if (local) {
        // The local bot always reads as the accent colour, so "where am I" is
        // never a search.
        const Palette p = palette();
        return ImGui::ColorConvertFloat4ToU32(
            ImVec4(p.accent.x, p.accent.y, p.accent.z, 0.95f));
    }
    // Hash the name so a given character keeps the same colour across a rename
    // of a *different* character and across frames; fall back to the net id when
    // a name has not arrived yet. Golden-ratio hue spread keeps two nearby
    // hashes far apart on the wheel.
    const uint32_t h = name.empty() ? (netId * 2654435761u) : hashBytes(name, 2166136261u);
    const float hue = std::fmod(static_cast<float>(h) * 0.61803398875f, 1.0f);
    return hsv(hue, 0.70f, 0.95f);
}

float WorldCanvas::scrolledOffset(float offset, float delta, float drawn, float view) {
    // Half the overhang each way: the world's edge stops at the view's edge, and
    // a world that fits (or a view wider than the world) has no range at all, so
    // a stale offset from a bigger world snaps back to centred.
    const float limit = std::max(0.0f, (drawn - view) * 0.5f);
    return std::clamp(offset + delta, -limit, limit);
}

ImVec2 WorldCanvas::zoomedOffset(ImVec2 pan, ImVec2 anchor, float ratio, ImVec2 drawn,
                                 ImVec2 view) {
    if (!(ratio > 0.0f) || !std::isfinite(ratio)) {
        return pan;
    }
    // The world's centre on screen is viewCentre + pan, and a point at `anchor`
    // from that centre moves to anchor * ratio when the world is scaled. Solving
    // for the pan that puts it back where it was gives this, per axis: the old
    // pan scales with the world, the rest is the cursor's own displacement from
    // the centre. Then the edge clamp wins over the anchor, because a world that
    // cannot fill the view has nowhere else to sit.
    const ImVec2 candidate(ratio * pan.x + (1.0f - ratio) * anchor.x,
                           ratio * pan.y + (1.0f - ratio) * anchor.y);
    return ImVec2(scrolledOffset(candidate.x, 0.0f, drawn.x, view.x),
                  scrolledOffset(candidate.y, 0.0f, drawn.y, view.y));
}

std::pair<int32_t, int32_t> WorldCanvas::visibleTiles(float viewStart, float viewSize,
                                                     float drawnOrigin, float tile,
                                                     int32_t worldExtent) {
    if (tile <= 0.0f || worldExtent <= 0) {
        return {0, -1};
    }
    const float span = static_cast<float>(worldExtent);
    // The view is measured in screen pixels, not from screen zero: the canvas is
    // a child window offset from the top left of the app. Reading it from zero is
    // what used to drop the right and bottom of every world that did not fit.
    const int32_t first =
        std::max(0, static_cast<int32_t>(std::floor((viewStart - drawnOrigin) / tile)) - 1);
    const int32_t last =
        std::max(first, std::min(worldExtent - 1,
                                 static_cast<int32_t>(std::ceil((viewStart + viewSize - drawnOrigin) /
                                                                tile))));
    return {std::min(first, static_cast<int32_t>(span) - 1), last};
}

void WorldCanvas::addCategoryBlock(ImDrawList* drawList, uint16_t itemId, uint8_t actionType,
                                   const ImVec2& topLeft, float size, bool showId,
                                   std::optional<game::BgraColor> colour) {
    const ImU32 fill = colour ? IM_COL32(colour->r, colour->g, colour->b, 255)
                              : blockColor(itemId, actionType);
    drawList->AddRectFilled(topLeft, ImVec2(topLeft.x + size, topLeft.y + size), fill);
    // A faint outline so a run of same-colour blocks still reads as a grid of
    // tiles rather than one smear, even with the grid overlay off.
    drawList->AddRect(topLeft, ImVec2(topLeft.x + size, topLeft.y + size),
                      IM_COL32(0, 0, 0, 40));
    if (showId && size >= 16.0f) {
        char label[8];
        std::snprintf(label, sizeof(label), "%u", itemId);
        const ImVec2 textSize = ImGui::CalcTextSize(label);
        drawList->AddText(ImVec2(topLeft.x + (size - textSize.x) * 0.5f,
                                 topLeft.y + (size - textSize.y) * 0.5f),
                          IM_COL32(255, 255, 255, 210), label);
    }
}

void WorldCanvas::drawEmpty(const std::string& hint) {
    const ImVec2 available = ImGui::GetContentRegionAvail();
    ImGui::Dummy(ImVec2(0.0f, available.y * 0.25f));
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorPosX((width - ImGui::CalcTextSize(hint.c_str()).x) * 0.5f);
    coloredText(hint, StatusKind::Idle);
}

void WorldCanvas::addSprite(ImDrawList* drawList, const AtlasRef& atlas, const ImVec2& topLeft,
                            float size, ImU32 tint, bool flipX) {
    if (!atlas.ready()) {
        return;
    }
    // The cache holds the sprite itself, already cropped out of its atlas (and,
    // for a tree, already composited from the trunk and the leaves), so the quad
    // is the whole texture: the UV span is always 0..1.
    //
    // This used to take the caller's *atlas* rectangle and derive the UVs from
    // it. That was wrong twice over. `rect.valid(atlas.width, atlas.height)`
    // tested a 32x32 crop against a rectangle like (480, 32, 32), so it was false
    // and the function returned without drawing anything -- a resolved atlas drew
    // an empty world -- and where it did pass, `rect.x * (1/32)` sampled a
    // position sixteen textures to the right.
    ImVec2 uvMin(0.0f, 0.0f);
    ImVec2 uvMax(1.0f, 1.0f);
    if (flipX) {
        // Mirroring by swapping the two X coordinates, rather than by uploading
        // a flipped copy of the atlas or clipping a double draw. The OpenGL3
        // backend passes UV straight through to the fragment shader
        // (`Frag_UV = UV` in imgui_impl_opengl3.cpp) and the rasteriser
        // interpolates linearly, so a rect whose uv_min.x is greater than its
        // uv_max.x samples the same texels in reverse order. That is a true
        // mirror in a single draw call, with no second texture and no scissor.
        // Verified against the backend source, see AGENTS.md 5.8.
        std::swap(uvMin.x, uvMax.x);
    }
    drawList->AddImage(ImTextureRef(atlas.texture), topLeft, ImVec2(topLeft.x + size, topLeft.y + size),
                       uvMin, uvMax, tint);
}

void WorldCanvas::addPlaceholder(ImDrawList* drawList, uint16_t itemId, const ImVec2& topLeft,
                                 float size, bool showId) {
    // A deterministic hue from the id, so the same block always looks the same
    // and two different ids are easy to tell apart.
    const uint32_t hash = static_cast<uint32_t>(itemId) * 2654435761u;
    const float hue = static_cast<float>((hash >> 8) & 0xFF) / 255.0f;
    // HSV with fixed saturation and value, converted inline so the block's
    // colour is a pure function of the item id.
    const float sector = hue * 6.0f;
    const int index = static_cast<int>(sector);
    const float fraction = sector - static_cast<float>(index);
    const float p1 = 0.55f * (1.0f - 0.35f);
    const float p2 = 0.55f * (1.0f - 0.35f * fraction);
    const float p3 = 0.55f * (1.0f - 0.35f * (1.0f - fraction));
    float rgb[3] = {0.55f, p1, 0.0f};
    switch (index % 6) {
    case 0: rgb[0] = 0.55f; rgb[1] = p3; rgb[2] = 0.0f; break;
    case 1: rgb[0] = p2; rgb[1] = 0.55f; rgb[2] = 0.0f; break;
    case 2: rgb[0] = 0.0f; rgb[1] = 0.55f; rgb[2] = p3; break;
    case 3: rgb[0] = 0.0f; rgb[1] = p2; rgb[2] = 0.55f; break;
    case 4: rgb[0] = p3; rgb[1] = 0.0f; rgb[2] = 0.55f; break;
    default: rgb[0] = 0.55f; rgb[1] = 0.0f; rgb[2] = p2; break;
    }
    const ImU32 fill = ImGui::ColorConvertFloat4ToU32(ImVec4(rgb[0], rgb[1], rgb[2], 1.0f));
    drawList->AddRectFilled(topLeft, ImVec2(topLeft.x + size, topLeft.y + size), fill);
    if (showId && size >= 14.0f) {
        char label[8];
        std::snprintf(label, sizeof(label), "%u", itemId);
        const ImVec2 textSize = ImGui::CalcTextSize(label);
        drawList->AddText(ImVec2(topLeft.x + (size - textSize.x) * 0.5f,
                                 topLeft.y + (size - textSize.y) * 0.5f),
                          ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.9f)), label);
    }
}

void WorldCanvas::draw(zephyr::bot::Bot& bot, WorldCanvasState& state, AtlasTextures& atlas,
                       size_t budget, bool performanceMode, bool hideJammerBotNames) {
    state.clickedWrenchNetId = 0;
    // Read this on every draw: a Settings click changes all live canvases now.
    state.performanceMode = performanceMode;
    // Decode a couple of queued atlases before drawing, so a world fills in
    // over a handful of frames instead of all at once.
    atlas.pump(budget);

    if (!bot.hasWorld()) {
        drawEmpty("the selected bot is not in a world");
        return;
    }
    const auto snapshot = bot.snapshot();
    const std::string_view localName = snapshot.hiddenBySignalJammer
        ? std::string_view(botDisplayName(snapshot, hideJammerBotNames)) : std::string_view{};

    // Game look: the client's own backdrop is pure black behind empty tiles,
    // with no panel chrome around the map. The child background and border are
    // pushed before the child opens and popped after it closes, so the frame
    // that the canvas draws is the map and nothing else.
    if (state.gameLook) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 255));
        ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    }

    ImGui::BeginChild("##worldcanvas", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 size = ImGui::GetContentRegionAvail();
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const bool hoveredCanvas = ImGui::IsWindowHovered();
    const ImGuiIO& io = ImGui::GetIO();

    if (state.resetViewAfterIdleSeconds > 0.0) {
        const double now = ImGui::GetTime();
        if (state.lastViewInputAt >= 0.0 &&
            now - state.lastViewInputAt >= state.resetViewAfterIdleSeconds) {
            state.zoomFactor = 1.0f;
            state.panX = 0.0f;
            state.panY = 0.0f;
            state.lastViewInputAt = -1.0;
        }
        if (hoveredCanvas && (io.MouseWheel != 0.0f || io.MouseWheelH != 0.0f ||
                              io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f ||
                              ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
                              ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
                              ImGui::IsMouseDown(ImGuiMouseButton_Middle))) {
            state.lastViewInputAt = now;
        }
    }

    const game::World& world = bot.world().world();

    // Fit the whole world into the available area, every frame, so a resize or
    // a new world is always fully visible. The world is centred, then shifted by
    // the scroll offset.
    const float worldW = static_cast<float>(std::max(1, world.width()));
    const float worldH = static_cast<float>(std::max(1, world.height()));
    // Width-fit owners (the World page) derive the tile from the width alone,
    // so the world runs edge to edge and the height overflows into the pan.
    // Everyone else fits both axes, which centres the world and leaves void
    // on the short side -- exactly right for the bot detail picture, wrong
    // for a page the user reads the world on.
    const float fitTile = state.fillWidth
                              ? size.x / worldW
                              : std::min(size.x / worldW, size.y / worldH);
    // `minTilePixels` decides whether this view scrolls. A floor on the tile
    // size keeps the tiles readable and lets a bigger world run past the edge,
    // which the wheel below scrolls to; 0 lets the world shrink until every row
    // fits, which is what the bot detail picture needs.
    //
    // `baseTile` is the neutral scale. The zoom multiplies it and is clamped
    // afterwards -- the floor is deliberately **not** reapplied after zooming,
    // or zooming out of a world that overflows the view would do nothing.
    const float baseTile = std::min(std::max(fitTile, state.minTilePixels), kMaxTilePixels);
    // A preview must be able to return to fit even in a subpixel-per-tile canvas.
    const float minZoomTile = state.resetViewAfterIdleSeconds > 0.0 && baseTile > 0.0f
                                  ? std::min(state.minZoomTilePixels, baseTile)
                                  : state.minZoomTilePixels;
    if (state.zoomFactor < kMinZoom) {
        state.zoomFactor = kMinZoom;
    } else if (state.zoomFactor > kMaxZoom) {
        state.zoomFactor = kMaxZoom;
    }
    // Normalise to the scale actually drawn, so a world resize or a tile clamp
    // cannot leave the factor claiming a zoom the draw refused.
    if (state.allowZoom) {
        const float applied = std::clamp(baseTile * state.zoomFactor, minZoomTile, kMaxTilePixels);
        state.zoomFactor = baseTile > 0.0f ? applied / baseTile : 1.0f;
    }
    float tile = std::clamp(baseTile * state.zoomFactor, minZoomTile, kMaxTilePixels);
    float drawnW = worldW * tile;
    float drawnH = worldH * tile;

    // The wheel scrolls the view while the world is bigger than the area, and
    // zooms it when the page owning the canvas allows that. Shift turns the
    // vertical wheel into a horizontal scroll; a trackpad that reports its own
    // horizontal wheel needs no modifier and never zooms. The offset is clamped
    // so the scroll stops at the world's edge instead of leaving it, and so a
    // stale offset self-corrects after a resize or a smaller world.
    if (hoveredCanvas) {
        const bool wheelHorizontal = io.MouseWheelH != 0.0f;
        const float zoomStep = std::pow(kZoomStep, io.MouseWheel);
        const bool zooms = state.allowZoom && !io.KeyShift && !wheelHorizontal &&
                           io.MouseWheel != 0.0f;
        const float step = std::max(48.0f, tile * 3.0f);
        const float dx = wheelHorizontal ? io.MouseWheelH : (io.KeyShift ? io.MouseWheel : 0.0f);
        state.panX = scrolledOffset(state.panX, dx * step, drawnW, size.x);
        if (!zooms) {
            state.panY = scrolledOffset(state.panY, io.KeyShift ? 0.0f : io.MouseWheel * step,
                                        drawnH, size.y);
        } else {
            const float proposed = std::clamp(state.zoomFactor * zoomStep, kMinZoom, kMaxZoom);
            const float zoomedTile = std::clamp(baseTile * proposed, minZoomTile, kMaxTilePixels);
            if (zoomedTile != tile) {
                const ImVec2 anchor(io.MousePos.x - (origin.x + size.x * 0.5f),
                                    io.MousePos.y - (origin.y + size.y * 0.5f));
                const ImVec2 panned =
                    zoomedOffset(ImVec2(state.panX, state.panY), anchor, zoomedTile / tile,
                                 ImVec2(worldW * zoomedTile, worldH * zoomedTile), size);
                state.panX = panned.x;
                state.panY = panned.y;
                state.zoomFactor = baseTile > 0.0f ? zoomedTile / baseTile : 1.0f;
                tile = zoomedTile;
                drawnW = worldW * tile;
                drawnH = worldH * tile;
            }
        }
    }
    if (state.followPlayer) {
        if (const auto* local = bot.localPlayer()) {
            state.panX = scrolledOffset(0.0f, (worldW * 0.5f - local->worldX / 32.0f - 0.5f) * tile,
                                       drawnW, size.x);
            state.panY = scrolledOffset(0.0f, (worldH * 0.5f - local->worldY / 32.0f - 0.5f) * tile,
                                       drawnH, size.y);
        }
    }
    const bool scrolls = drawnW > size.x + 0.5f || drawnH > size.y + 0.5f;

    const float originX = origin.x + (size.x - drawnW) * 0.5f + state.panX;
    const float originY = origin.y + (size.y - drawnH) * 0.5f + state.panY;
    const ImVec2 worldOrigin(originX, originY);

    // Game look: the client paints its backdrop behind the world and fills the
    // whole canvas with it, not the world's own rectangle -- an empty tile is
    // transparent, and what shows through it is this. The weather ids come from
    // the world blob's trailer (`baseWeather`, `currentWeather`); a weather this
    // build has no tint for leaves the canvas black, which is also what a plain
    // world looks like. Drawn first so the tile pass covers it, and skipped in
    // block mode, whose category colours are the point of that view.
    if (state.gameLook) {
        const ImVec2 farCorner(origin.x + size.x, origin.y + size.y);
        drawList->AddRectFilled(origin, farCorner, IM_COL32(0, 0, 0, 255));
        const game::WeatherTint tint =
            game::weatherTint(world.baseWeather(), world.currentWeather());
        if (tint.valid && !state.flatBlocks && !state.performanceMode) {
            const ImU32 top = rgbToU32(tint.top, 1.0f);
            const ImU32 horizon = rgbToU32(tint.horizon, 1.0f);
            drawList->AddRectFilledMultiColor(origin, farCorner, top, top, horizon, horizon);
        }
    }

    // Only the tiles that can land on screen are drawn. The range is measured from
    // the canvas's own screen origin, not from screen zero, or a child window that
    // does not start at the top left clips the right and bottom of the world away.
    const auto [firstX, lastX] =
        visibleTiles(origin.x, size.x, originX, tile, world.width());
    const auto [firstY, lastY] =
        visibleTiles(origin.y, size.y, originY, tile, world.height());

    // Pixel art must not be filtered. The D3D11 backend's default sampler is
    // linear (imgui_impl_dx11.cpp:164), and the OpenGL renderer used to force
    // GL_NEAREST on the texture itself -- which a D3D11 sampler cannot do, since
    // filtering is sampler state and the sampler belongs to the backend. This is
    // where that fidelity is restored.
    //
    // One callback pair for the whole sprite region rather than one per sprite:
    // every AddCallback is an ImDrawCmd, and a command per sprite would break
    // batching for the hundreds of tiles a world draws. The grid lines and the
    // selection rect in between are untextured primitives, so sampling does not
    // matter to them.
    const ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    if (platform.DrawCallback_SetSamplerNearest != nullptr) {
        drawList->AddCallback(platform.DrawCallback_SetSamplerNearest);
    }

    drawTileGrid(bot, state, atlas, worldOrigin, tile, firstX, firstY, lastX, lastY);

    if (state.showGrid && !state.gameLook && tile >= 8.0f) {
        const ImU32 gridColor = toU32(palette().border, 0.28f);
        for (int32_t x = firstX; x <= lastX + 1; ++x) {
            const float px = originX + static_cast<float>(x) * tile;
            drawList->AddLine(ImVec2(px, origin.y), ImVec2(px, origin.y + size.y), gridColor);
        }
        for (int32_t y = firstY; y <= lastY + 1; ++y) {
            const float py = originY + static_cast<float>(y) * tile;
            drawList->AddLine(ImVec2(origin.x, py), ImVec2(origin.x + size.x, py), gridColor);
        }
    }

    drawEntities(bot, state, atlas, worldOrigin, tile, firstX, firstY, lastX, lastY, localName);

    if (platform.DrawCallback_SetSamplerLinear != nullptr) {
        drawList->AddCallback(platform.DrawCallback_SetSamplerLinear);
    }

    if (!state.gameLook && state.selectedX >= 0) {
        const ImVec2 a(originX + static_cast<float>(state.selectedX) * tile,
                       originY + static_cast<float>(state.selectedY) * tile);
        drawList->AddRect(a, ImVec2(a.x + tile, a.y + tile), toU32(palette().accent, 1.0f), 0, 0, 1.5f);
    }

    for (const auto& marker : state.tileMarkers) {
        if (marker.x < firstX || marker.x > lastX || marker.y < firstY || marker.y > lastY) continue;
        const ImVec2 min(originX + marker.x * tile, originY + marker.y * tile);
        const ImVec2 max(min.x + tile, min.y + tile);
        drawList->AddRect(min, max, marker.color, 0, 0, 1.5f);
        if (marker.progress > 0.0f)
            drawList->AddRectFilled(ImVec2(min.x, max.y - 2.0f),
                                    ImVec2(min.x + tile * marker.progress, max.y), marker.color);
        if (!marker.label.empty() && tile >= ImGui::CalcTextSize(marker.label.c_str()).x + 4.0f)
            drawList->AddText(ImVec2(min.x + 2.0f, min.y + 1.0f), marker.color, marker.label.c_str());
    }

    // The canvas itself never acts: it reports a hovered tile every frame and a
    // clicked tile for exactly one frame, and the caller decides what that
    // means. Scrolling is not a click either -- the wheel writes the scroll
    // offset above, so a wheel over the map never moves the bot.
    state.stepDx = 0;
    state.stepDy = 0;
    state.stepHold = false;
    state.clickedX = -1;
    state.clickedY = -1;
    state.rightClickedX = -1;
    state.rightClickedY = -1;
    state.holdingTile = false;
    ImGui::InvisibleButton("##canvas", size,
                           (state.allowClick || state.allowPan)
                               ? ImGuiButtonFlags_MouseButtonLeft
                               : ImGuiButtonFlags_None);
    const bool hovered = ImGui::IsItemHovered();

    if (hovered) {
        state.hoverX = static_cast<int32_t>(std::floor((ImGui::GetMousePos().x - originX) / tile));
        state.hoverY = static_cast<int32_t>(std::floor((ImGui::GetMousePos().y - originY) / tile));
        state.holdingTile = state.allowClick && !state.allowPan && ImGui::IsItemActive() &&
                            ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
                            world.inBounds(state.hoverX, state.hoverY);
        if (state.allowClick && ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
            world.inBounds(state.hoverX, state.hoverY)) {
            state.rightClickedX = state.hoverX;
            state.rightClickedY = state.hoverY;
        }
    }

    // Drag pans the map; a press that never moves is still the walk. Both begin
    // with the same left button, so the press is held as a candidate: movement
    // past the threshold turns it into a pan, and the release publishes no click.
    // Without that split a drag would pan the map and also send the bot to
    // wherever the drag happened to end.
    if (state.allowPan) {
        if (ImGui::IsItemActivated()) {
            state.dragging = false;
            state.dragDistance = 0.0f;
        }
        if (ImGui::IsItemActive()) {
            state.dragDistance += std::fabs(io.MouseDelta.x) + std::fabs(io.MouseDelta.y);
            if (state.dragDistance > kDragThresholdPixels) {
                state.dragging = true;
            }
            if (state.dragging) {
                // Dragging moves the content with the cursor, clamped by the
                // same helper the wheel uses, so a pan cannot leave the world.
                state.panX = scrolledOffset(state.panX, io.MouseDelta.x, drawnW, size.x);
                state.panY = scrolledOffset(state.panY, io.MouseDelta.y, drawnH, size.y);
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            }
        }
        if (ImGui::IsItemDeactivated()) {
            if (!state.dragging && state.allowClick && hovered &&
                world.inBounds(state.hoverX, state.hoverY)) {
                // A click is published against the tile under the pointer at
                // release; the two can never disagree about which tile it was.
                state.clickedX = state.hoverX;
                state.clickedY = state.hoverY;
            }
            state.dragging = false;
            state.dragDistance = 0.0f;
        }
    } else if (hovered && state.allowClick &&
               ImGui::IsItemClicked(ImGuiMouseButton_Left) &&
               world.inBounds(state.hoverX, state.hoverY)) {
        // The read-only picture and any caller without drag-panning keep the
        // click-on-press behaviour it always had.
        state.clickedX = state.hoverX;
        state.clickedY = state.hoverY;
    }

    // Coordinates readout, bottom left of the map. Part of the engineering
    // overlay, so game look does not draw it.
    if (!state.gameLook) {
        const Palette p = palette();
        char zoom[32] = {};
        if (state.allowZoom && std::fabs(state.zoomFactor - 1.0f) > 0.005f) {
            std::snprintf(zoom, sizeof(zoom), "   zoom %d%%",
                          static_cast<int>(std::lround(state.zoomFactor * 100.0f)));
        }
        char readout[144];
        std::snprintf(readout, sizeof(readout), "x %d  y %d   tile %dpx   world %dx%d%s%s%s%s",
                      state.hoverX, state.hoverY, static_cast<int>(tile), world.width(),
                      world.height(), scrolls ? "   wheel scrolls" : "", zoom,
                      state.allowClick ? "   click to walk" : "",
                      state.allowPan ? "   drag to pan" : "");
        drawList->AddText(ImVec2(origin.x + 8.0f, origin.y + size.y - 22.0f),
                          toU32(p.textMuted, 1.0f), readout);

        // Hover tooltip, only while the pointer is actually over the map.
        if (hovered && world.inBounds(state.hoverX, state.hoverY)) {
            const std::string text = tooltipFor(bot, state.hoverX, state.hoverY);
            if (!text.empty()) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
                ImGui::TextUnformatted(text.c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
    }

    ImGui::EndChild();

    // The child background and border pushed before the child opened. Popped
    // after it closes, in the reverse order they were pushed.
    if (state.gameLook) {
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
    }
}

void WorldCanvas::drawTileGrid(zephyr::bot::Bot& bot, const WorldCanvasState& state,
                               AtlasTextures& atlas, const ImVec2& origin, float tile, int32_t firstX,
                               int32_t firstY, int32_t lastX, int32_t lastY) const {
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    game::World& world = bot.world().world();
    const game::ItemDatabase* items = world.items();

    // One shared lock for the whole visible rectangle: the network thread can be
    // rewriting tiles underneath, and a per tile lock would cost more than the
    // draw calls do.
    const auto guard = world.readGuard();

    if (state.flatBlocks || state.performanceMode) {
        std::unordered_map<uint16_t, ImU32> colours;
        for (int32_t y = firstY; y <= lastY; ++y) {
            const float top = origin.y + static_cast<float>(y) * tile;
            uint16_t runId = 0;
            int32_t start = firstX;
            for (int32_t x = firstX; x <= lastX + 1; ++x) {
                const auto* cell = x <= lastX ? world.tile(x, y) : nullptr;
                uint16_t id = cell == nullptr ? 0 :
                    (cell->foreground != 0 ? cell->foreground : cell->background);
                if (id == runId) continue;
                if (runId != 0) {
                    const float left = origin.x + static_cast<float>(start) * tile;
                    const float right = origin.x + static_cast<float>(x) * tile;
                    drawList->AddRectFilled({left, top}, {right, top + tile}, colours.at(runId));
                }
                if (id != 0) {
                    auto [entry, fresh] = colours.try_emplace(id, 0);
                    if (fresh) {
                        const auto* definition = items != nullptr ? items->find(id) : nullptr;
                        if (!state.performanceMode || definition == nullptr ||
                            definition->actionType != game::itemType::kSeed) {
                            entry->second = blockColor(id, definition != nullptr ? definition->actionType : 0);
                            if (state.performanceMode && definition != nullptr) {
                                auto atlasState = AtlasTextures::EntryState::Missing;
                                game::BgraColor colour;
                                if (atlas.itemColour(*definition, game::tileSpriteRect(
                                        world, x, y, cell->foreground == 0), atlasState, colour)) {
                                    entry->second = IM_COL32(colour.r, colour.g, colour.b, 255);
                                }
                            }
                        }
                    }
                    if (entry->second == 0) id = 0;
                }
                runId = id;
                start = x;
            }
        }
        return;
    }

    for (int32_t y = firstY; y <= lastY; ++y) {
        for (int32_t x = firstX; x <= lastX; ++x) {
            const game::Tile* worldTile = world.tile(x, y);
            if (worldTile == nullptr) {
                continue;
            }
            const ImVec2 topLeft(origin.x + static_cast<float>(x) * tile,
                                 origin.y + static_cast<float>(y) * tile);

            if (worldTile->background != 0) {
                const game::SpriteRect rect = game::tileSpriteRect(world, x, y, true);
                AtlasTextures::EntryState status = AtlasTextures::EntryState::Missing;
                const game::ItemDefinition* item =
                    items != nullptr ? items->find(worldTile->background) : nullptr;
                AtlasRef ref;
                if (item != nullptr) {
                    ref = atlas.acquireSprite(*item, rect, status);
                }
                if (ref.ready()) {
                    addSprite(drawList, ref, topLeft, tile, IM_COL32_WHITE,
                              worldTile->isFlippedX());
                } else if (state.showMissingIds && status == AtlasTextures::EntryState::Missing) {
                    // Only a genuinely absent atlas gets the id block. A sprite
                    // that is merely Pending (still decoding) must draw nothing:
                    // painting it as a placeholder for a frame or two after it
                    // was evicted is what made the world blink.
                    addPlaceholder(drawList, worldTile->background, topLeft, tile, tile >= 22.0f);
                }
            }

            if (worldTile->foreground == 0) {
                continue;
            }
            const game::ItemDefinition* item =
                items != nullptr ? items->find(worldTile->foreground) : nullptr;

            // Only a grown crop is a tree. A newly planted seed is the seed
            // itself, composited from seed.rttex rather than its future trunk.
            if (worldTile->isSeedling() && item != nullptr && item->isSeedItem()) {
                AtlasTextures::EntryState seedStatus = AtlasTextures::EntryState::Missing;
                const AtlasRef ref = atlas.acquireSprite(*item, seedStatus);
                if (ref.ready()) {
                    addSprite(drawList, ref, topLeft, tile, IM_COL32_WHITE, worldTile->isFlippedX());
                    continue;
                }
                if (state.showMissingIds && seedStatus == AtlasTextures::EntryState::Missing) {
                    addPlaceholder(drawList, worldTile->foreground, topLeft, tile, tile >= 22.0f);
                }
                continue;
            }

            // A grown seed is drawn as its tree: trunk, then leaves over it.
            game::SpriteRect trunk;
            game::SpriteRect leaves;
            // Hoisted: the placeholder below needs to know whether the sprite is
            // Missing (draw an id block) or merely Pending (draw nothing).
            AtlasTextures::EntryState status = AtlasTextures::EntryState::Missing;
            const bool isTree = item != nullptr && item->isSeedItem() &&
                                game::treeSpriteRects(*item, trunk, leaves);
            if (isTree) {
                const AtlasRef ref = atlas.acquireTree(*item, trunk, leaves, status);
                if (ref.ready()) {
                    addSprite(drawList, ref, topLeft, tile, IM_COL32_WHITE, worldTile->isFlippedX());
                    continue;
                }
                // The tree has not been flattened yet, so the plain sprite is
                // still better than a blank block.
                const game::SpriteRect rect = game::tileSpriteRect(world, x, y, false);
                AtlasRef plain = atlas.acquireSprite(*item, rect, status);
                if (plain.ready()) {
                    addSprite(drawList, plain, topLeft, tile, IM_COL32_WHITE,
                              worldTile->isFlippedX());
                    continue;
                }
            } else {
                const game::SpriteRect rect = game::tileSpriteRect(world, x, y, false);
                // The rect is the test, not the coordinates. The atlas cell
                // (0,0) is a real cell: Cave Dirt, Coral and Adventure Rope
                // Piton all keep their art there, and a guard on
                // `rect.x != 0 || rect.y != 0` left those blocks undrawn
                // (a ghost tile: the world knew it was there and the screen
                // showed nothing). An unknown item has no sprite at all, and
                // the rect says so.
                if (item != nullptr && rect.hasSprite()) {
                    const AtlasRef ref = atlas.acquireSprite(*item, rect, status);
                    if (ref.ready()) {
                        addSprite(drawList, ref, topLeft, tile, IM_COL32_WHITE,
                                  worldTile->isFlippedX());
                        continue;
                    }
                }
            }
            if (state.showMissingIds && status == AtlasTextures::EntryState::Missing) {
                addPlaceholder(drawList, worldTile->foreground, topLeft, tile, tile >= 22.0f);
            }

            // A sign is labelled on the tile when there is room for the text.
            if (worldTile->isSign() && !worldTile->signText.empty() && tile >= 20.0f) {
                const ImVec2 inset(topLeft.x + tile * 0.12f, topLeft.y + tile * 0.30f);
                drawList->AddText(inset, IM_COL32(20, 20, 20, 255), worldTile->signText.c_str());
            }
        }
    }
}

void WorldCanvas::drawEntities(zephyr::bot::Bot& bot, WorldCanvasState& state,
                               AtlasTextures& atlas, const ImVec2& origin, float tile, int32_t firstX,
                               int32_t firstY, int32_t lastX, int32_t lastY,
                               std::string_view localName) const {
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    // The bounds are widened to float explicitly: a tile index is an int, and
    // the implicit conversion is a -Wconversion warning, which CI treats as an
    // error.
    const float minX = static_cast<float>(firstX) - 1.0f;
    const float maxX = static_cast<float>(lastX) + 1.0f;
    const float minY = static_cast<float>(firstY) - 1.0f;
    const float maxY = static_cast<float>(lastY) + 1.0f;
    auto inView = [&](float x, float y) { return x >= minX && x <= maxX && y >= minY && y <= maxY; };

    // Dropped items.
    if (state.showDrops && !state.performanceMode && bot.hasWorld()) {
        for (const game::DroppedItem& drop : bot.world().world().droppedItems()) {
            // World coordinates are pixels. Keep the fractional tile position;
            // tileX()/tileY() deliberately truncate it for quizzes and culling.
            const float dropX = drop.x / 32.0f;
            const float dropY = drop.y / 32.0f;
            if (drop.itemId == 0 || !inView(dropX, dropY)) {
                continue;
            }
            const float size = tile * state.dropScale;
            const float inset = (tile - size) * 0.5f;
            const ImVec2 topLeft(origin.x + dropX * tile + inset, origin.y + dropY * tile + inset);
            if (state.flatBlocks) {
                // Drops are always shown as a bright id block; a white outline
                // makes them stand out from the terrain blocks.
                addCategoryBlock(drawList, drop.itemId, 0, topLeft, size, false);
                drawList->AddRect(topLeft, ImVec2(topLeft.x + size, topLeft.y + size),
                                  IM_COL32(255, 255, 255, 200), 0.0f, 1.5f);
                continue;
            }
            AtlasTextures::EntryState status = AtlasTextures::EntryState::Missing;
            if (bot.items() == nullptr) {
                continue;
            }
            const AtlasRef ref = atlas.acquireSprite(*bot.items(), drop.itemId, status);
            if (ref.ready()) {
                addSprite(drawList, ref, topLeft, size, IM_COL32_WHITE);
            } else {
                addPlaceholder(drawList, drop.itemId, topLeft, size, size >= 22.0f);
            }
        }
    }

    // Non player characters.
    if (bot.hasWorld()) {
        const auto npcs=bot.world().world().npcs();
        const auto now=static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        for (const game::Npc& npc : npcs) {
            // Use the same movement snapshot as hunting; keep sub-tile pixels until rendering.
            const auto position=npc.positionAt(now);
            if(!position) continue;
            const float nx=position->first/32.0f,ny=position->second/32.0f;
            if (!inView(nx,ny)) {
                continue;
            }
            const ImVec2 centre(origin.x + (nx + 0.5f) * tile,
                                origin.y + (ny + 0.5f) * tile);
            drawList->AddCircleFilled(centre, tile * 0.3f, toU32(palette().warning, 0.9f), 12);
            if (tile >= 14.0f) {
                char label[24];
                std::snprintf(label, sizeof(label), "npc %u", npc.id);
                drawList->AddText(ImVec2(centre.x + tile * 0.35f, centre.y - tile * 0.4f),
                                  toU32(palette().warning, 1.0f), label);
            }
        }
    }

    const bool wrenchMode = state.showWrenches && state.allowClick;
    AtlasRef wrench;
    if (wrenchMode) {
        const auto* items = bot.items();
        auto status = AtlasTextures::EntryState::Missing;
        if (items != nullptr) wrench = atlas.acquireSprite(*items, protocol::actionId::kWrenchItemId, status);
        const auto& world = bot.world().world();
        const auto guard = world.readGuard();
        const float size = std::min(tile * 0.82f, 40.0f);
        const float inset = (tile - size) * 0.5f;
        for (int32_t y = firstY; y <= lastY; ++y) {
            for (int32_t x = firstX; x <= lastX; ++x) {
                const auto* cell = world.tile(x, y);
                if (cell == nullptr || !cell->isWrenchable(items)) continue;
                const ImVec2 topLeft(origin.x + static_cast<float>(x) * tile + inset,
                                     origin.y + static_cast<float>(y) * tile + inset);
                drawWrenchIcon(drawList, wrench, topLeft, size);
            }
        }
    }

    // Players, the local one last so it sits on top.
    if (state.showPlayers) {
        std::vector<const game::Player*> players = bot.players().snapshot();
        std::stable_partition(players.begin(), players.end(),
                              [](const game::Player* p) { return !p->isLocal; });
        for (const game::Player* player : players) {
            if (!inView(static_cast<float>(player->x), static_cast<float>(player->y))) {
                continue;
            }
            const bool showWrench = player->netId > 0 && wrenchMode;
            const std::string_view displayName = player->isLocal && !localName.empty()
                ? localName : std::string_view(player->name);
            if (drawCharacter(*player, atlas, origin, tile, state.flatBlocks || state.performanceMode,
                              showWrench, bot.items(), wrench, displayName)) {
                state.clickedWrenchNetId = player->netId;
            }
        }
    }
}

void WorldCanvas::drawWrenchIcon(ImDrawList* draw, const AtlasRef& wrench,
                                 const ImVec2& topLeft, float size) {
    if (wrench.ready()) {
        addSprite(draw, wrench, topLeft, size, IM_COL32_WHITE);
        return;
    }
    const float width = ImGui::CalcTextSize(icon::Wrench).x * size / ImGui::GetFontSize();
    draw->AddText(ImGui::GetFont(), size, ImVec2(topLeft.x + (size - width) * 0.5f, topLeft.y),
                  IM_COL32(210, 224, 232, 255), icon::Wrench);
}

bool WorldCanvas::drawCharacter(const game::Player& player, AtlasTextures& atlas,
                                const ImVec2& origin, float tile, bool flatBlocks, bool showWrench,
                                const game::ItemDatabase* items, const AtlasRef& wrench,
                                std::string_view displayName) const {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float size = std::max(tile, kMinCharacterPixels);
    const ImVec2 anchor(origin.x + (player.worldX / 32.0f + 0.5f) * tile,
                        origin.y + (player.worldY + game::kPlayerFeetOffsetPixels) / 32.0f * tile);
    const ImU32 nameColor = playerColor(player.name, player.netId, player.isLocal);
    if (flatBlocks) {
        draw->AddCircleFilled(ImVec2(anchor.x, anchor.y - tile * 0.5f),
                              std::max(2.0f, size * 0.30f), nameColor, 12);
    } else {
        const bool left = player.direction == 1;
        const ImVec2 topLeft(anchor.x - size * 0.5f, anchor.y - size * (28.0f / 32.0f));
        auto status = AtlasTextures::EntryState::Missing;
        const auto head = atlas.acquireSprite("player_head.rttex", {0, 0, 32}, status);
        const auto face = atlas.acquireSprite("player_face.rttex", {0, 0, 32}, status);
        const ImU32 skin = packedTint(player.skinColor);
        const ImU32 hair = packedTint(player.hairColor);
        const auto clothing = [&](size_t slot) {
            if (items != nullptr && player.clothing[slot] != 0) {
                return atlas.acquireSprite(*items, player.clothing[slot], status);
            }
            return AtlasRef{};
        };
        auto wear = [&](size_t slot) {
            const ImU32 tint = slot == game::clothingSlot::kHand || slot == game::clothingSlot::kShirt
            ? skin : slot == game::clothingSlot::kHair ? hair : IM_COL32_WHITE;
            addSprite(draw, clothing(slot), topLeft, size, tint, left);
        };
        // Existing full-cell layers; the retail animation rig is unknown.
        wear(game::clothingSlot::kBack);
        wear(game::clothingSlot::kAnces);
        addSprite(draw, head, topLeft, size, skin, left);
        wear(game::clothingSlot::kFeet);
        wear(game::clothingSlot::kPants);
        wear(game::clothingSlot::kShirt);
        wear(game::clothingSlot::kHand);
        addSprite(draw, face, topLeft, size, IM_COL32_WHITE, left);
        wear(game::clothingSlot::kFace);
        // The wire mapping is documented century-slot order; the catalogue
        // stores the hair sprite in kMask (7). Until a capture resolves that
        // naming mismatch, tint the known hair texture rather than all slot 7.
        const auto* hairItem = items != nullptr ? items->find(player.clothing[game::clothingSlot::kMask])
                                                 : nullptr;
        addSprite(draw, clothing(game::clothingSlot::kMask), topLeft, size,
                  hairItem != nullptr && hairItem->textureFile.starts_with("player_hair")
                      ? hair : IM_COL32_WHITE, left);
        wear(game::clothingSlot::kHair);
        wear(game::clothingSlot::kNecklace);
        if (!head.ready()) {
            draw->AddCircleFilled(ImVec2(anchor.x, anchor.y - tile * 0.5f),
                                  std::max(2.0f, size * 0.30f), player.skinColor != 0 ? skin : nameColor, 12);
        }
    }
    if (!displayName.empty() && (showWrench || player.isLocal || tile >= 10.0f)) {
        const std::string name = game::colorStripped(displayName);
        const float nameWidth = ImGui::CalcTextSize(name.c_str()).x;
        const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
        const float wrenchSize = ImGui::GetFontSize();
        const float wrenchWidth = showWrench ? gap + wrenchSize : 0.0f;
        const ImVec2 pos(anchor.x - (nameWidth + wrenchWidth) * 0.5f,
                         anchor.y - size - ImGui::GetFontSize() - 2.0f);
        draw->AddText(ImVec2(pos.x + 1.0f, pos.y + 1.0f), IM_COL32(0, 0, 0, 220), name.c_str());
        draw->AddText(pos, nameColor, name.c_str());
        if (showWrench) {
            // Register the button before the canvas so it owns the click
            // wherever its hit area overlaps a tile.
            const ImVec2 cursor = ImGui::GetCursorScreenPos();
            const ImVec2 iconPos(pos.x + nameWidth + gap, pos.y);
            ImGui::SetCursorScreenPos(iconPos);
            ImGui::PushID(player.netId);
            const bool clicked = ImGui::InvisibleButton("##player_wrench", ImVec2(wrenchSize, wrenchSize));
            ImGui::PopID();
            drawWrenchIcon(draw, wrench, iconPos, wrenchSize);
            if (ImGui::IsItemHovered()) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                ImGui::SetTooltip("Open player wrench menu");
            }
            ImGui::SetCursorScreenPos(cursor);
            return clicked;
        }
    }
    return false;
}
std::string WorldCanvas::tooltipFor(const zephyr::bot::Bot& bot, int32_t x, int32_t y) const {
    const game::World& world = bot.world().world();
    const game::Tile* tile = world.tile(x, y);
    if (tile == nullptr) {
        return {};
    }
    const game::ItemDatabase* items = world.items();
    char buffer[192];
    std::snprintf(buffer, sizeof(buffer), "tile %d, %d\n", x, y);
    std::string text = buffer;

    auto append = [&](const char* label, uint16_t itemId) {
        if (itemId == 0) {
            return;
        }
        const std::string name = items != nullptr ? items->nameOf(itemId) : std::string();
        if (name.empty()) {
            std::snprintf(buffer, sizeof(buffer), "%s #%u\n", label, itemId);
        } else {
            std::snprintf(buffer, sizeof(buffer), "%s #%u %s\n", label, itemId, name.c_str());
        }
        text += buffer;
    };
    append("background", tile->background);
    append("foreground", tile->foreground);
    if (tile->hasExtra()) {
        std::snprintf(buffer, sizeof(buffer), "object: %s\n", tile->extraName());
        text += buffer;
        if (!tile->signText.empty()) {
            text += "\"" + tile->signText + "\"\n";
        }
    }

    const std::vector<game::DroppedItem> drops = world.droppedItems();
    for (const game::DroppedItem& drop : drops) {
        if (drop.tileX() == x && drop.tileY() == y) {
            const std::string name = items != nullptr ? items->nameOf(drop.itemId) : std::string();
            std::snprintf(buffer, sizeof(buffer), "dropped #%u x%u %s\n", drop.itemId, drop.count,
                          name.c_str());
            text += buffer;
        }
    }
    return text;
}

} // namespace zephyr::ui
