#pragma once

// Turning an item plus its neighbours into a rectangle of sprite sheet.
//
// Every tile is 32x32 and the atlases are a 32 wide grid of those, so a sprite
// is addressed by (texture_x, texture_y) in tile units. Terrain that connects to
// its neighbours stores several variants in a row or a block under its base
// coordinates, and `renderType` says which arrangement to use.
//
// The rules below are ported from the two working reference implementations
// (arvcx/GTBot-JS and the GrowNest web renderer) and are exercised by the
// engine test suite. They live here rather than in the UI so the arithmetic can
// be tested without a window.

#include <cstdint>

#include "Game/Items/ItemDatabase.hpp"
#include "Game/Render/Rttex.hpp"
#include "Game/World/World.hpp"

namespace zephyr::game {

/// A rectangle inside an atlas, in pixels.
struct SpriteRect {
    int x = 0;
    int y = 0;
    /// The sprite's edge in pixels. **Zero means "there is no sprite"**, and
    /// that is not the same as the atlas cell (0,0): Cave Dirt, Coral and
    /// Adventure Rope Piton all keep their art in the top-left cell, so a
    /// renderer that treated `x == 0 && y == 0` as "no sprite" left those
    /// blocks undrawn (a ghost tile). The size is what says so.
    int size = 0;

    /// True when the rect names a real sprite.
    [[nodiscard]] bool hasSprite() const noexcept { return size > 0; }

    [[nodiscard]] bool valid(int atlasWidth, int atlasHeight) const noexcept {
        return size > 0 && x >= 0 && y >= 0 && x + size <= atlasWidth && y + size <= atlasHeight;
    }
};

/// Tree composites read two fixed rows of tiles_page: the trunk and the leaves.
inline constexpr const char* kTreeAtlas = "tiles_page1.rttex";
inline constexpr int kTreeTrunkRow = 19;
inline constexpr int kTreeLeafRow = 18;
inline constexpr const char* kSeedAtlas = "seed.rttex";

struct SeedSprite {
    SpriteRect base;
    SpriteRect overlay;
    BgraColor baseTint;
    BgraColor overlayTint;
};

/// The seed icon's two 16px layers and their item-specific tints.
[[nodiscard]] SeedSprite seedSprite(const ItemDefinition& item);

/// Sprite for a plain item, ignoring neighbours.
[[nodiscard]] SpriteRect spriteRect(const ItemDefinition& item);

/// Sprite for the tile at (x, y), resolving the connection variant its
/// `renderType` asks for. `background` picks the background item rather than
/// the foreground one, because the two connect independently.
[[nodiscard]] SpriteRect tileSpriteRect(const World& world, int32_t x, int32_t y, bool background);

/// Sprite of a dropped item or of a worn clothing piece: always the base
/// variant, with no neighbour logic.
[[nodiscard]] SpriteRect itemSpriteRect(const ItemDatabase& items, uint32_t itemId);

/// Trunk and leaf rectangles of a seed's tree, or false when the item is not a
/// seed that carries tree sprites.
[[nodiscard]] bool treeSpriteRects(const ItemDefinition& seed, SpriteRect& trunk, SpriteRect& leaves);

/// Multiplies a sprite's tint by a packed colour, as the client does when it
/// paints a tree. Alpha is left alone and fully transparent pixels are skipped,
/// which is what keeps the edge of a sprite from picking up a halo.
void tintSprite(AtlasImage& atlas, const SpriteRect& rect, const BgraColor& tint);

/// Blends `source` over `destination` with straight (non premultiplied) alpha.
void blendOver(AtlasImage& destination, const AtlasImage& source, int atX, int atY);

/// Flattens a tree into a single tile sized image: the trunk first, then the
/// leaves over it, each multiplied by its own colour. Returns false when
/// either rectangle is outside the atlas, so the caller can fall back to
/// drawing the item id rather than a half built tree.
[[nodiscard]] bool compositeTree(const AtlasImage& atlas, const SpriteRect& trunk,
                                 const SpriteRect& leaves, const BgraColor& trunkColor,
                                 const BgraColor& leafColor, AtlasImage& out);

/// Tints and composites two equal-sized sprites from the same atlas.
[[nodiscard]] bool compositeSprites(const AtlasImage& atlas, const SpriteRect& base,
                                    const SpriteRect& overlay, const BgraColor& baseTint,
                                    const BgraColor& overlayTint, AtlasImage& out);

/// Blends a single sprite of `atlas` into a tile sized image without tinting,
/// which is what a dropped item or a clothing piece needs.
[[nodiscard]] bool copySprite(const AtlasImage& atlas, const SpriteRect& rect, AtlasImage& out);

} // namespace zephyr::game
