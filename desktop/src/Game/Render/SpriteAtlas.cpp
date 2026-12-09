#include "Game/Render/SpriteAtlas.hpp"

#include <cstdlib>
#include <cstring>

namespace zephyr::game {

namespace {

/// Atlases are a 32 wide grid of 32 pixel sprites.
constexpr int kSpritesPerRow = 32;

/// Neighbour masks for the two "which of my neighbours match" render types.
/// The values map a bitmask onto the offset of the right variant inside the
/// item's sprite block; both tables come from the reference renderers.
constexpr uint8_t kLut4Bit[16] = {12, 11, 15, 8, 14, 7, 13, 2, 10, 9, 6, 4, 5, 3, 1, 0};

constexpr uint8_t kLut8Bit[256] = {
    12, 12, 11, 11, 12, 12, 11, 11, 29, 29, 43, 43, 29, 29, 7,  7,  12, 12, 11, 11, 12, 12, 11, 11,
    29, 29, 43, 43, 29, 29, 7,  7,  10, 10, 9,  9,  10, 10, 9,  9,  45, 45, 33, 33, 45, 45, 32, 32,
    10, 10, 9,  10, 10, 10, 10, 9,  5,  5,  31, 31, 5,  5,  3,  3,  12, 12, 11, 11, 12, 12, 11, 11,
    29, 29, 43, 43, 29, 29, 7,  7,  12, 12, 11, 11, 12, 12, 11, 11, 29, 29, 43, 43, 29, 29, 7,  7,
    10, 10, 10, 10, 10, 10, 10, 9,  45, 45, 33, 33, 45, 45, 32, 32, 10, 10, 9,  9,  10, 10, 9,  9,
    5,  5,  31, 31, 5,  5,  3,  3,  30, 30, 44, 8,  30, 30, 44, 8,  28, 28, 42, 41, 28, 28, 40, 2,
    30, 30, 44, 8,  30, 30, 44, 8,  28, 28, 42, 41, 28, 28, 40, 2,  28, 28, 36, 35, 28, 6,  36, 35,
    39, 39, 27, 23, 39, 39, 24, 18, 46, 28, 36, 35, 6,  6,  36, 35, 37, 37, 26, 22, 37, 37, 19, 15,
    10, 10, 44, 8,  10, 10, 44, 8,  28, 28, 42, 41, 28, 28, 40, 2,  10, 10, 44, 8,  10, 10, 44, 8,
    28, 28, 42, 41, 28, 28, 40, 2,  28, 46, 34, 4,  28, 6,  34, 4,  38, 38, 25, 20, 38, 38, 21, 16,
    28, 28, 34, 4,  6,  6,  34, 4,  1,  1,  17, 14, 1,  1,  13, 0};

/// True when the neighbour holds the same item in the same layer.
bool sameItem(const World& world, int32_t x, int32_t y, uint16_t itemId, bool background) {
    const Tile* neighbour = world.tile(x, y);
    if (neighbour == nullptr) {
        return false;
    }
    const uint16_t value = background ? neighbour->background : neighbour->foreground;
    return value != 0 && value == itemId;
}

/// Applies a sprite offset, but only when the result still lands inside the
/// atlas; a variant that would run off the edge leaves the base sprite alone.
void offsetSprite(SpriteRect& rect, int offsetX, int offsetY) {
    const int x = rect.x / kTilePixels + offsetX;
    const int y = rect.y / kTilePixels + offsetY;
    if (x < 0 || y < 0 || x >= kSpritesPerRow || y >= kSpritesPerRow) {
        return;
    }
    rect.x = x * kTilePixels;
    rect.y = y * kTilePixels;
}

} // namespace

SpriteRect spriteRect(const ItemDefinition& item) {
    SpriteRect rect;
    rect.x = static_cast<int>(item.textureX) * kTilePixels;
    rect.y = static_cast<int>(item.textureY) * kTilePixels;
    rect.size = kTilePixels;
    return rect;
}

SpriteRect itemSpriteRect(const ItemDatabase& items, uint32_t itemId) {
    const ItemDefinition* item = items.find(itemId);
    if (item == nullptr) {
        return {};
    }
    return spriteRect(*item);
}

SpriteRect tileSpriteRect(const World& world, int32_t x, int32_t y, bool background) {
    const Tile* tile = world.tile(x, y);
    if (tile == nullptr) {
        return {};
    }
    const uint16_t itemId = background ? tile->background : tile->foreground;
    if (itemId == 0) {
        return {};
    }

    // The item database is the only place that knows how an item connects. A
    // tile whose item is unknown has no sprite, and the caller falls back to
    // drawing the item id instead of guessing a rectangle.
    const ItemDatabase* database = world.items();
    if (database == nullptr) {
        return {};
    }
    const ItemDefinition* item = database->find(itemId);
    if (item == nullptr) {
        return {};
    }

    SpriteRect rect = spriteRect(*item);
    const int32_t selfX = x;
    const int32_t selfY = y;

    switch (item->renderTypeValue) {
    case renderType::kFiller:
    case renderType::kSingle:
    case renderType::kAttachToWall5:
    case renderType::kDiagonal:
        break;

    case renderType::kDirect8: {
        unsigned mask = 0;
        if (sameItem(world, selfX - 1, selfY - 1, itemId, background)) mask |= 1u << 0;
        if (sameItem(world, selfX, selfY - 1, itemId, background)) mask |= 1u << 1;
        if (sameItem(world, selfX + 1, selfY - 1, itemId, background)) mask |= 1u << 2;
        if (sameItem(world, selfX + 1, selfY, itemId, background)) mask |= 1u << 3;
        if (sameItem(world, selfX + 1, selfY + 1, itemId, background)) mask |= 1u << 4;
        if (sameItem(world, selfX, selfY + 1, itemId, background)) mask |= 1u << 5;
        if (sameItem(world, selfX - 1, selfY + 1, itemId, background)) mask |= 1u << 6;
        if (sameItem(world, selfX - 1, selfY, itemId, background)) mask |= 1u << 7;
        const uint8_t variant = kLut8Bit[mask];
        offsetSprite(rect, variant % 8, variant / 8);
        break;
    }

    case renderType::kDirect4:
    case renderType::kAttachToWall4: {
        unsigned mask = 0;
        if (sameItem(world, selfX, selfY - 1, itemId, background)) mask |= 1u << 0;
        if (sameItem(world, selfX - 1, selfY, itemId, background)) mask |= 1u << 1;
        if (sameItem(world, selfX + 1, selfY, itemId, background)) mask |= 1u << 2;
        if (sameItem(world, selfX, selfY + 1, itemId, background)) mask |= 1u << 3;
        const uint8_t variant = kLut4Bit[mask];
        offsetSprite(rect, variant % 8, variant / 8);
        break;
    }

    case renderType::kHorizontal:
    case renderType::kCavePlatform: {
        const bool right = sameItem(world, selfX + 1, selfY, itemId, background);
        const bool left = sameItem(world, selfX - 1, selfY, itemId, background);
        const int offset = right ? (left ? 1 : 0) : (left ? 2 : 3);
        offsetSprite(rect, offset, 0);
        break;
    }

    case renderType::kVertical: {
        const bool top = sameItem(world, selfX, selfY - 1, itemId, background);
        const bool bottom = sameItem(world, selfX, selfY + 1, itemId, background);
        const int offset = top ? (bottom ? 1 : 2) : (bottom ? 0 : 3);
        offsetSprite(rect, offset, 0);
        break;
    }

    case renderType::kRandom: {
        // The game varies these tiles per position rather than per load, so the
        // same tile always draws the same variant.
        const int64_t seed = static_cast<int64_t>(selfX) * 7919 + static_cast<int64_t>(selfY) * 7919;
        const int offset = static_cast<int>(std::llabs(seed) % 4);
        offsetSprite(rect, offset, 0);
        break;
    }

    default:
        break;
    }

    // An active tile shows the second frame of its pair.
    if (tile->isOn()) {
        offsetSprite(rect, 1, 0);
    }
    return rect;
}

bool treeSpriteRects(const ItemDefinition& seed, SpriteRect& trunk, SpriteRect& leaves) {
    if (!seed.hasTreeSprites()) {
        return false;
    }
    trunk.x = static_cast<int>(seed.treeBaseSprite) * kTilePixels;
    trunk.y = kTreeTrunkRow * kTilePixels;
    trunk.size = kTilePixels;
    leaves.x = static_cast<int>(seed.treeOverlaySprite) * kTilePixels;
    leaves.y = kTreeLeafRow * kTilePixels;
    leaves.size = kTilePixels;
    return true;
}

SeedSprite seedSprite(const ItemDefinition& item) {
    constexpr int size = 16;
    const auto mix = [](uint8_t a, uint8_t b) {
        return static_cast<uint8_t>((a + b) / 2);
    };
    const auto& base = item.baseColor;
    const auto& overlay = item.overlayColor;
    return {{item.seedBaseSprite * size, 0, size},
            {item.seedOverlaySprite * size, size, size},
            base,
            {mix(base.b, overlay.b), mix(base.g, overlay.g), mix(base.r, overlay.r), 255}};
}

void tintSprite(AtlasImage& atlas, const SpriteRect& rect, const BgraColor& tint) {
    if (tint.isWhite() || atlas.empty() || !rect.valid(atlas.width, atlas.height)) {
        return;
    }
    const float r = static_cast<float>(tint.r) / 255.0f;
    const float g = static_cast<float>(tint.g) / 255.0f;
    const float b = static_cast<float>(tint.b) / 255.0f;
    for (int y = rect.y; y < rect.y + rect.size; ++y) {
        for (int x = rect.x; x < rect.x + rect.size; ++x) {
            const size_t offset =
                (static_cast<size_t>(y) * static_cast<size_t>(atlas.width) + static_cast<size_t>(x)) * 4u;
            if (offset + 3 >= atlas.rgba.size() || atlas.rgba[offset + 3] == 0) {
                continue;
            }
            atlas.rgba[offset] = static_cast<uint8_t>(static_cast<int>(atlas.rgba[offset] * r));
            atlas.rgba[offset + 1] = static_cast<uint8_t>(static_cast<int>(atlas.rgba[offset + 1] * g));
            atlas.rgba[offset + 2] = static_cast<uint8_t>(static_cast<int>(atlas.rgba[offset + 2] * b));
        }
    }
}

void blendOver(AtlasImage& destination, const AtlasImage& source, int atX, int atY) {
    for (int y = 0; y < source.height; ++y) {
        const int dy = atY + y;
        if (dy < 0 || dy >= destination.height) {
            continue;
        }
        for (int x = 0; x < source.width; ++x) {
            const int dx = atX + x;
            if (dx < 0 || dx >= destination.width) {
                continue;
            }
            const size_t from = (static_cast<size_t>(y) * static_cast<size_t>(source.width) +
                                 static_cast<size_t>(x)) * 4u;
            const size_t to = (static_cast<size_t>(dy) * static_cast<size_t>(destination.width) +
                              static_cast<size_t>(dx)) * 4u;
            const uint8_t alpha = source.rgba[from + 3];
            if (alpha == 0) {
                continue;
            }
            if (alpha == 255) {
                std::memcpy(&destination.rgba[to], &source.rgba[from], 4);
                continue;
            }
            // Straight alpha: weight the source by its own coverage and let the
            // destination show through the rest.
            for (size_t channel = 0; channel < 3; ++channel) {
                const int src = source.rgba[from + channel] * alpha;
                const int dst = destination.rgba[to + channel] * (255 - alpha);
                destination.rgba[to + channel] = static_cast<uint8_t>((src + dst + 127) / 255);
            }
            destination.rgba[to + 3] = static_cast<uint8_t>(
                alpha + destination.rgba[to + 3] * (255 - alpha) / 255);
        }
    }
}

bool compositeTree(const AtlasImage& atlas, const SpriteRect& trunk, const SpriteRect& leaves,
                   const BgraColor& trunkColor, const BgraColor& leafColor, AtlasImage& out) {
    if (trunk.size != kTilePixels || leaves.size != kTilePixels) {
        return false;
    }
    return compositeSprites(atlas, trunk, leaves, trunkColor, leafColor, out);
}

bool compositeSprites(const AtlasImage& atlas, const SpriteRect& base, const SpriteRect& overlay,
                      const BgraColor& baseTint, const BgraColor& overlayTint, AtlasImage& out) {
    AtlasImage baseImage;
    AtlasImage overlayImage;
    if (base.size != overlay.size || !copySprite(atlas, base, baseImage) ||
        !copySprite(atlas, overlay, overlayImage)) {
        return false;
    }
    const SpriteRect local{0, 0, base.size};
    tintSprite(baseImage, local, baseTint);
    tintSprite(overlayImage, local, overlayTint);
    out = {base.size, base.size, std::vector<uint8_t>(baseImage.rgba.size(), 0)};
    blendOver(out, baseImage, 0, 0);
    blendOver(out, overlayImage, 0, 0);
    return true;
}

bool copySprite(const AtlasImage& atlas, const SpriteRect& rect, AtlasImage& out) {
    if (atlas.empty() || !rect.valid(atlas.width, atlas.height)) {
        return false;
    }
    out.width = rect.size;
    out.height = rect.size;
    out.rgba.assign(static_cast<size_t>(rect.size) * static_cast<size_t>(rect.size) * 4u, 0);
    for (int y = 0; y < rect.size; ++y) {
        const size_t from =
            (static_cast<size_t>(rect.y + y) * static_cast<size_t>(atlas.width) +
             static_cast<size_t>(rect.x)) * 4u;
        const size_t to = (static_cast<size_t>(y) * static_cast<size_t>(rect.size)) * 4u;
        std::memcpy(out.rgba.data() + to, atlas.rgba.data() + from,
                    static_cast<size_t>(rect.size) * 4u);
    }
    return true;
}

} // namespace zephyr::game
