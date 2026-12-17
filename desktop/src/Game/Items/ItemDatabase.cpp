#include "Game/Items/ItemDatabase.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace zephyr::game {

namespace {

/// Items.dat obfuscates item names with this key, resuming at `id % 16`.
constexpr char kNameKey[] = "PBG892FXX982ABC*";
constexpr size_t kNameKeyLength = 16;

/// Guard against a corrupt length prefix eating the whole file.
constexpr uint16_t kMaxStringLength = 4096;
constexpr uint32_t kMaxItemCount = 1u << 20;

std::string toLower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string readGameString(ByteReader& reader) {
    const uint16_t length = reader.readU16();
    if (reader.overflowed() || length > kMaxStringLength) {
        return {};
    }
    const auto bytes = reader.readBytes(length);
    if (reader.overflowed()) {
        return {};
    }
    return std::string(bytes.begin(), bytes.end());
}

std::string readEncryptedName(ByteReader& reader, uint32_t id) {
    const uint16_t length = reader.readU16();
    if (reader.overflowed() || length > kMaxStringLength) {
        return {};
    }
    const auto bytes = reader.readBytes(length);
    if (reader.overflowed()) {
        return {};
    }
    std::string name;
    name.reserve(bytes.size());
    for (size_t i = 0; i < bytes.size(); ++i) {
        const size_t key = (static_cast<size_t>(id % kNameKeyLength) + i) % kNameKeyLength;
        name.push_back(static_cast<char>(bytes[i] ^ static_cast<unsigned char>(kNameKey[key])));
    }
    return name;
}

/// Reads the version dependent tail of a record. Verified against a v26 file and
/// against the v27 one the retail client shipped on 2026-10-18: v27 appends one
/// more length prefixed string after the v26 byte, and the cursor lands on the
/// last byte of all 16 434 records.
void readVersionedTail(ByteReader& reader, uint16_t version, ItemDefinition& item) {
    if (version >= 11) { // punch option
        (void)readGameString(reader);
    }
    if (version >= 12) { reader.skip(13); }
    if (version >= 13) { reader.skip(4); }
    if (version >= 14) { reader.skip(4); }
    if (version >= 15) {
        reader.skip(25);
        (void)readGameString(reader);
    }
    if (version >= 16) { (void)readGameString(reader); }
    if (version >= 17) { reader.skip(4); }
    if (version >= 18) { reader.skip(4); }
    if (version >= 19) { reader.skip(9); }
    if (version >= 21) { reader.skip(2); }
    if (version >= 22) { item.description = readGameString(reader); }
    if (version >= 23) { reader.skip(4); }
    if (version >= 24) { reader.skip(1); }
    if (version >= 25) {
        (void)readGameString(reader); // hit sound effect
        (void)reader.readU32();       // hit sound effect hash
    }
    if (version >= 26) { reader.skip(1); }
    if (version >= 27) { (void)readGameString(reader); }
}

} // namespace

const char* itemType::name(uint8_t actionType) noexcept {
    switch (actionType) {
    case kFist: return "Fist";
    case kWrench: return "Wrench";
    case kDoor: return "Door";
    case kLock: return "Lock";
    case kConsumable: return "Consumable";
    case kForegroundBlock: return "Foreground block";
    case kBackgroundBlock: return "Background block";
    case kSeed: return "Seed";
    case kClothing: return "Clothing";
    case kAura: return "Aura";
    default: break;
    }
    return "Other";
}

ItemCategory itemType::categoryOf(uint8_t actionType) noexcept {
    switch (actionType) {
    case kForegroundBlock:
    case kBackgroundBlock: return ItemCategory::Block;
    case kSeed: return ItemCategory::Seed;
    case kDoor: return ItemCategory::Door;
    case kLock: return ItemCategory::Lock;
    case kClothing:
    case kAura: return ItemCategory::Clothing;
    case kWrench: return ItemCategory::Tool;
    case kConsumable: return ItemCategory::Consumable;
    default: break;
    }
    return ItemCategory::Unknown;
}

const char* renderType::name(uint8_t value) noexcept {
    switch (value) {
    case kFiller: return "Filler";
    case kSingle: return "Single";
    case kDirect8: return "Direct 8";
    case kHorizontal: return "Horizontal";
    case kAttachToWall5: return "Attach to wall 5";
    case kDirect4: return "Direct 4";
    case kRandom: return "Random";
    case kVertical: return "Vertical";
    case kCavePlatform: return "Cave platform";
    case kAttachToWall4: return "Attach to wall 4";
    case kDiagonal: return "Diagonal";
    default: break;
    }
    return "Other";
}

const char* toString(ItemCategory category) noexcept {
    switch (category) {
    case ItemCategory::Block: return "Block";
    case ItemCategory::Tree: return "Tree";
    case ItemCategory::Furniture: return "Furniture";
    case ItemCategory::Seed: return "Seed";
    case ItemCategory::Clothing: return "Clothing";
    case ItemCategory::Tool: return "Tool";
    case ItemCategory::Trophy: return "Trophy";
    case ItemCategory::Consumable: return "Consumable";
    case ItemCategory::Sign: return "Sign";
    case ItemCategory::Door: return "Door";
    case ItemCategory::Ladder: return "Ladder";
    case ItemCategory::Platform: return "Platform";
    case ItemCategory::Chest: return "Chest";
    case ItemCategory::Geo: return "Geo";
    case ItemCategory::Favourite: return "Favourite";
    case ItemCategory::Lock: return "Lock";
    case ItemCategory::Unknown: break;
    }
    return "Unknown";
}

std::string ItemDefinition::describe() const {
    std::ostringstream out;
    out << name << " (" << id << ", " << typeName() << ')';
    if (!textureFile.empty()) {
        out << " @" << textureFile << '[' << static_cast<int>(textureX) << ','
            << static_cast<int>(textureY) << ']';
    }
    return out.str();
}

// ---------------------------------------------------------------------------
// Loading
// ---------------------------------------------------------------------------

Status ItemDatabase::loadFromBuffer(std::span<const uint8_t> data) {
    if (data.size() < 6) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "items.dat is too small to hold a header")
            .with("size", std::to_string(data.size()));
    }
    ByteReader reader(data);
    const uint16_t version = reader.readU16();
    const uint32_t count = reader.readU32();
    if (count > kMaxItemCount) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "items.dat declares an implausible item count")
            .with("count", std::to_string(count));
    }

    std::vector<ItemDefinition> parsed;
    parsed.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        ItemDefinition item;
        item.sourceVersion = version;
        const size_t start = reader.offset();

        item.id = reader.readU32();
        item.flags = reader.readU16();
        item.actionType = reader.readU8();
        item.material = reader.readU8();
        item.name = readEncryptedName(reader, item.id);
        item.textureFile = readGameString(reader);
        (void)reader.readU32();                 // texture hash
        (void)reader.readU8();                  // visual effect
        (void)reader.readU32();                 // cooking ingredient
        item.textureX = reader.readU8();
        item.textureY = reader.readU8();
        item.renderTypeValue = reader.readU8();
        (void)reader.readU8();                  // stripey wallpaper
        item.collisionType = reader.readU8();
        item.blockHealth = reader.readU8();
        item.dropChanceOrHitReset = reader.readU32();
        item.clothingType = reader.readU8();
        item.rarity = reader.readU16();
        (void)reader.readU8();                  // max stack
        (void)readGameString(reader);           // audio path
        (void)reader.readU32();                 // audio hash
        (void)reader.readU32();                 // audio volume
        (void)readGameString(reader);           // pet name
        (void)readGameString(reader);           // pet prefix
        (void)readGameString(reader);           // pet suffix
        (void)readGameString(reader);           // pet ability
        item.seedBaseSprite = reader.readU8();
        item.seedOverlaySprite = reader.readU8();
        item.treeBaseSprite = reader.readU8();
        item.treeOverlaySprite = reader.readU8();
        item.baseColor = BgraColor::fromPacked(reader.readU32());
        item.overlayColor = BgraColor::fromPacked(reader.readU32());
        (void)reader.readU32();                 // ingredient
        item.growTime = reader.readU32();
        reader.skip(2);                         // unused
        (void)reader.readU16();                 // is rayman
        (void)readGameString(reader);           // extra options
        (void)readGameString(reader);           // second texture path
        (void)readGameString(reader);           // extra option 2
        reader.skip(80);
        readVersionedTail(reader, version, item);

        if (reader.overflowed()) {
            return Error(ErrorCode::ITEM_DATABASE_FAILED, "items.dat record is truncated")
                .with("index", std::to_string(i))
                .with("id", std::to_string(item.id))
                .with("offset", std::to_string(start))
                .with("version", std::to_string(version));
        }
        item.category = itemType::categoryOf(item.actionType);
        parsed.push_back(std::move(item));
    }

    std::vector<ItemDefinition> ordered = std::move(parsed);
    std::sort(ordered.begin(), ordered.end(),
              [](const ItemDefinition& a, const ItemDefinition& b) { return a.id < b.id; });

    std::lock_guard<std::mutex> lock(mutex_);
    byId_.clear();
    byName_.clear();
    ordered_ = std::move(ordered);
    byId_.reserve(ordered_.size());
    byName_.reserve(ordered_.size());
    for (const ItemDefinition& item : ordered_) {
        byId_[item.id] = item;
        if (!item.name.empty()) {
            byName_.emplace(toLower(item.name), item.id);
        }
    }
    version_ = version;
    source_ = "items.dat v" + std::to_string(version);
    return Status::ok();
}

Status ItemDatabase::loadFromFile(const std::string& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "items.dat could not be opened").with("path", path);
    }
    const auto length = stream.tellg();
    if (length < 0 || length > 256 * 1024 * 1024) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "items.dat has an invalid or excessive size").with("path", path);
    }
    // One allocation and one read; checked per-byte iterators dominated Debug startup.
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    stream.seekg(0);
    if (!stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "items.dat could not be read completely").with("path", path);
    }
    Status binary = loadFromBuffer(bytes);
    if (binary.isOk()) {
        return binary;
    }
    // A text catalogue in the same place is still worth reading, but only when
    // the file really is text. A binary items.dat whose version the parser does
    // not know reads as a handful of accidental "records" — names and paths are
    // length prefixed, so any two bytes can look like a length — and that turned
    // an unparseable file into a silent 53 entry catalogue: no warning, and every
    // tile drawn as a flat id block. A NUL byte is the cheap, decisive tell.
    if (std::find(bytes.begin(), bytes.end(), static_cast<uint8_t>(0)) != bytes.end()) {
        return binary;
    }
    const std::string text(bytes.begin(), bytes.end());
    Status parsed = parseText(text);
    if (parsed.isOk()) {
        return parsed;
    }
    return binary;
}

Status ItemDatabase::parseText(std::string_view text) {
    std::vector<ItemDefinition> parsed;
    std::istringstream stream{std::string(text)};
    std::string line;
    while (std::getline(stream, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const size_t firstBar = line.find('|');
        if (firstBar == std::string::npos) {
            continue;
        }
        const size_t secondBar = line.find('|', firstBar + 1);
        ItemDefinition item;
        try {
            item.id = static_cast<uint32_t>(std::stoul(line.substr(0, firstBar)));
        } catch (const std::exception&) {
            continue;
        }
        item.name = line.substr(firstBar + 1, secondBar == std::string::npos
                                                    ? std::string::npos
                                                    : secondBar - firstBar - 1);
        if (secondBar != std::string::npos) {
            const std::string label = line.substr(secondBar + 1);
            for (uint16_t i = 0; i <= static_cast<uint16_t>(ItemCategory::Lock); ++i) {
                const auto candidate = static_cast<ItemCategory>(i);
                if (label == toString(candidate)) {
                    item.category = candidate;
                    break;
                }
            }
        }
        parsed.push_back(std::move(item));
    }
    if (parsed.empty()) {
        return Error(ErrorCode::ITEM_DATABASE_FAILED, "text catalogue held no records");
    }
    std::sort(parsed.begin(), parsed.end(),
              [](const ItemDefinition& a, const ItemDefinition& b) { return a.id < b.id; });

    std::lock_guard<std::mutex> lock(mutex_);
    byId_.clear();
    byName_.clear();
    ordered_ = std::move(parsed);
    for (const ItemDefinition& item : ordered_) {
        byId_[item.id] = item;
        if (!item.name.empty()) {
            byName_.emplace(toLower(item.name), item.id);
        }
    }
    version_ = 0;
    source_ = "text catalogue";
    return Status::ok();
}

void ItemDatabase::loadBuiltIn() {
    // Only enough of a catalogue for the panels to have something to show
    // before a real items.dat is supplied. Every entry is a real item id.
    struct BuiltIn {
        uint32_t id;
        const char* name;
        ItemCategory category;
        uint8_t actionType;
    };
    static const BuiltIn kBuiltIn[] = {
        {1, "Blank Seed", ItemCategory::Seed, itemType::kSeed},
        {2, "Dirt", ItemCategory::Block, itemType::kForegroundBlock},
        {3, "Dirt Seed", ItemCategory::Seed, itemType::kSeed},
        {4, "Lava", ItemCategory::Block, itemType::kForegroundBlock},
        {5, "Lava Seed", ItemCategory::Seed, itemType::kSeed},
        {6, "Main Door", ItemCategory::Door, itemType::kDoor},
        {8, "Wood", ItemCategory::Block, itemType::kForegroundBlock},
        {10, "Water", ItemCategory::Block, itemType::kForegroundBlock},
        {12, "Stone", ItemCategory::Block, itemType::kForegroundBlock},
        {14, "Wood Block", ItemCategory::Block, itemType::kForegroundBlock},
        {15, "Wood Block Seed", ItemCategory::Seed, itemType::kSeed},
        {16, "Fist", ItemCategory::Tool, itemType::kFist},
        {17, "Wooden Platform", ItemCategory::Platform, itemType::kForegroundBlock},
        {21, "Iron Door", ItemCategory::Door, itemType::kDoor},
        {24, "Neon Sign", ItemCategory::Sign, itemType::kForegroundBlock},
        {31, "Wrench", ItemCategory::Tool, itemType::kWrench},
        {32, "Gravel", ItemCategory::Block, itemType::kBackgroundBlock},
        {36, "Rough Stone", ItemCategory::Block, itemType::kBackgroundBlock},
        {39, "Grass Seed", ItemCategory::Seed, itemType::kSeed},
        {48, "Ladder", ItemCategory::Ladder, itemType::kForegroundBlock},
        {50, "Rock", ItemCategory::Block, itemType::kForegroundBlock},
        {51, "Rock Seed", ItemCategory::Seed, itemType::kSeed},
        {56, "Builders Lock", ItemCategory::Lock, itemType::kLock},
        {63, "Boombox Seed", ItemCategory::Seed, itemType::kSeed},
        {76, "Locked Door", ItemCategory::Lock, itemType::kDoor},
        {99, "Chest", ItemCategory::Chest, itemType::kForegroundBlock},
        {111, "Fancy Sign", ItemCategory::Sign, itemType::kForegroundBlock},
        {130, "Gold Lock", ItemCategory::Lock, itemType::kLock},
        {144, "Basic Skin", ItemCategory::Clothing, itemType::kClothing},
        {167, "Tin Shirt", ItemCategory::Clothing, itemType::kClothing},
        {179, "Tin Pants", ItemCategory::Clothing, itemType::kClothing},
        {202, "Small Lock", ItemCategory::Lock, itemType::kLock},
        {204, "Big Lock", ItemCategory::Lock, itemType::kLock},
        {206, "Huge Lock", ItemCategory::Lock, itemType::kLock},
        {211, "Wooden Window", ItemCategory::Block, itemType::kForegroundBlock},
        {226, "Signal Jammer", ItemCategory::Furniture, 0x0C},
        {232, "Wooden Floor", ItemCategory::Block, itemType::kBackgroundBlock},
        {242, "World Lock", ItemCategory::Lock, itemType::kLock},
        {252, "Wooden Background", ItemCategory::Block, itemType::kBackgroundBlock},
        {275, "Iron Anvil", ItemCategory::Furniture, itemType::kForegroundBlock},
        {290, "Treasure Chest", ItemCategory::Chest, itemType::kForegroundBlock},
        {397, "Sap", ItemCategory::Consumable, itemType::kConsumable},
        {452, "Golden Lock", ItemCategory::Lock, itemType::kLock},
        {514, "Sign", ItemCategory::Sign, itemType::kForegroundBlock},
        {756, "Geode", ItemCategory::Geo, itemType::kForegroundBlock},
        {912, "Bronze Lock", ItemCategory::Lock, itemType::kLock},
        {1018, "Diamond Lock", ItemCategory::Lock, itemType::kLock},
        {9640, "My First World Lock", ItemCategory::Lock, itemType::kLock},
        // Fishing rods and bait, at the ids verified against items.dat v27.
        // `Game/Items/FishingItems.hpp` is what classifies them; these rows
        // keep the fallback catalogue able to name the ones a bot owns.
        {2912, "Fishing Rod", ItemCategory::Clothing, itemType::kClothing},
        {3008, "E-Z Rod", ItemCategory::Clothing, itemType::kClothing},
        {3010, "Licorice Rod", ItemCategory::Clothing, itemType::kClothing},
        {3040, "Goldenrod", ItemCategory::Clothing, itemType::kClothing},
        {3100, "Cursed Fishing Rod", ItemCategory::Clothing, itemType::kClothing},
        {5740, "Magical Rainbow Fishing Rod", ItemCategory::Clothing, itemType::kClothing},
        {6254, "Reliable Anomarod", ItemCategory::Clothing, itemType::kClothing},
        {6256, "Pristine Anomarod", ItemCategory::Clothing, itemType::kClothing},
        {6258, "Exquisite Anomarod", ItemCategory::Clothing, itemType::kClothing},
        {6932, "Elegant Anomarod", ItemCategory::Clothing, itemType::kClothing},
        {10262, "Thanksgiving Dinner Fishing Rod", ItemCategory::Clothing, itemType::kClothing},
        {2914, "Wiggly Worm", ItemCategory::Consumable, itemType::kConsumable},
        {3012, "Shiny Flashy Thing", ItemCategory::Consumable, itemType::kConsumable},
        {3014, "Salmon Eggs", ItemCategory::Consumable, itemType::kConsumable},
        {3016, "Fishing Fly", ItemCategory::Consumable, itemType::kConsumable},
        {3018, "Shrimp Lure", ItemCategory::Consumable, itemType::kConsumable},
        {3020, "Whizmo Gizmo", ItemCategory::Consumable, itemType::kConsumable},
        {3098, "Otherworldly Bait", ItemCategory::Consumable, itemType::kConsumable},
        {3218, "Candy Cane Bait", ItemCategory::Consumable, itemType::kConsumable},
        {3432, "Catch-of-the-Day Bait", ItemCategory::Consumable, itemType::kConsumable},
        {4246, "Minor Otherworldly Bait", ItemCategory::Consumable, itemType::kConsumable},
        {4248, "Lesser Otherworldly Bait", ItemCategory::Consumable, itemType::kConsumable},
        {5526, "Uranium Glowing Lure", ItemCategory::Consumable, itemType::kConsumable},
        {5528, "Mega-Pellet Bait", ItemCategory::Consumable, itemType::kConsumable},
    };

    std::vector<ItemDefinition> parsed;
    parsed.reserve(sizeof(kBuiltIn) / sizeof(kBuiltIn[0]));
    for (const BuiltIn& entry : kBuiltIn) {
        ItemDefinition item;
        item.id = entry.id;
        item.name = entry.name;
        item.category = entry.category;
        item.actionType = entry.actionType;
        item.baseColor = BgraColor{255, 255, 255, 255};
        item.overlayColor = BgraColor{255, 255, 255, 255};
        parsed.push_back(std::move(item));
    }

    std::lock_guard<std::mutex> lock(mutex_);
    byId_.clear();
    byName_.clear();
    ordered_ = std::move(parsed);
    for (const ItemDefinition& item : ordered_) {
        byId_[item.id] = item;
        byName_.emplace(toLower(item.name), item.id);
    }
    version_ = 0;
    source_ = "built-in";
}

void ItemDatabase::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    byId_.clear();
    byName_.clear();
    ordered_.clear();
    version_ = 0;
    source_ = "none";
}

size_t ItemDatabase::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ordered_.size();
}

bool ItemDatabase::loaded() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !ordered_.empty();
}

uint16_t ItemDatabase::version() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return version_;
}

std::string ItemDatabase::source() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return source_;
}

const ItemDefinition* ItemDatabase::find(uint32_t id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = byId_.find(id);
    return it == byId_.end() ? nullptr : &it->second;
}

const ItemDefinition* ItemDatabase::find(std::string_view name) const {
    const std::string key = toLower(std::string(name));
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = byName_.find(key);
    if (it == byName_.end()) {
        return nullptr;
    }
    const auto found = byId_.find(it->second);
    return found == byId_.end() ? nullptr : &found->second;
}

std::string ItemDatabase::nameOf(uint32_t id) const {
    const ItemDefinition* item = find(id);
    return item != nullptr ? item->name : std::string();
}

std::vector<uint32_t> ItemDatabase::ids() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint32_t> out;
    out.reserve(ordered_.size());
    for (const ItemDefinition& item : ordered_) {
        out.push_back(item.id);
    }
    return out;
}

std::vector<ItemDefinition> ItemDatabase::all() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ordered_;
}

std::vector<uint32_t> ItemDatabase::search(std::string_view query, ItemCategory category,
                                          size_t limit) const {
    const std::string needle = toLower(std::string(query));
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint32_t> out;
    for (const ItemDefinition& item : ordered_) {
        if (out.size() >= limit) {
            break;
        }
        if (category != ItemCategory::Unknown && item.category != category) {
            continue;
        }
        if (needle.empty() || toLower(item.name).find(needle) != std::string::npos) {
            out.push_back(item.id);
        }
    }
    return out;
}

std::vector<ItemCategory> ItemDatabase::categories() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ItemCategory> out;
    for (const ItemDefinition& item : ordered_) {
        if (item.category != ItemCategory::Unknown &&
            std::find(out.begin(), out.end(), item.category) == out.end()) {
            out.push_back(item.category);
        }
    }
    return out;
}

size_t ItemDatabase::countInCategory(ItemCategory category) const {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t count = 0;
    for (const ItemDefinition& item : ordered_) {
        if (item.category == category) {
            ++count;
        }
    }
    return count;
}

std::vector<uint32_t> ItemDatabase::filterByFlag(uint16_t flag, size_t limit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint32_t> out;
    for (const ItemDefinition& item : ordered_) {
        if (out.size() >= limit) {
            break;
        }
        if (item.hasFlag(flag)) {
            out.push_back(item.id);
        }
    }
    return out;
}

} // namespace zephyr::game
