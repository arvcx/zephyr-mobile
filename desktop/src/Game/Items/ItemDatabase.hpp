#pragma once

// Item database.
//
// Primary source: the game's own `items.dat`. The record layout below was
// verified byte for byte against a real v26 file: all 16386 records of a stock
// file parse and the cursor lands exactly on the last byte.
//
//   u16 version
//   u32 count
//   repeated count times:
//     u32 id
//     u16 flags
//     u8  actionType
//     u8  material
//     u16 nameLength, name bytes    (XOR obfuscated, key offset id % 16)
//     u16 textureFileLength, bytes
//     u32 textureHash
//     u8  visualEffect
//     u32 cookingIngredient
//     u8  textureX
//     u8  textureY
//     u8  renderType
//     u8  isStripeyWallpaper
//     u8  collisionType
//     u8  blockHealth
//     u32 dropChanceOrHitReset
//     u8  clothingType
//     u16 rarity
//     u8  maxItem
//     ... audio and pet strings ...
//     u8  seedBaseSprite, seedOverlaySprite, treeBaseSprite, treeOverlaySprite
//     u32 baseColor, overlayColor   (BGRA)
//     u32 ingredient
//     u32 growTime
//     ... three trailing strings ...
//     80 reserved bytes
//     ... version gated tail ...
//
// Fallback source: a plain text catalogue with `id|name|category` lines, which
// keeps the database usable when no items.dat is available.

#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "Core/Error.hpp"
#include "Game/Items/ClothingSlot.hpp"
#include "Protocol/Serialization.hpp"

namespace zephyr::game {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

using protocol::ByteReader;
using protocol::ByteWriter;

enum class ItemCategory : uint16_t {
    Unknown = 0,
    Block = 1,
    Tree = 2,
    Furniture = 3,
    Seed = 4,
    Clothing = 5,
    Tool = 6,
    Trophy = 7,
    Consumable = 8,
    Sign = 9,
    Door = 10,
    Ladder = 11,
    Platform = 12,
    Chest = 13,
    Geo = 14,
    Favourite = 15,
    Lock = 16,
};

const char* toString(ItemCategory category) noexcept;

/// `actionType` values, which is what the game itself groups items by.
namespace itemType {
inline constexpr uint8_t kFist = 0x00;
inline constexpr uint8_t kWrench = 0x01;
inline constexpr uint8_t kDoor = 0x02;
inline constexpr uint8_t kLock = 0x03;
inline constexpr uint8_t kConsumable = 0x08;
/// The unbreakable blocks. Verified against the real v27 items.dat: all 133
/// items with this action type are the bedrock family (Bedrock 8, Data Bedrock
/// 3760, Starship Hull 6546+, the seasonal Bedrock Candy/Melon and their data
/// twins), and no other item in the catalogue carries it. `blockHealth` cannot
/// answer this -- Bedrock's is 24, Dirt's is 18 and Rock's is 60.
inline constexpr uint8_t kBedrock = 0x0F;
inline constexpr uint8_t kForegroundBlock = 0x11;
inline constexpr uint8_t kBackgroundBlock = 0x12;
inline constexpr uint8_t kSeed = 0x13;
inline constexpr uint8_t kClothing = 0x14;
inline constexpr uint8_t kPortal = 0x1A;
inline constexpr uint8_t kAura = 0x6B;

[[nodiscard]] const char* name(uint8_t actionType) noexcept;
/// Maps an action type onto the coarse category the UI filters by.
[[nodiscard]] ItemCategory categoryOf(uint8_t actionType) noexcept;
} // namespace itemType

/// `renderType` values, which is how terrain decides which neighbour variant
/// of its sprite to draw.
namespace renderType {
inline constexpr uint8_t kFiller = 0;
inline constexpr uint8_t kSingle = 1;
inline constexpr uint8_t kDirect8 = 2;
inline constexpr uint8_t kHorizontal = 3;
inline constexpr uint8_t kAttachToWall5 = 4;
inline constexpr uint8_t kDirect4 = 5;
inline constexpr uint8_t kRandom = 6;
inline constexpr uint8_t kVertical = 7;
inline constexpr uint8_t kCavePlatform = 8;
inline constexpr uint8_t kAttachToWall4 = 9;
inline constexpr uint8_t kDiagonal = 10;

[[nodiscard]] const char* name(uint8_t value) noexcept;
} // namespace renderType

/// `renderType` values, which is how terrain decides which neighbour variant
/// of its sprite to draw.

/// Bits of the 16 bit per item `flags` word.
namespace itemFlags {
inline constexpr uint16_t kNone = 0x0000;
inline constexpr uint16_t kWrenchable = 0x0002;
inline constexpr uint16_t kReturnable = 0x0200;
inline constexpr uint16_t kPublic = 0x1000;
inline constexpr uint16_t kHoliday = 0x4000;
inline constexpr uint16_t kUntradeable = 0x8000;
} // namespace itemFlags

/// Colour fields are packed with blue in the most significant byte and alpha
/// in the least, i.e. the u32 reads 0xBBGGRRAA. Confirmed against a real
/// items.dat: item 3 (Dirt Seed) stores 0x13345677, which unpacks to the
/// brown r=0x56, g=0x34, b=0x13.
struct BgraColor {
    uint8_t b = 0;
    uint8_t g = 0;
    uint8_t r = 0;
    uint8_t a = 255;

    [[nodiscard]] static BgraColor fromPacked(uint32_t packed) noexcept {
        return BgraColor{static_cast<uint8_t>((packed >> 24) & 0xFF),
                         static_cast<uint8_t>((packed >> 16) & 0xFF),
                         static_cast<uint8_t>((packed >> 8) & 0xFF),
                         static_cast<uint8_t>(packed & 0xFF)};
    }
    /// 0xRRGGBB, the packing the other implementations use for display.
    [[nodiscard]] uint32_t toRgb() const noexcept {
        return (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | b;
    }
    [[nodiscard]] bool isWhite() const noexcept {
        return r == 255 && g == 255 && b == 255;
    }
};

struct ItemDefinition {
    uint32_t id = 0;
    std::string name;
    uint16_t flags = itemFlags::kNone;
    uint8_t actionType = itemType::kFist;
    uint8_t material = 0;
    std::string textureFile;
    uint8_t textureX = 0;
    uint8_t textureY = 0;
    uint8_t renderTypeValue = renderType::kSingle;
    uint8_t collisionType = 0;
    uint8_t blockHealth = 0;
    uint32_t dropChanceOrHitReset = 0;
    uint8_t clothingType = clothingSlot::kNone;
    uint16_t rarity = 0;
    uint32_t growTime = 0;
    uint8_t seedBaseSprite = 0;
    uint8_t seedOverlaySprite = 0;
    uint8_t treeBaseSprite = 0;
    uint8_t treeOverlaySprite = 0;
    BgraColor baseColor;
    BgraColor overlayColor;
    std::string description;

    /// Coarse category used by the UI filter; derived from actionType for a
    /// real items.dat, or set directly by the text catalogue.
    ItemCategory category = ItemCategory::Unknown;

    /// Version the record was read from, so a v11 file is never mistaken for a
    /// v26 one.
    uint16_t sourceVersion = 0;

    [[nodiscard]] bool valid() const noexcept { return id != 0 || !name.empty(); }
    [[nodiscard]] bool hasFlag(uint16_t flag) const noexcept { return (flags & flag) != 0; }
    [[nodiscard]] const char* typeName() const noexcept { return itemType::name(actionType); }
    [[nodiscard]] const char* renderName() const noexcept {
        return renderType::name(renderTypeValue);
    }
    /// Odd ids are the seed half of a seed/tree pair; the tree is id - 1.
    [[nodiscard]] bool isSeedItem() const noexcept {
        return (id % 2) == 1 && actionType == itemType::kSeed;
    }
    /// Seed items carry the trunk and leaf sprites of their tree.
    [[nodiscard]] bool hasTreeSprites() const noexcept {
        return treeBaseSprite != 0 || treeOverlaySprite != 0;
    }
    [[nodiscard]] std::string describe() const;
};

class ItemDatabase {
public:
    ItemDatabase() = default;

    /// Parses items.dat content.
    Status loadFromBuffer(std::span<const uint8_t> data);

    /// Loads from a file; falls back to the text catalogue format.
    Status loadFromFile(const std::string& path);

    /// Builds a small built in catalogue so the UI and pathfinding work even
    /// when the user has not provided items.dat yet.
    void loadBuiltIn();

    void clear();
    [[nodiscard]] size_t size() const;
    [[nodiscard]] bool loaded() const;
    /// Version of the items.dat that was loaded, or 0 for the fallbacks.
    [[nodiscard]] uint16_t version() const;

    [[nodiscard]] const ItemDefinition* find(uint32_t id) const;
    [[nodiscard]] const ItemDefinition* find(std::string_view name) const;
    [[nodiscard]] std::string nameOf(uint32_t id) const;
    [[nodiscard]] std::vector<uint32_t> ids() const;
    [[nodiscard]] std::vector<ItemDefinition> all() const;

    /// Substring search over names, optionally restricted to a category.
    [[nodiscard]] std::vector<uint32_t> search(std::string_view query, ItemCategory category,
                                               size_t limit = 200) const;
    [[nodiscard]] std::vector<ItemCategory> categories() const;
    [[nodiscard]] size_t countInCategory(ItemCategory category) const;

    /// Flag filter, e.g. itemFlags::kUntradeable.
    [[nodiscard]] std::vector<uint32_t> filterByFlag(uint16_t flag, size_t limit = 200) const;

    [[nodiscard]] std::string source() const;

private:
    Status parseText(std::string_view text);

    std::unordered_map<uint32_t, ItemDefinition> byId_;
    std::unordered_map<std::string, uint32_t> byName_;
    std::vector<ItemDefinition> ordered_;
    mutable std::mutex mutex_;
    std::string source_ = "built-in";
    uint16_t version_ = 0;
};

} // namespace zephyr::game
