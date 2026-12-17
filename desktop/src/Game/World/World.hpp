#pragma once

// The world: a dense grid of tiles plus the entities that float above it.
//
// Wire layout of the blob a SendMapData packet carries (little endian):
//
//   u16 version
//   u32 flags
//   // tile map
//   u16 nameLength, name bytes
//   u32 width
//   u32 height
//   u32 tileCount
//   5 bytes reserved
//   tileCount * Tile
//   12 bytes reserved
//   // world objects (dropped items)
//   u32 count
//   u32 lastDroppedUid
//   count * DroppedItem          (16 bytes each)
//   // trailer
//   u16 baseWeather, 2 bytes reserved, u16 currentWeather
//
// and each Tile is:
//
//   u16 foreground
//   u16 background
//   u16 parent                   index of the owning lock, not an item id
//   u16 flags
//   u16 parentId                 only when flags & kHasParent   (duplicate of parent)
//   u8  extraKind                only when flags & kHasExtraData
//   ..  extra payload            layout depends on extraKind
//   u32 cborSize, bytes          only for the item ids in cborTileIds
//
// The layout was cross checked against two independent implementations
// (arvcx/GTBot-JS, the GrowNest Rust engine) and against a real items.dat and
// a real .rttex atlas captured from the game client.

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <utility>

#include "Core/Error.hpp"
#include "Core/Json.hpp"
#include "Game/Items/ItemDatabase.hpp"

namespace zephyr::game {

/// Per tile bit flags, as sent in the tile header.
namespace tileFlags {
inline constexpr uint16_t kHasExtraData = 0x0001;
inline constexpr uint16_t kHasParent = 0x0002;
inline constexpr uint16_t kWasSpliced = 0x0004;
inline constexpr uint16_t kWillSpawnSeedsToo = 0x0008;
inline constexpr uint16_t kIsSeedling = 0x0010;
inline constexpr uint16_t kFlippedX = 0x0020;
inline constexpr uint16_t kIsOn = 0x0040;
inline constexpr uint16_t kIsOpenToPublic = 0x0080;
inline constexpr uint16_t kBgIsOn = 0x0100;
inline constexpr uint16_t kFgAltMode = 0x0200;
inline constexpr uint16_t kIsWet = 0x0400;
inline constexpr uint16_t kGlued = 0x0800;
inline constexpr uint16_t kOnFire = 0x1000;
inline constexpr uint16_t kPaintedRed = 0x2000;
inline constexpr uint16_t kPaintedGreen = 0x4000;
inline constexpr uint16_t kPaintedBlue = 0x8000;
} // namespace tileFlags

/// `extraKind` values. Only the kinds this engine can decode are listed; the
/// rest arrive as kUnknown and abort the parse rather than desynchronise it.
namespace tileExtra {
inline constexpr uint8_t kNone = 0;
inline constexpr uint8_t kDoor = 1;
inline constexpr uint8_t kSign = 2;
inline constexpr uint8_t kLock = 3;
inline constexpr uint8_t kSeed = 4;
inline constexpr uint8_t kDice = 8;
inline constexpr uint8_t kProvider = 9;
inline constexpr uint8_t kAchievementBlock = 10;
inline constexpr uint8_t kHeartMonitor = 11;
inline constexpr uint8_t kMannequin = 14;
inline constexpr uint8_t kBunnyEgg = 15;
inline constexpr uint8_t kGameGrave = 16;
inline constexpr uint8_t kGameGenerator = 17;
inline constexpr uint8_t kXenoniteCrystal = 18;
inline constexpr uint8_t kPhoneBooth = 19;
inline constexpr uint8_t kCrystal = 20;
inline constexpr uint8_t kCrimeInProgress = 21;
inline constexpr uint8_t kSpotlight = 22;
inline constexpr uint8_t kDisplayBlock = 23;
inline constexpr uint8_t kVendingMachine = 24;
inline constexpr uint8_t kFishTankPort = 25;
inline constexpr uint8_t kSolarCollector = 26;
inline constexpr uint8_t kForge = 27;
inline constexpr uint8_t kGivingTree = 28;
inline constexpr uint8_t kSteamOrgan = 30;
inline constexpr uint8_t kSilkWorm = 31;
inline constexpr uint8_t kSewingMachine = 32;
inline constexpr uint8_t kCountryFlag = 33;
inline constexpr uint8_t kLobsterTrap = 34;
inline constexpr uint8_t kPaintingEasel = 35;
inline constexpr uint8_t kPetBattleCage = 36;
inline constexpr uint8_t kPetTrainer = 37;
inline constexpr uint8_t kSteamEngine = 38;
inline constexpr uint8_t kLockBot = 39;
inline constexpr uint8_t kWeatherMachine = 40;
inline constexpr uint8_t kSpiritStorageUnit = 41;
inline constexpr uint8_t kDataBedrock = 42;
inline constexpr uint8_t kShelf = 43;
inline constexpr uint8_t kVipEntrance = 44;
inline constexpr uint8_t kChallengeTimer = 45;
inline constexpr uint8_t kFishWallMount = 47;
inline constexpr uint8_t kPortrait = 48;
inline constexpr uint8_t kWeatherMachine2 = 49;
inline constexpr uint8_t kFossilPrepStation = 50;
inline constexpr uint8_t kDnaExtractor = 51;
inline constexpr uint8_t kHowler = 52;
inline constexpr uint8_t kChemsynthTank = 53;
inline constexpr uint8_t kStorageBlock = 54;
inline constexpr uint8_t kCookingOven = 55;
inline constexpr uint8_t kAudioRack = 56;
inline constexpr uint8_t kGeigerCharger = 57;
inline constexpr uint8_t kAdventureBegins = 58;
inline constexpr uint8_t kTombRobber = 59;
inline constexpr uint8_t kBalloonOmatic = 60;
inline constexpr uint8_t kTrainingPort = 61;
inline constexpr uint8_t kItemSucker = 62;
inline constexpr uint8_t kCyBot = 63;
inline constexpr uint8_t kGuildItem = 65;
inline constexpr uint8_t kGrowscan = 66;
inline constexpr uint8_t kContainmentFieldPowerNode = 67;
inline constexpr uint8_t kSpiritBoard = 68;
inline constexpr uint8_t kTesseractManipulator = 69;
inline constexpr uint8_t kStormyCloud = 72;
inline constexpr uint8_t kTemporaryPlatform = 73;
inline constexpr uint8_t kSafeVault = 74;
inline constexpr uint8_t kAngelicCountingCloud = 75;
inline constexpr uint8_t kInfinityWeatherMachine = 77;
inline constexpr uint8_t kPineappleGuzzler = 79;
inline constexpr uint8_t kKrakenGalaticBlock = 80;
inline constexpr uint8_t kFriendsEntrance = 81;
inline constexpr uint8_t kUnknown = 0xFF;

/// Short label for an `extraKind`, for the UI and the logs.
const char* extraName(uint8_t kind) noexcept;

/// Item ids whose tile record is followed by a length prefixed CBOR blob.
bool isCborTile(uint16_t itemId) noexcept;
} // namespace tileExtra

/// Lowest map version this parser accepts.
inline constexpr uint16_t kMinMapVersion = 0x19;
/// Upper bounds, so a corrupt header cannot make the parser allocate wildly.
inline constexpr uint32_t kMaxTileCount = 65026;
inline constexpr uint32_t kMaxWorldObjects = 0x493E1;
inline constexpr int32_t kMaxDimension = 4096;

struct Tile {
    uint16_t foreground = 0;
    uint16_t background = 0;
    /// Tile index of the lock that owns this tile, valid with kHasParent.
    uint16_t parent = 0;
    uint16_t flags = 0;
    /// `extraKind`; kNone when the tile carries no object payload.
    uint8_t extraKind = tileExtra::kNone;
    /// First 32 bit word of the extra payload (lock owner uid, door target...).
    uint32_t objectData = 0;
    /// Sign text, for kSign tiles.
    std::string signText;
    /// Growth age, for kSeed tiles.
    uint32_t seedAge = 0;
    /// The user ids a lock grants access to (kLock only). A negative entry on
    /// the wire is a music tempo on the lock's BPM channel, not a user id, so
    /// only non-negative entries are kept.
    std::vector<int32_t> accessUids;
    uint32_t ovenIngredientCount = 0;

    [[nodiscard]] bool has(uint16_t flag) const noexcept { return (flags & flag) != 0; }
    [[nodiscard]] bool hasExtraData() const noexcept { return has(tileFlags::kHasExtraData); }
    [[nodiscard]] bool hasParent() const noexcept { return has(tileFlags::kHasParent); }
    [[nodiscard]] bool isFlippedX() const noexcept { return has(tileFlags::kFlippedX); }
    [[nodiscard]] bool isOn() const noexcept { return has(tileFlags::kIsOn); }
    [[nodiscard]] bool isOpenToPublic() const noexcept { return has(tileFlags::kIsOpenToPublic); }
    [[nodiscard]] bool hasExtra() const noexcept { return extraKind != tileExtra::kNone; }
    [[nodiscard]] bool isSign() const noexcept { return extraKind == tileExtra::kSign; }
    [[nodiscard]] bool isWrenchable(const ItemDatabase* items) const;
    [[nodiscard]] bool isLock() const noexcept { return extraKind == tileExtra::kLock; }
    [[nodiscard]] bool isDoor() const noexcept {
        return extraKind == tileExtra::kDoor || extraKind == tileExtra::kVipEntrance ||
               extraKind == tileExtra::kFriendsEntrance;
    }
    [[nodiscard]] bool isSeed() const noexcept { return extraKind == tileExtra::kSeed; }
    /// The game's own "this crop is still growing" flag.
    [[nodiscard]] bool isSeedling() const noexcept { return has(tileFlags::kIsSeedling); }
    [[nodiscard]] const char* extraName() const noexcept { return tileExtra::extraName(extraKind); }
};

/// A dropped item lying in the world.
struct DroppedItem {
    uint32_t uid = 0;
    uint16_t itemId = 0;
    uint8_t count = 1;
    uint8_t flags = 0;
    /// World pixel position, as sent (divide by 32 for tile coordinates).
    float x = 0.0f;
    float y = 0.0f;

    [[nodiscard]] int32_t tileX() const noexcept { return static_cast<int32_t>(x / 32.0f); }
    [[nodiscard]] int32_t tileY() const noexcept { return static_cast<int32_t>(y / 32.0f); }
};

/// A non player character.
// Matching mappings in local Mori WorldNpc and Growtopia-Multibot WorldNPC.
namespace npcType {
inline constexpr uint8_t kGhost = 1;
inline constexpr uint8_t kGhostJar = 2;
}
struct Npc {
    uint8_t type = 0;
    uint8_t id = 0;
    float x = 0.0f;
    float y = 0.0f;
    float destX = 0.0f;
    float destY = 0.0f;
    int32_t unk1 = 0;
    int32_t unk2 = 0;
    float variant = 0.0f; // NPC param3: movement speed in pixels/second.
    uint64_t observedAtMs = 0; // Local monotonic movement anchor, never a wire field.
    [[nodiscard]] std::optional<std::pair<float, float>> positionAt(uint64_t now) const noexcept;
};

class World {
public:
    World() = default;

    /// Parses a SendMapData payload. On failure the world stays empty and the
    /// error names the byte offset and tile that failed.
    Status parse(std::span<const uint8_t> data);

    /// Serialises back to the on-disk layout.
    [[nodiscard]] std::vector<uint8_t> serialize() const;

    /// Holds the local bot's own user id, so a permission tile it owns or is
    /// listed on opens for it. Set from the local `OnSpawn` and again after a
    /// world load.
    void setAccessUid(uint32_t uid) noexcept { accessUid_ = uid; }
    [[nodiscard]] uint32_t accessUid() const noexcept { return accessUid_; }

    /// True when the permission tile at (x, y) opens for `uid`: the tile's
    /// owning lock is owned by it, or lists it. Resolves the tile's `parent`
    /// tile index to the lock, which is the only thing `hasParent()` reports
    /// the existence of.
    [[nodiscard]] bool hasLockAccess(int32_t x, int32_t y, uint32_t uid) const;

    /// JSON export with tile data, used by the world viewer and by tooling.
    [[nodiscard]] core::JsonValue toJson(bool includeTiles = true) const;
    Status fromJson(const core::JsonValue& value);

    void clear();

    /// Item database consulted for collision types while walking. Optional:
    /// without it every non air foreground tile blocks movement.
    void setItems(const ItemDatabase* items) noexcept { items_ = items; }
    [[nodiscard]] const ItemDatabase* items() const noexcept { return items_; }

    // The scalars below are fixed for the lifetime of a loaded world, so they
    // are read without taking the world lock.
    [[nodiscard]] bool loaded() const noexcept { return width_ > 0 && height_ > 0; }
    /// Bumped on every mutation (parse, tile change, damage, drop, npc). A reader
    /// that aggregates the whole world (GrowScan) uses it to tell "nothing
    /// changed" from "rescan": a full pass costs milliseconds on a large world
    /// and must not run every frame or every second for no reason.
    [[nodiscard]] uint64_t revision() const noexcept {
        return revision_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] const std::string& name() const noexcept { return name_; }
    void setName(std::string value) { name_ = std::move(value); }
    [[nodiscard]] int32_t width() const noexcept { return width_; }
    [[nodiscard]] int32_t height() const noexcept { return height_; }
    [[nodiscard]] size_t tileCount() const noexcept { return tiles_.size(); }
    [[nodiscard]] uint16_t version() const noexcept { return version_; }
    [[nodiscard]] uint32_t worldFlags() const noexcept { return worldFlags_; }
    [[nodiscard]] uint16_t baseWeather() const noexcept { return baseWeather_; }
    [[nodiscard]] uint16_t currentWeather() const noexcept { return currentWeather_; }
    /// Index of the world lock tile, or -1.
    [[nodiscard]] int32_t worldLockIndex() const noexcept { return worldLockIndex_; }

    /// Clears the current world without replacing the World object. Keeping
    /// the object identity stable prevents readers from retaining a dangling
    /// reference while a bot changes worlds.
    void reset(std::string name = {});

    [[nodiscard]] bool inBounds(int32_t x, int32_t y) const noexcept {
        return x >= 0 && y >= 0 && x < width_ && y < height_;
    }

    [[nodiscard]] int32_t index(int32_t x, int32_t y) const noexcept { return y * width_ + x; }
    [[nodiscard]] bool fromIndex(int32_t tileIndex, int32_t& x, int32_t& y) const noexcept;

    /// Shared lock for bulk tile access (the render loop, the pathfinder).
    /// Callers that touch tile() directly must hold one.
    [[nodiscard]] std::shared_lock<std::shared_mutex> readGuard() const {
        return std::shared_lock<std::shared_mutex>(mutex_);
    }
    [[nodiscard]] std::unique_lock<std::shared_mutex> writeGuard() {
        return std::unique_lock<std::shared_mutex>(mutex_);
    }

    [[nodiscard]] const Tile* tile(int32_t x, int32_t y) const;
    [[nodiscard]] Tile* tile(int32_t x, int32_t y);
    [[nodiscard]] const Tile& tileAt(int32_t x, int32_t y) const;

    [[nodiscard]] std::vector<DroppedItem> droppedItems() const;
    [[nodiscard]] std::vector<Npc> npcs() const;
    [[nodiscard]] size_t droppedItemCount() const;

    /// Walkability, using the real collision type of the foreground item.
    /// Cheap enough to call per node, so it does not lock: a caller that walks
    /// a region should hold a readGuard() once instead.
    [[nodiscard]] bool isWalkable(int32_t x, int32_t y) const;
    /// Walks over one tile step, honouring one way platforms and ladders.
    [[nodiscard]] bool canTraverse(int32_t fromX, int32_t fromY, int32_t toX, int32_t toY) const;
    /// True for the blocks the fist can never clear: the bedrock family, which
    /// the item catalogue marks with `itemType::kBedrock`. A tile with no
    /// database behind it is not called bedrock, because nothing measured says
    /// it is.
    [[nodiscard]] bool isBedrock(int32_t x, int32_t y) const;
    /// True for a tile that blocks a walk and that a fist punch can clear out of
    /// the way. False for an unbreakable block, for anything that is already
    /// walkable, for a lock or a piece of a multi tile object (breaking those is
    /// a decision the server refuses or the user should make), and for a world
    /// with no item database, where dirt cannot be told from bedrock.
    [[nodiscard]] bool isDiggable(int32_t x, int32_t y) const;

    /// Applies a tile update in place.
    void applyTileUpdate(int32_t x, int32_t y, const Tile& value);

    /// A hit landed on a tile. The wire carries the damage dealt
    /// (`kTileApplyDamage`'s `value`) and never the tile's health, so the
    /// remaining health is tracked here against the item's own `blockHealth` --
    /// the client's rule: damage accumulates until the item is spent and the
    /// tile clears. Returns true when this hit cleared the tile.
    bool applyTileDamage(int32_t x, int32_t y, int32_t damage, bool clearOnDepletion = true);

    /// Applies a confirmed server break, removing the foreground first.
    [[nodiscard]] bool applyTileBreak(int32_t x, int32_t y, bool treeOnly = false);

    /// Remaining health of whatever stands on the tile: from the damage seen so
    /// far, or the item's `blockHealth`. 0 when that is unknown (no item
    /// database, no block on the tile).
    [[nodiscard]] int32_t tileHealth(int32_t x, int32_t y) const;

    /// Decodes a single tile record, as sent by a SendTileUpdateData payload.
    /// `reader` is positioned at the start of the record and is advanced past
    /// it. Shared with the world parser so both stay in step.
    static core::Error readTile(protocol::ByteReader& reader, int32_t x, int32_t y,
                                uint16_t mapVersion, Tile& out);

    /// Items present in the world, mapped by item id to the tiles holding it.
    [[nodiscard]] std::vector<int32_t> findItemPositions(uint16_t itemId) const;

    /// Nearest walkable tile to (x, y), used when a bot re-enters a world.
    [[nodiscard]] bool nearestWalkable(int32_t x, int32_t y, int32_t& outX, int32_t& outY) const;

    /// Finds a tile that holds `itemId` and is not a lock or a door.
    [[nodiscard]] bool findHarvestable(uint16_t itemId, int32_t fromX, int32_t fromY, int32_t& outX,
                                       int32_t& outY) const;

    // -- Entity mutation, all network thread only -----------------------------
    uint32_t addDroppedItem(DroppedItem item);
    [[nodiscard]] std::optional<DroppedItem> droppedItem(uint32_t uid) const;
    void removeDroppedItem(uint32_t uid);
    void setDroppedItemCount(uint32_t uid, uint8_t count);
    void setNpc(Npc npc);
    void moveNpc(uint8_t id, float destX, float destY, int32_t param1, int32_t param2, float speed, uint64_t now);
    void removeNpc(uint8_t id);
    void setNextDroppedUid(uint32_t uid) { nextDroppedUid_ = uid; }
    [[nodiscard]] uint32_t nextDroppedUid() const { return nextDroppedUid_; }

    /// Lock-free access resolution against an already-held read guard. Split out
    /// because isWalkable may run under one, and a shared_mutex is not recursive.
    [[nodiscard]] bool hasLockAccessLocked(const Tile& tile, uint32_t accessUid) const;

    static core::Error readExtra(protocol::ByteReader& reader, uint8_t kind, uint16_t foreground,
                                 Tile& out);

    mutable std::shared_mutex mutex_;
    std::atomic<uint64_t> revision_{0};
    /// The local bot's own user id, for `hasLockAccess`. Zero means "not known
    /// yet", which never matches a lock's owner or access list.
    uint32_t accessUid_ = 0;
    const ItemDatabase* items_ = nullptr;
    std::string name_;
    int32_t width_ = 0;
    int32_t height_ = 0;
    uint16_t version_ = 0;
    uint32_t worldFlags_ = 0;
    int32_t worldLockIndex_ = -1;
    uint16_t baseWeather_ = 0;
    uint16_t currentWeather_ = 0;
    uint32_t nextDroppedUid_ = 0;
    std::vector<Tile> tiles_;
    /// Tile index -> remaining hit points, for tiles that have been hit. Only
    /// populated while a block is being broken: a tile clears and the entry
    /// goes with it.
    std::unordered_map<int32_t, int32_t> damage_;
    std::vector<DroppedItem> dropped_;
    std::vector<Npc> npcs_;
};

using WorldPtr = std::shared_ptr<World>;

} // namespace zephyr::game
