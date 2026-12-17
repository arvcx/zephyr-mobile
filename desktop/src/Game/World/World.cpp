#include "Game/World/World.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

#include "Protocol/Serialization.hpp"

namespace zephyr::game {

using protocol::ByteReader;

namespace {

/// Item ids whose tile record is followed by a length prefixed CBOR blob.
constexpr uint16_t kCborTileIds[] = {
    15376, 15546, 3548, 14662, 14666, 8624, 8630, 8636, 8642, 8648,  8654,
    8660,  8666,  8672, 8678, 8684, 8690, 8696, 8702, 8708, 8714,
};

/// Guild lock carries sixteen extra bytes after the common lock payload.
constexpr uint16_t kGuildLockItemId = 5814;
/// Chemical source variant that carries four extra bytes.
constexpr uint16_t kProviderExtraItemId = 10656;
/// Country flag tile that carries a label.
constexpr uint16_t kCountryFlagItemId = 3394;
/// Portrait head item that carries a label.
constexpr uint16_t kInfinityCrownItemId = 12958;

/// Growtopia strings are u16 length prefixed, never NUL terminated.
std::string readGameString(ByteReader& reader) {
    const uint16_t length = reader.readU16();
    if (reader.overflowed()) {
        return {};
    }
    const auto bytes = reader.readBytes(length);
    if (reader.overflowed()) {
        return {};
    }
    return std::string(bytes.begin(), bytes.end());
}

} // namespace

bool Tile::isWrenchable(const ItemDatabase* items) const {
    const uint16_t id = foreground != 0 ? foreground : background;
    if (id == 0) return false;
    const auto* item = items != nullptr ? items->find(id) : nullptr;
    if (item != nullptr && item->sourceVersion != 0) {
        return item->hasFlag(itemFlags::kWrenchable);
    }
    // Built-in item definitions have no flags, so use known tile extras.
    return id != 6 && (isDoor() || isSign() || isLock() ||
                       extraKind == tileExtra::kDisplayBlock || extraKind == tileExtra::kVendingMachine);
}

const char* tileExtra::extraName(uint8_t kind) noexcept {
    switch (kind) {
    case kDoor: return "Door";
    case kSign: return "Sign";
    case kLock: return "Lock";
    case kSeed: return "Seed";
    case kDice: return "Dice";
    case kProvider: return "Provider";
    case kAchievementBlock: return "AchievementBlock";
    case kHeartMonitor: return "HeartMonitor";
    case kMannequin: return "Mannequin";
    case kBunnyEgg: return "BunnyEgg";
    case kGameGrave: return "GameGrave";
    case kGameGenerator: return "GameGenerator";
    case kXenoniteCrystal: return "XenoniteCrystal";
    case kPhoneBooth: return "PhoneBooth";
    case kCrystal: return "Crystal";
    case kCrimeInProgress: return "CrimeInProgress";
    case kSpotlight: return "Spotlight";
    case kDisplayBlock: return "DisplayBlock";
    case kVendingMachine: return "VendingMachine";
    case kFishTankPort: return "FishTankPort";
    case kSolarCollector: return "SolarCollector";
    case kForge: return "Forge";
    case kGivingTree: return "GivingTree";
    case kSteamOrgan: return "SteamOrgan";
    case kSilkWorm: return "SilkWorm";
    case kSewingMachine: return "SewingMachine";
    case kCountryFlag: return "CountryFlag";
    case kLobsterTrap: return "LobsterTrap";
    case kPaintingEasel: return "PaintingEasel";
    case kPetBattleCage: return "PetBattleCage";
    case kPetTrainer: return "PetTrainer";
    case kSteamEngine: return "SteamEngine";
    case kLockBot: return "LockBot";
    case kWeatherMachine: return "WeatherMachine";
    case kSpiritStorageUnit: return "SpiritStorageUnit";
    case kDataBedrock: return "DataBedrock";
    case kShelf: return "Shelf";
    case kVipEntrance: return "VipEntrance";
    case kChallengeTimer: return "ChallengeTimer";
    case kFishWallMount: return "FishWallMount";
    case kPortrait: return "Portrait";
    case kWeatherMachine2: return "WeatherMachine2";
    case kFossilPrepStation: return "FossilPrepStation";
    case kDnaExtractor: return "DnaExtractor";
    case kHowler: return "Howler";
    case kChemsynthTank: return "ChemsynthTank";
    case kStorageBlock: return "StorageBlock";
    case kCookingOven: return "CookingOven";
    case kAudioRack: return "AudioRack";
    case kGeigerCharger: return "GeigerCharger";
    case kAdventureBegins: return "AdventureBegins";
    case kTombRobber: return "TombRobber";
    case kBalloonOmatic: return "BalloonOmatic";
    case kTrainingPort: return "TrainingPort";
    case kItemSucker: return "ItemSucker";
    case kCyBot: return "CyBot";
    case kGuildItem: return "GuildItem";
    case kGrowscan: return "Growscan";
    case kContainmentFieldPowerNode: return "ContainmentFieldPowerNode";
    case kSpiritBoard: return "SpiritBoard";
    case kTesseractManipulator: return "TesseractManipulator";
    case kStormyCloud: return "StormyCloud";
    case kTemporaryPlatform: return "TemporaryPlatform";
    case kSafeVault: return "SafeVault";
    case kAngelicCountingCloud: return "AngelicCountingCloud";
    case kInfinityWeatherMachine: return "InfinityWeatherMachine";
    case kPineappleGuzzler: return "PineappleGuzzler";
    case kKrakenGalaticBlock: return "KrakenGalaticBlock";
    case kFriendsEntrance: return "FriendsEntrance";
    case kUnknown: return "Unknown";
    default: break;
    }
    return "Unrecognised";
}

bool tileExtra::isCborTile(uint16_t itemId) noexcept {
    return std::find(std::begin(kCborTileIds), std::end(kCborTileIds), itemId) !=
           std::end(kCborTileIds);
}

// ---------------------------------------------------------------------------
// Tile decoding
// ---------------------------------------------------------------------------

core::Error World::readExtra(ByteReader& reader, uint8_t kind, uint16_t foreground, Tile& out) {
    out.extraKind = kind;
    switch (kind) {
    case tileExtra::kDoor: {
        out.objectData = 0;
        (void)readGameString(reader);
        (void)reader.readU8();
        break;
    }
    case tileExtra::kSign: {
        out.signText = readGameString(reader);
        out.objectData = reader.readU32();
        break;
    }
    case tileExtra::kLock: {
        (void)reader.readU8(); // settings bitfield
        out.objectData = reader.readU32(); // owner uid
        const uint32_t accessCount = reader.readU32();
        // The access list doubles as a beats per minute channel: a negative
        // entry is a tempo, not a user id, so it never matches an access check
        // and is not kept.
        out.accessUids.clear();
        for (uint32_t i = 0; i < accessCount && !reader.overflowed(); ++i) {
            const int32_t entry = reader.readI32();
            if (entry >= 0) {
                out.accessUids.push_back(entry);
            }
        }
        (void)reader.readU32(); // minimum level
        (void)reader.readU32(); // world timer
        if (foreground == kGuildLockItemId) {
            reader.skip(16);
        }
        break;
    }
    case tileExtra::kSeed: {
        out.seedAge = reader.readU32();
        (void)reader.readU8(); // item id sitting on the tree
        break;
    }
    case tileExtra::kDice: (void)reader.readU8(); break;
    case tileExtra::kProvider: {
        (void)reader.readU32();
        if (foreground == kProviderExtraItemId) {
            reader.skip(4);
        }
        break;
    }
    case tileExtra::kAchievementBlock:
        out.objectData = reader.readU32();
        (void)reader.readU8();
        break;
    case tileExtra::kHeartMonitor:
        out.objectData = reader.readU32();
        (void)readGameString(reader);
        break;
    case tileExtra::kMannequin: {
        (void)readGameString(reader);
        (void)reader.readU8();
        (void)reader.readU16();
        (void)reader.readU16();
        // hat, shirt, pants, boots, face, hand, back, hair, neck
        for (int i = 0; i < 9; ++i) {
            (void)reader.readU16();
        }
        break;
    }
    case tileExtra::kBunnyEgg: out.objectData = reader.readU32(); break;
    case tileExtra::kGameGrave: (void)reader.readU8(); break;
    case tileExtra::kGameGenerator: break; // no payload
    case tileExtra::kXenoniteCrystal:
        (void)reader.readU8();
        (void)reader.readU32();
        break;
    case tileExtra::kPhoneBooth:
        // hat, shirt, pants, shoes, face, hand, back, hair, neck
        for (int i = 0; i < 9; ++i) {
            (void)reader.readU16();
        }
        break;
    case tileExtra::kCrystal: {
        const uint16_t count = reader.readU16();
        for (uint16_t i = 0; i < count && !reader.overflowed(); ++i) {
            (void)reader.readU8();
        }
        break;
    }
    case tileExtra::kCrimeInProgress:
        (void)readGameString(reader);
        (void)reader.readU32();
        (void)reader.readU8();
        break;
    case tileExtra::kSpotlight: break; // no payload
    case tileExtra::kDisplayBlock: out.objectData = reader.readU32(); break;
    case tileExtra::kVendingMachine:
        out.objectData = reader.readU32();
        (void)reader.readI32();
        break;
    case tileExtra::kFishTankPort: {
        (void)reader.readU8();
        const uint32_t count = reader.readU32();
        for (uint32_t i = 0; i < count / 2 && !reader.overflowed(); ++i) {
            (void)reader.readU32(); // fish item id
            (void)reader.readU32(); // weight
        }
        break;
    }
    case tileExtra::kSolarCollector:
        for (int i = 0; i < 5; ++i) {
            (void)reader.readU8();
        }
        break;
    case tileExtra::kForge: out.objectData = reader.readU32(); break;
    case tileExtra::kGivingTree:
        (void)reader.readU8();
        (void)reader.readU16();
        (void)reader.readU16();
        (void)reader.readU8();
        break;
    case tileExtra::kSteamOrgan:
        (void)reader.readU8();
        (void)reader.readU32();
        break;
    case tileExtra::kSilkWorm:
        (void)reader.readU8();
        (void)readGameString(reader);
        (void)reader.readU32();
        (void)reader.readU32();
        (void)reader.readU32();
        (void)reader.readU8();
        (void)reader.readU32();
        (void)reader.readU32();
        (void)reader.readU32();
        (void)reader.readU32();
        break;
    case tileExtra::kSewingMachine: {
        const uint32_t bolts = reader.readU32();
        for (uint32_t i = 0; i < bolts && !reader.overflowed(); ++i) {
            (void)reader.readU32();
        }
        break;
    }
    case tileExtra::kCountryFlag:
        if (foreground == kCountryFlagItemId) {
            (void)readGameString(reader);
        }
        break;
    case tileExtra::kLobsterTrap: break; // no payload
    case tileExtra::kPaintingEasel:
        out.objectData = reader.readU32();
        (void)readGameString(reader);
        break;
    case tileExtra::kPetBattleCage:
        (void)readGameString(reader);
        (void)reader.readU32();
        (void)reader.readU32();
        (void)reader.readU32();
        break;
    case tileExtra::kPetTrainer: {
        (void)readGameString(reader);
        const uint32_t count = reader.readU32();
        (void)reader.readU32();
        for (uint32_t i = 0; i < count && !reader.overflowed(); ++i) {
            (void)reader.readU32();
        }
        break;
    }
    case tileExtra::kSteamEngine: out.objectData = reader.readU32(); break;
    case tileExtra::kLockBot: out.objectData = reader.readU32(); break;
    case tileExtra::kWeatherMachine: out.objectData = reader.readU32(); break;
    case tileExtra::kSpiritStorageUnit: out.objectData = reader.readU32(); break;
    case tileExtra::kDataBedrock: reader.skip(21); break;
    case tileExtra::kShelf:
        for (int i = 0; i < 4; ++i) {
            (void)reader.readU32();
        }
        break;
    case tileExtra::kVipEntrance: {
        (void)reader.readU8();
        out.objectData = reader.readU32();
        const uint32_t count = reader.readU32();
        for (uint32_t i = 0; i < count && !reader.overflowed(); ++i) {
            (void)reader.readU32();
        }
        break;
    }
    case tileExtra::kChallengeTimer: break; // no payload
    case tileExtra::kFishWallMount:
        (void)readGameString(reader);
        out.objectData = reader.readU32();
        (void)reader.readU8();
        break;
    case tileExtra::kPortrait: {
        (void)readGameString(reader);
        (void)reader.readU32();
        (void)reader.readU32();
        for (int i = 0; i < 5; ++i) {
            (void)reader.readU8();
        }
        (void)reader.readU8();
        (void)reader.readU16();
        (void)reader.readU16(); // face
        const uint16_t hat = reader.readU16();
        (void)reader.readU16(); // hair
        (void)reader.readU32();
        if (hat == kInfinityCrownItemId) {
            (void)readGameString(reader);
        }
        break;
    }
    case tileExtra::kWeatherMachine2:
        (void)reader.readU32();
        (void)reader.readU32();
        (void)reader.readU8();
        break;
    case tileExtra::kFossilPrepStation: (void)reader.readU32(); break;
    case tileExtra::kDnaExtractor: break; // no payload
    case tileExtra::kHowler: break;        // no payload
    case tileExtra::kChemsynthTank:
        out.objectData = reader.readU32();
        (void)reader.readU32();
        break;
    case tileExtra::kStorageBlock: {
        const uint16_t dataLength = reader.readU16();
        for (uint16_t i = 0; i < dataLength / 13 && !reader.overflowed(); ++i) {
            reader.skip(3);
            (void)reader.readU32();
            reader.skip(2);
            (void)reader.readU32();
        }
        break;
    }
    case tileExtra::kCookingOven: {
        out.objectData = reader.readU32();
        const uint32_t count = reader.readU32();
        out.ovenIngredientCount = count / 2;
        for (uint32_t i = 0; i < count / 2 && !reader.overflowed(); ++i) {
            (void)reader.readU32(); // ingredient item id
            (void)reader.readU32(); // time added
        }
        (void)reader.readU32();
        (void)reader.readU32();
        (void)reader.readU32();
        break;
    }
    case tileExtra::kAudioRack:
        (void)readGameString(reader);
        (void)reader.readU32();
        break;
    case tileExtra::kGeigerCharger: (void)reader.readU32(); break;
    case tileExtra::kAdventureBegins: break; // no payload
    case tileExtra::kTombRobber: break;      // no payload
    case tileExtra::kBalloonOmatic:
        (void)reader.readU32();
        (void)reader.readU8();
        break;
    case tileExtra::kTrainingPort:
        (void)reader.readU32();
        (void)reader.readU16();
        (void)reader.readU32();
        (void)reader.readU32();
        reader.skip(8);
        (void)reader.readU32();
        (void)reader.readU32();
        reader.skip(5);
        break;
    case tileExtra::kItemSucker:
        (void)reader.readU32();
        (void)reader.readU32();
        (void)reader.readU16();
        (void)reader.readU32();
        break;
    case tileExtra::kCyBot: {
        const uint32_t count = reader.readU32();
        for (uint32_t i = 0; i < count && !reader.overflowed(); ++i) {
            (void)reader.readU32();
            (void)reader.readU32();
            reader.skip(7);
        }
        (void)reader.readU32();
        (void)reader.readU32();
        break;
    }
    case tileExtra::kGuildItem: reader.skip(17); break;
    case tileExtra::kGrowscan: (void)reader.readU8(); break;
    case tileExtra::kContainmentFieldPowerNode: {
        (void)reader.readU32();
        const uint32_t count = reader.readU32();
        for (uint32_t i = 0; i < count && !reader.overflowed(); ++i) {
            (void)reader.readU32();
        }
        break;
    }
    case tileExtra::kSpiritBoard: {
        (void)reader.readU32();
        (void)readGameString(reader);
        (void)readGameString(reader);
        const uint32_t count = reader.readU32();
        for (uint32_t i = 0; i < count && !reader.overflowed(); ++i) {
            (void)reader.readU32();
        }
        break;
    }
    case tileExtra::kTesseractManipulator:
        (void)reader.readU32();
        (void)reader.readU32();
        (void)reader.readU32();
        (void)reader.readU32();
        break;
    case tileExtra::kStormyCloud:
        (void)reader.readU32();
        (void)reader.readU32();
        (void)reader.readU32();
        break;
    case tileExtra::kTemporaryPlatform: (void)reader.readU32(); break;
    case tileExtra::kSafeVault: break; // no payload
    case tileExtra::kAngelicCountingCloud: {
        const uint32_t state = reader.readU32();
        (void)reader.readU16();
        if (state == 2) {
            (void)reader.readU8();
        }
        break;
    }
    case tileExtra::kInfinityWeatherMachine: {
        (void)reader.readU32();
        const uint32_t size = reader.readU32();
        for (uint32_t i = 0; i < size && !reader.overflowed(); ++i) {
            (void)reader.readU32();
        }
        break;
    }
    case tileExtra::kPineappleGuzzler: out.objectData = reader.readU32(); break;
    case tileExtra::kKrakenGalaticBlock:
        (void)reader.readU8();
        (void)reader.readU32();
        (void)reader.readU8();
        (void)reader.readU8();
        (void)reader.readU8();
        break;
    case tileExtra::kFriendsEntrance: {
        out.objectData = reader.readU32();
        reader.skip(2);
        const uint16_t count = reader.readU16();
        for (uint16_t i = 0; i < count && !reader.overflowed(); ++i) {
            (void)reader.readU32();
        }
        break;
    }
    default:
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "unrecognised tile object kind")
            .with("kind", std::to_string(static_cast<int>(kind)))
            .with("offset", std::to_string(reader.offset()));
    }

    if (reader.overflowed()) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "tile object payload is truncated")
            .with("kind", std::to_string(static_cast<int>(kind)))
            .with("offset", std::to_string(reader.offset()));
    }
    return core::Error{};
}

core::Error World::readTile(ByteReader& reader, int32_t x, int32_t y, uint16_t mapVersion,
                             Tile& out) {
    out = Tile{};
    out.foreground = reader.readU16();
    out.background = reader.readU16();
    out.parent = reader.readU16();
    out.flags = reader.readU16();
    if (reader.overflowed()) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "tile header is truncated")
            .with("x", std::to_string(x))
            .with("y", std::to_string(y))
            .with("offset", std::to_string(reader.offset()));
    }

    if (out.hasParent()) {
        // The record repeats the parent index; the first copy already holds it.
        (void)reader.readU16();
    }
    if (out.hasExtraData()) {
        const uint8_t kind = reader.readU8();
        const core::Error failure = readExtra(reader, kind, out.foreground, out);
        if (failure.hasError()) {
            return failure.with("x", std::to_string(x)).with("y", std::to_string(y));
        }
    }
    if (tileExtra::isCborTile(out.foreground)) {
        const uint32_t size = reader.readU32();
        reader.skip(size);
    }
    if (reader.overflowed()) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "tile record is truncated")
            .with("x", std::to_string(x))
            .with("y", std::to_string(y))
            .with("offset", std::to_string(reader.offset()));
    }
    (void)mapVersion;
    return core::Error{};
}

// ---------------------------------------------------------------------------
// Parsing
// ---------------------------------------------------------------------------

core::Status World::parse(std::span<const uint8_t> data) {
    if (data.size() < 8) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "world payload is too small to hold a header")
            .with("size", std::to_string(data.size()));
    }
    ByteReader reader(data);
    const uint16_t version = reader.readU16();
    if (version < kMinMapVersion) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "world map version is too old")
            .with("version", std::to_string(version))
            .with("minimum", std::to_string(kMinMapVersion));
    }
    const uint32_t worldFlags = reader.readU32();

    const uint16_t nameLength = reader.readU16();
    const auto nameBytes = reader.readBytes(nameLength);
    if (reader.overflowed()) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "world name is truncated");
    }
    const std::string name(nameBytes.begin(), nameBytes.end());

    const int32_t width = static_cast<int32_t>(reader.readU32());
    const int32_t height = static_cast<int32_t>(reader.readU32());
    const uint32_t tileCount = reader.readU32();
    reader.skip(5);
    if (reader.overflowed()) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "world tile map header is truncated");
    }
    if (width <= 0 || height <= 0 || width > kMaxDimension || height > kMaxDimension) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "world has invalid dimensions")
            .with("width", std::to_string(width))
            .with("height", std::to_string(height));
    }
    if (tileCount >= kMaxTileCount) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "world tile count is out of range")
            .with("tileCount", std::to_string(tileCount));
    }
    // `!=`, not `>`: a count BELOW width*height leaves inBounds() describing
    // tiles that tiles_ does not hold, so tile(1,1) in a 2x2 world with one
    // record indexes past the end of the vector. That is a read out of bounds
    // reachable from a server payload.
    if (tileCount != static_cast<uint32_t>(width) * static_cast<uint32_t>(height)) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "world tile count exceeds its own size")
            .with("tileCount", std::to_string(tileCount))
            .with("width", std::to_string(width))
            .with("height", std::to_string(height));
    }

    std::vector<Tile> tiles(static_cast<size_t>(tileCount));
    int32_t worldLock = -1;
    for (uint32_t i = 0; i < tileCount; ++i) {
        const int32_t x = static_cast<int32_t>(i % static_cast<uint32_t>(width));
        const int32_t y = static_cast<int32_t>(i / static_cast<uint32_t>(width));
        const core::Error failure = readTile(reader, x, y, version, tiles[i]);
        if (failure.hasError()) {
            return failure.with("tileIndex", std::to_string(i)).with("world", name);
        }
        if (tiles[i].isLock()) {
            worldLock = static_cast<int32_t>(i);
        }
    }
    reader.skip(12);

    // Dropped items.
    std::vector<DroppedItem> dropped;
    if (!reader.overflowed() && reader.remaining() >= 8) {
        const uint32_t objectCount = reader.readU32();
        const uint32_t lastUid = reader.readU32();
        if (objectCount < kMaxWorldObjects) {
            dropped.reserve(objectCount);
            for (uint32_t i = 0; i < objectCount && !reader.overflowed(); ++i) {
                DroppedItem item;
                item.itemId = reader.readU16();
                item.x = reader.readF32();
                item.y = reader.readF32();
                item.count = reader.readU8();
                item.flags = reader.readU8();
                item.uid = reader.readU32();
                // Two ids are known to be transient ghosts rather than items.
                if (item.itemId == 5996 || item.itemId == 1626) {
                    item.itemId = 0;
                }
                dropped.push_back(item);
            }
        }
        nextDroppedUid_ = lastUid + 1;
    }
    if (reader.overflowed()) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "world object list is truncated")
            .with("offset", std::to_string(reader.offset()));
    }

    uint16_t baseWeather = 0;
    uint16_t currentWeather = 0;
    if (reader.remaining() >= 6) {
        baseWeather = reader.readU16();
        reader.skip(2);
        currentWeather = reader.readU16();
    }

    std::unique_lock<std::shared_mutex> guard(mutex_);
    name_ = name;
    version_ = version;
    worldFlags_ = worldFlags;
    width_ = width;
    height_ = height;
    worldLockIndex_ = worldLock;
    baseWeather_ = baseWeather;
    currentWeather_ = currentWeather;
    tiles_ = std::move(tiles);
    dropped_ = std::move(dropped);
    npcs_.clear();
    revision_.fetch_add(1, std::memory_order_relaxed);
    return core::Status::ok();
}


bool World::hasLockAccessLocked(const Tile& tile, uint32_t accessUid) const {
    if (accessUid == 0) {
        return false;
    }
    // The lock tile answers for itself; a permission tile resolves through its
    // `parent` index, which points at the lock. One helper for both so the
    // panel's "is this lock mine" and the walker's "may I pass" cannot disagree.
    const Tile* lockTile = &tile;
    if (!tile.isLock()) {
        if (tile.parent == 0 || static_cast<size_t>(tile.parent) >= tiles_.size()) {
            return false;
        }
        lockTile = &tiles_[tile.parent];
    }
    const Tile& lock = *lockTile;
    if (!lock.isLock()) {
        return false;
    }
    if (lock.objectData == accessUid) {
        return true;
    }
    for (const int32_t entry : lock.accessUids) {
        if (entry >= 0 && static_cast<uint32_t>(entry) == accessUid) {
            return true;
        }
    }
    return false;
}

bool World::hasLockAccess(int32_t x, int32_t y, uint32_t uid) const {
    if (uid == 0) {
        return false;
    }
    const std::shared_lock<std::shared_mutex> guard(mutex_);
    if (!inBounds(x, y)) {
        return false;
    }
    return hasLockAccessLocked(tileAt(x, y), uid);
}

void World::clear() {
    std::unique_lock<std::shared_mutex> guard(mutex_);
    name_.clear();
    width_ = 0;
    height_ = 0;
    version_ = 0;
    worldFlags_ = 0;
    worldLockIndex_ = -1;
    baseWeather_ = 0;
    currentWeather_ = 0;
    nextDroppedUid_ = 0;
    tiles_.clear();
    damage_.clear();
    dropped_.clear();
    npcs_.clear();
    revision_.fetch_add(1, std::memory_order_relaxed);
}

std::vector<uint8_t> World::serialize() const {
    std::shared_lock<std::shared_mutex> guard(mutex_);
    if (width_ <= 0 || height_ <= 0) {
        return {};
    }
    protocol::ByteWriter writer;
    writer.writeU16(version_ == 0 ? kMinMapVersion : version_);
    writer.writeU32(worldFlags_);
    writer.writeU16(static_cast<uint16_t>(name_.size()));
    writer.writeBytes(name_.data(), name_.size());
    writer.writeU32(static_cast<uint32_t>(width_));
    writer.writeU32(static_cast<uint32_t>(height_));
    writer.writeU32(static_cast<uint32_t>(tiles_.size()));
    for (int i = 0; i < 5; ++i) {
        writer.writeU8(0);
    }

    auto writeExtra = [&writer](const Tile& tile) {
        switch (tile.extraKind) {
        case tileExtra::kSign:
            writer.writeU8(tileExtra::kSign);
            writer.writeU16(static_cast<uint16_t>(tile.signText.size()));
            writer.writeBytes(tile.signText.data(), tile.signText.size());
            writer.writeU32(tile.objectData);
            break;
        case tileExtra::kLock:
            writer.writeU8(tileExtra::kLock);
            writer.writeU8(0);
            writer.writeU32(tile.objectData);
            writer.writeU32(0); // access count
            writer.writeU32(0); // minimum level
            writer.writeU32(0); // world timer
            break;
        case tileExtra::kSeed:
            writer.writeU8(tileExtra::kSeed);
            writer.writeU32(tile.seedAge);
            writer.writeU8(0);
            break;
        default:
            break;
        }
    };

    for (size_t i = 0; i < tiles_.size(); ++i) {
        const Tile& tile = tiles_[i];
        uint16_t flags = static_cast<uint16_t>(tile.flags & ~tileFlags::kHasParent);
        if (tile.hasExtra()) {
            flags |= tileFlags::kHasExtraData;
        } else {
            flags = static_cast<uint16_t>(flags & ~tileFlags::kHasExtraData);
        }
        writer.writeU16(tile.foreground);
        writer.writeU16(tile.background);
        writer.writeU16(tile.parent);
        writer.writeU16(flags);
        if (tile.hasExtra()) {
            writeExtra(tile);
        }
    }
    for (int i = 0; i < 12; ++i) {
        writer.writeU8(0);
    }

    uint32_t highestUid = 0;
    for (const DroppedItem& item : dropped_) {
        highestUid = std::max(highestUid, item.uid);
    }
    writer.writeU32(static_cast<uint32_t>(dropped_.size()));
    writer.writeU32(highestUid);
    for (const DroppedItem& item : dropped_) {
        writer.writeU16(item.itemId);
        writer.writeF32(item.x);
        writer.writeF32(item.y);
        writer.writeU8(item.count);
        writer.writeU8(item.flags);
        writer.writeU32(item.uid);
    }

    writer.writeU16(baseWeather_);
    writer.writeU16(0);
    writer.writeU16(currentWeather_);
    return writer.take();
}

// ---------------------------------------------------------------------------
// Access
// ---------------------------------------------------------------------------

void World::reset(std::string name) {
    std::unique_lock<std::shared_mutex> guard(mutex_);
    name_ = std::move(name);
    version_ = 0;
    worldFlags_ = 0;
    width_ = 0;
    height_ = 0;
    worldLockIndex_ = -1;
    baseWeather_ = 0;
    currentWeather_ = 0;
    tiles_.clear();
    damage_.clear();
    dropped_.clear();
    npcs_.clear();
    nextDroppedUid_ = 1;
    revision_.fetch_add(1, std::memory_order_relaxed);
}

bool World::fromIndex(int32_t tileIndex, int32_t& x, int32_t& y) const noexcept {
    if (tileIndex < 0 || width_ <= 0) {
        return false;
    }
    x = tileIndex % width_;
    y = tileIndex / width_;
    return true;
}

const Tile* World::tile(int32_t x, int32_t y) const {
    if (!inBounds(x, y)) {
        return nullptr;
    }
    return &tiles_[static_cast<size_t>(index(x, y))];
}

Tile* World::tile(int32_t x, int32_t y) {
    if (!inBounds(x, y)) {
        return nullptr;
    }
    return &tiles_[static_cast<size_t>(index(x, y))];
}

const Tile& World::tileAt(int32_t x, int32_t y) const {
    static const Tile kEmpty;
    const Tile* found = tile(x, y);
    return found != nullptr ? *found : kEmpty;
}

void World::applyTileUpdate(int32_t x, int32_t y, const Tile& value) {
    std::unique_lock<std::shared_mutex> guard(mutex_);
    if (!inBounds(x, y)) {
        return;
    }
    Tile& slot = tiles_[static_cast<size_t>(index(x, y))];
    slot = value;
    // Whatever stood here was replaced, so hits landed on the old block say
    // nothing about the new one.
    damage_.erase(index(x, y));
    if (value.isLock()) {
        worldLockIndex_ = index(x, y);
    }
    revision_.fetch_add(1, std::memory_order_relaxed);
}

bool World::applyTileBreak(int32_t x, int32_t y, bool treeOnly) {
    std::unique_lock<std::shared_mutex> guard(mutex_);
    Tile* found = tile(x, y);
    if (found == nullptr || (found->foreground == 0 && found->background == 0)) {
        return false;
    }
    if (treeOnly) {
        const auto* item = items_ != nullptr ? items_->find(found->foreground) : nullptr;
        if (item == nullptr || !item->isSeedItem()) return false;
    }
    const int32_t tileIndex = index(x, y);
    if (found->foreground != 0) {
        Tile cleared;
        cleared.background = found->background;
        cleared.parent = found->parent;
        cleared.flags = found->flags & (tileFlags::kHasParent | tileFlags::kBgIsOn);
        *found = std::move(cleared);
        if (worldLockIndex_ == tileIndex) {
            worldLockIndex_ = -1;
        }
    } else {
        found->background = 0;
        found->flags &= ~tileFlags::kBgIsOn;
    }
    damage_.erase(tileIndex);
    revision_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool World::applyTileDamage(int32_t x, int32_t y, int32_t damage, bool clearOnDepletion) {
    std::unique_lock<std::shared_mutex> guard(mutex_);
    if (!inBounds(x, y) || damage <= 0) {
        return false;
    }
    const int32_t tileIndex = index(x, y);
    Tile& found = tiles_[static_cast<size_t>(tileIndex)];
    // A damage packet is the server's confirmation that this hit landed.
    // Parent marks a lock region, not an indestructible block inside it.
    if (found.foreground == 0 || found.isLock()) {
        return false;
    }
    const ItemDefinition* item = items_ != nullptr ? items_->find(found.foreground) : nullptr;
    if (item == nullptr || item->blockHealth == 0 || item->actionType == itemType::kBedrock) {
        // No health to spend: subtracting from a number this build does not know
        // would invent one, so the tile is left standing.
        return false;
    }
    const auto known = damage_.find(tileIndex);
    int32_t health = known != damage_.end() ? known->second
                                            : static_cast<int32_t>(item->blockHealth);
    health -= damage;
    if (health > 0 || !clearOnDepletion) {
        damage_[tileIndex] = std::max(1, health);
        revision_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    damage_.erase(tileIndex);
    if (worldLockIndex_ == tileIndex) {
        worldLockIndex_ = -1;
    }
    // The block is spent: it leaves the foreground and the background stays,
    // which is what the client draws for a dug tile.
    Tile cleared;
    cleared.background = found.background;
    cleared.parent = found.parent;
    cleared.flags = static_cast<uint16_t>(found.flags & tileFlags::kHasParent);
    found = std::move(cleared);
    revision_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

int32_t World::tileHealth(int32_t x, int32_t y) const {
    std::shared_lock<std::shared_mutex> guard(mutex_);
    if (!inBounds(x, y)) {
        return 0;
    }
    const int32_t tileIndex = index(x, y);
    const auto known = damage_.find(tileIndex);
    if (known != damage_.end()) {
        return known->second;
    }
    const Tile& found = tiles_[static_cast<size_t>(tileIndex)];
    if (found.foreground == 0) {
        return 0;
    }
    const ItemDefinition* item = items_ != nullptr ? items_->find(found.foreground) : nullptr;
    return item != nullptr ? static_cast<int32_t>(item->blockHealth) : 0;
}

std::vector<DroppedItem> World::droppedItems() const {
    std::shared_lock<std::shared_mutex> guard(mutex_);
    return dropped_;
}

std::vector<Npc> World::npcs() const {
    std::shared_lock<std::shared_mutex> guard(mutex_);
    return npcs_;
}

size_t World::droppedItemCount() const {
    std::shared_lock<std::shared_mutex> guard(mutex_);
    return dropped_.size();
}


uint32_t World::addDroppedItem(DroppedItem item) {
    std::unique_lock<std::shared_mutex> guard(mutex_);
    if (item.uid == 0) {
        item.uid = nextDroppedUid_++;
    }
    dropped_.push_back(item);
    revision_.fetch_add(1, std::memory_order_relaxed);
    return item.uid;
}

std::optional<DroppedItem> World::droppedItem(uint32_t uid) const {
    const std::shared_lock guard(mutex_);
    const auto found = std::ranges::find(dropped_, uid, &DroppedItem::uid);
    return found == dropped_.end() ? std::nullopt : std::optional<DroppedItem>{*found};
}

void World::removeDroppedItem(uint32_t uid) {
    std::unique_lock<std::shared_mutex> guard(mutex_);
    dropped_.erase(std::remove_if(dropped_.begin(), dropped_.end(),
                                  [uid](const DroppedItem& item) { return item.uid == uid; }),
                   dropped_.end());
    revision_.fetch_add(1, std::memory_order_relaxed);
}

void World::setDroppedItemCount(uint32_t uid, uint8_t count) {
    std::unique_lock<std::shared_mutex> guard(mutex_);
    for (DroppedItem& item : dropped_) {
        if (item.uid == uid) {
            item.count = count;
            revision_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}


std::optional<std::pair<float, float>> Npc::positionAt(uint64_t now) const noexcept {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(destX) ||
        !std::isfinite(destY) || !std::isfinite(variant) || variant < 0 ||
        observedAtMs == 0 || now < observedAtMs) return std::nullopt;
    const double dx = static_cast<double>(destX) - x, dy = static_cast<double>(destY) - y;
    const double distance = std::hypot(dx, dy);
    if (distance == 0 || variant == 0) return std::pair{x, y};
    const double fraction = std::min(1.0, static_cast<double>(variant) *
        static_cast<double>(now - observedAtMs) / 1000.0 / distance);
    return std::pair{static_cast<float>(x + dx * fraction), static_cast<float>(y + dy * fraction)};
}

void World::moveNpc(uint8_t id, float destX, float destY, int32_t param1,
                    int32_t param2, float speed, uint64_t now) {
    if (!std::isfinite(destX) || !std::isfinite(destY) || !std::isfinite(speed) || speed < 0) return;
    std::unique_lock<std::shared_mutex> guard(mutex_);
    for (Npc& npc : npcs_) {
        if (npc.id != id) continue;
        const auto position = npc.positionAt(now);
        if (!position) return;
        npc.x = position->first; npc.y = position->second;
        npc.destX = destX; npc.destY = destY;
        npc.unk1 = param1; npc.unk2 = param2;
        if (speed > 0) npc.variant = speed;
        npc.observedAtMs = now;
        revision_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
}

void World::setNpc(Npc npc) {
    std::unique_lock<std::shared_mutex> guard(mutex_);
    for (Npc& existing : npcs_) {
        if (existing.id == npc.id) {
            existing = npc;
            revision_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    npcs_.push_back(npc);
    revision_.fetch_add(1, std::memory_order_relaxed);
}

void World::removeNpc(uint8_t id) {
    std::unique_lock<std::shared_mutex> guard(mutex_);
    npcs_.erase(std::remove_if(npcs_.begin(), npcs_.end(),
                               [id](const Npc& npc) { return npc.id == id; }),
                npcs_.end());
    revision_.fetch_add(1, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Traversal
// ---------------------------------------------------------------------------

namespace {

/// Collision semantics, straight from the item's own collision type. A tile
/// with no foreground item is always air.
bool isTilePassable(const Tile& tile, const ItemDatabase* items, bool lockAccess) {
    if (tile.foreground == 0) {
        return true;
    }
    if (items == nullptr) {
        return false;
    }
    const ItemDefinition* item = items->find(tile.foreground);
    if (item == nullptr) {
        // The reduced catalogue lacks these permission gateways.
        return (tile.foreground == 60 || tile.foreground == 4240 || tile.foreground == 5036) &&
               (tile.isOpenToPublic() || lockAccess);
    }
    switch (item->collisionType) {
    case 0: return true;                                   // passable
    case 2: return true;                                   // platform, blocked going down
    case 3: case 10: case 11:                              // needs permission or public
        return tile.isOpenToPublic() || lockAccess;
    case 4: return tile.isOn();                            // active tile
    case 5: return true;                                   // one way, gated by flippedX
    case 7: return true;                                   // blocked going up
    case 9: return !tile.isOn();
    default: return false;
    }
}

} // namespace

bool World::isWalkable(int32_t x, int32_t y) const {
    if (!inBounds(x, y)) {
        return false;
    }
    const Tile* found = tile(x, y);
    if (found == nullptr) {
        return false;
    }
    // The real item database is consulted for the collision type, exactly as
    // Mori's is_tile_passable does. It used to be passed as nullptr, which made
    // every non-air tile solid: once a real items.dat was loaded, walkable
    // ground (path, grass, background-only tiles) still read as a wall, so
    // pathfinding found no route and the bot could not walk or walk to a punch
    // target. With no database the conservative "non-air is solid" default still
    // applies, because isTilePassable returns false for a null database.
    // The permission check needs the lock's access list, which is one more tile
    // read; do it only for the three collision types that use it, so an ordinary
    // walk does not pay for a lookup it cannot use.
    bool lockAccess = false;
    const ItemDefinition* item = items_ != nullptr ? items_->find(found->foreground) : nullptr;
    if ((item != nullptr && (item->collisionType == 3 || item->collisionType == 10 ||
                             item->collisionType == 11)) ||
        found->foreground == 60 || found->foreground == 4240 || found->foreground == 5036) {
        if (found->hasParent()) {
            if (found->parent < tiles_.size()) {
                const Tile& lock = tiles_[found->parent];
                lockAccess = lock.isLock() &&
                             (lock.isOpenToPublic() || hasLockAccessLocked(lock, accessUid_));
            }
        } else if (worldLockIndex_ >= 0 && static_cast<size_t>(worldLockIndex_) < tiles_.size()) {
            const Tile& lock = tiles_[worldLockIndex_];
            lockAccess = lock.isLock() &&
                         (lock.isOpenToPublic() || hasLockAccessLocked(lock, accessUid_));
        }
    }
    return isTilePassable(*found, items_, lockAccess);
}

bool World::canTraverse(int32_t fromX, int32_t fromY, int32_t toX, int32_t toY) const {
    if (!isWalkable(toX, toY)) {
        return false;
    }
    const Tile* to = tile(toX, toY);
    if (to == nullptr) {
        return false;
    }
    // The move direction decides some collisions, so `isWalkable` alone is not
    // enough. A platform is not dropped through, a one-way tile is entered only
    // from its open side, a no-up tile is not climbed. The collision type is
    // only consulted when a real items.dat supplied one; the built-in catalogue
    // leaves it 0, in which case none of these gates apply and the move is
    // allowed exactly as `isWalkable` said. Matches Mori's is_tile_passable.
    if (to->foreground == 0 || items_ == nullptr) {
        return true;
    }
    const ItemDefinition* item = items_->find(to->foreground);
    if (item == nullptr) {
        return true;
    }
    const int32_t dx = toX - fromX;
    const int32_t dy = toY - fromY;
    switch (item->collisionType) {
    case 2: return dy != 1;                          // platform: no dropping down
    case 5: return to->isFlippedX() ? dx != 1 : dx != -1; // one way, by mirror
    case 7: return dy != -1;                         // no going up
    default: return true;
    }
}

bool World::isBedrock(int32_t x, int32_t y) const {
    if (items_ == nullptr || !inBounds(x, y)) {
        return false;
    }
    const Tile* found = tile(x, y);
    if (found == nullptr || found->foreground == 0) {
        return false;
    }
    const ItemDefinition* item = items_->find(found->foreground);
    return item != nullptr && item->actionType == itemType::kBedrock;
}

bool World::isDiggable(int32_t x, int32_t y) const {
    if (items_ == nullptr || !inBounds(x, y) || isWalkable(x, y)) {
        return false;
    }
    const Tile* found = tile(x, y);
    if (found == nullptr || found->foreground == 0 || found->isLock() || found->hasParent()) {
        return false;
    }
    const ItemDefinition* item = items_->find(found->foreground);
    if (item == nullptr) {
        return false;
    }
    // Only an ordinary foreground block is something a walk may break unasked.
    // Doors, seeds and interactive objects can carry block health too, and
    // punching one because it happened to sit on the route is a decision the
    // pathfinder has no business making.
    if (item->actionType != itemType::kForegroundBlock) {
        return false;
    }
    return item->blockHealth > 0;
}

std::vector<int32_t> World::findItemPositions(uint16_t itemId) const {
    std::vector<int32_t> out;
    if (itemId == 0) {
        return out;
    }
    std::shared_lock<std::shared_mutex> guard(mutex_);
    for (size_t i = 0; i < tiles_.size(); ++i) {
        if (tiles_[i].foreground == itemId) {
            out.push_back(static_cast<int32_t>(i));
        }
    }
    return out;
}

bool World::nearestWalkable(int32_t x, int32_t y, int32_t& outX, int32_t& outY) const {
    if (!loaded()) {
        return false;
    }
    if (isWalkable(x, y)) {
        outX = x;
        outY = y;
        return true;
    }
    const int32_t limit = std::max(width_, height_);
    for (int32_t radius = 1; radius < limit; ++radius) {
        for (int32_t dx = -radius; dx <= radius; ++dx) {
            const int32_t candidates[2] = {y - radius, y + radius};
            for (const int32_t cy : candidates) {
                if (isWalkable(x + dx, cy)) {
                    outX = x + dx;
                    outY = cy;
                    return true;
                }
            }
        }
        for (int32_t dy = -radius + 1; dy <= radius - 1; ++dy) {
            const int32_t candidates[2] = {x - radius, x + radius};
            for (const int32_t cx : candidates) {
                if (isWalkable(cx, y + dy)) {
                    outX = cx;
                    outY = y + dy;
                    return true;
                }
            }
        }
    }
    return false;
}

bool World::findHarvestable(uint16_t itemId, int32_t fromX, int32_t fromY, int32_t& outX,
                            int32_t& outY) const {
    if (!loaded() || itemId == 0) {
        return false;
    }
    int32_t bestX = 0;
    int32_t bestY = 0;
    int64_t bestDistance = 0;
    bool found = false;
    for (int32_t y = 0; y < height_; ++y) {
        for (int32_t x = 0; x < width_; ++x) {
            const Tile* candidate = tile(x, y);
            if (candidate == nullptr || candidate->foreground != itemId) {
                continue;
            }
            if (candidate->isLock() || candidate->isDoor() || isBedrock(x, y)) {
                continue;
            }
            const int64_t dx = static_cast<int64_t>(x) - fromX;
            const int64_t dy = static_cast<int64_t>(y) - fromY;
            const int64_t distance = dx * dx + dy * dy;
            if (!found || distance < bestDistance) {
                found = true;
                bestDistance = distance;
                bestX = x;
                bestY = y;
            }
        }
    }
    if (found) {
        outX = bestX;
        outY = bestY;
    }
    return found;
}

// ---------------------------------------------------------------------------
// JSON
// ---------------------------------------------------------------------------

core::JsonValue World::toJson(bool includeTiles) const {
    std::shared_lock<std::shared_mutex> guard(mutex_);
    core::JsonValue root = core::JsonValue::object();
    root.set("name", name_);
    root.set("version", static_cast<int64_t>(version_));
    root.set("worldFlags", static_cast<int64_t>(worldFlags_));
    root.set("width", static_cast<int64_t>(width_));
    root.set("height", static_cast<int64_t>(height_));
    root.set("worldLockIndex", static_cast<int64_t>(worldLockIndex_));
    root.set("baseWeather", static_cast<int64_t>(baseWeather_));
    root.set("currentWeather", static_cast<int64_t>(currentWeather_));
    if (!includeTiles) {
        return root;
    }
    core::JsonArray tiles;
    tiles.reserve(tiles_.size());
    for (const Tile& tile : tiles_) {
        core::JsonValue entry = core::JsonValue::object();
        entry.set("fg", static_cast<int64_t>(tile.foreground));
        entry.set("bg", static_cast<int64_t>(tile.background));
        entry.set("parent", static_cast<int64_t>(tile.parent));
        entry.set("flags", static_cast<int64_t>(tile.flags));
        if (tile.hasExtra()) {
            entry.set("extra", std::string(tile.extraName()));
            entry.set("extraKind", static_cast<int64_t>(tile.extraKind));
            entry.set("data", static_cast<int64_t>(tile.objectData));
            if (!tile.signText.empty()) {
                entry.set("text", tile.signText);
            }
            if (tile.isSeed()) {
                entry.set("age", static_cast<int64_t>(tile.seedAge));
            }
        }
        tiles.push_back(std::move(entry));
    }
    root.set("tiles", core::JsonValue::array(std::move(tiles)));
    return root;
}

core::Status World::fromJson(const core::JsonValue& value) {
    if (!value.isObject()) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "world document must be a JSON object");
    }
    const int64_t width = value.getInt("width", 0);
    const int64_t height = value.getInt("height", 0);
    if (width <= 0 || height <= 0 || width > kMaxDimension || height > kMaxDimension) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "world JSON has invalid dimensions")
            .with("width", std::to_string(width))
            .with("height", std::to_string(height));
    }
    const core::JsonValue& tiles = value["tiles"];
    if (!tiles.isArray() || static_cast<int64_t>(tiles.size()) != width * height) {
        return core::Error(core::ErrorCode::WORLD_PARSE_ERROR, "world JSON tile count does not match its size");
    }

    std::vector<Tile> parsed(static_cast<size_t>(width * height));
    int32_t worldLock = -1;
    for (size_t i = 0; i < tiles.asArray().size(); ++i) {
        const core::JsonValue& entry = tiles.asArray()[i];
        Tile& tile = parsed[i];
        tile.foreground = static_cast<uint16_t>(entry.getInt("fg", 0));
        tile.background = static_cast<uint16_t>(entry.getInt("bg", 0));
        tile.parent = static_cast<uint16_t>(entry.getInt("parent", 0));
        tile.flags = static_cast<uint16_t>(entry.getInt("flags", 0));
        tile.extraKind = static_cast<uint8_t>(entry.getInt("extraKind", 0));
        tile.objectData = static_cast<uint32_t>(entry.getInt("data", 0));
        tile.signText = entry.getString("text", "");
        tile.seedAge = static_cast<uint32_t>(entry.getInt("age", 0));
        if (tile.isLock()) {
            worldLock = static_cast<int32_t>(i);
        }
    }

    std::unique_lock<std::shared_mutex> guard(mutex_);
    name_ = value.getString("name", "world");
    version_ = static_cast<uint16_t>(value.getInt("version", kMinMapVersion));
    worldFlags_ = static_cast<uint32_t>(value.getInt("worldFlags", 0));
    width_ = static_cast<int32_t>(width);
    height_ = static_cast<int32_t>(height);
    worldLockIndex_ = worldLock;
    baseWeather_ = static_cast<uint16_t>(value.getInt("baseWeather", 0));
    currentWeather_ = static_cast<uint16_t>(value.getInt("currentWeather", 0));
    tiles_ = std::move(parsed);
    dropped_.clear();
    npcs_.clear();
    return core::Status::ok();
}

} // namespace zephyr::game
